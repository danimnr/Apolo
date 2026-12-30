// Apolo para Linux: mezclador de volumen por aplicación (PulseAudio o PipeWire) en la bandeja.
// En reposo solo queda el icono; la ventana y la conexión de audio se crean al abrir el panel.
#include <gtk/gtk.h>
#include <gdk/gdkx.h>
#include <X11/Xlib.h>
#include <X11/keysym.h>
#include <libayatana-appindicator/app-indicator.h>
#include <pulse/glib-mainloop.h>
#include <pulse/pulseaudio.h>
#include <glib/gstdio.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// Geometría, la misma que en Windows.
constexpr double W = 400, PAD = 16, HEADER = 44, ROW = 56, ICON = 30, MIN_H = 268;
constexpr double LIST_TOP = HEADER + 4, SL_X0 = PAD + 52, SL_X1 = W - PAD - 40;
constexpr double GEAR_X = W - PAD - 10, GEAR_HOME = PAD + 10, GEAR_Y = 24;
constexpr double BLUR_Y = 100, TINT_Y = 178, SET_X0 = PAD + 8, SET_X1 = W - PAD - 52;

// ------------------------------------------------------------------ audio
struct Input { uint32_t index; pa_cvolume volume; pa_stream* meter; };

struct App {
    std::string key, name, icon, binary;
    std::vector<Input> inputs;
    double level = 0, peak = 0;
    bool muted = false;
};

struct Visual {  // estado que sobrevive a los refrescos
    std::string key;
    cairo_surface_t* icon = nullptr;
    double zoom = 1, fade = 0, mute = 0;
};

struct Meter { uint32_t input; pa_stream* stream; double peak; };

static pa_glib_mainloop* g_loop;
static pa_context* g_pa;
static std::vector<App> g_apps, g_pending;
static std::vector<std::unique_ptr<Meter>> g_meters;
static std::vector<Visual> g_visuals;
static std::string g_sink;
static uint32_t g_monitor = PA_INVALID_INDEX;
static pa_cvolume g_sinkVolume;
static double g_master;
static bool g_masterMute, g_querying, g_stale;

enum Drag { DRAG_NONE, DRAG_MASTER, DRAG_APP, DRAG_BLUR, DRAG_TINT };
static Drag g_drag;
static std::string g_dragKey;
static GtkWidget *g_win, *g_area;
static double g_height = MIN_H, g_scroll, g_open, g_view, g_mx = -1000, g_my = -1000;
static bool g_settings, g_wayland;
static int g_blur = 60, g_tint = 70;
static gint64 g_lastTick, g_closedAt;
static guint g_timer;
static GdkPixbuf* g_shot;            // captura de lo que hay detrás (solo X11)
static cairo_surface_t* g_back;      // la misma, desenfocada
static int g_winY, g_shotY;
static gint64 g_openedAt;

// Animación de entrada, igual que en Windows: sube, las filas entran en cascada y una capa oscura se disuelve.
constexpr double SLIDE_TIME = 0.30, REVEAL_TIME = 0.45, SLIDE_PX = 44;

static double Age() { return (g_get_monotonic_time() - g_openedAt) / 1e6; }

static double EaseOut(double t) {
    double r = 1 - std::clamp(t, 0.0, 1.0);
    return 1 - r * r * r;
}

static double SlideOffset() { return (1 - EaseOut(Age() / SLIDE_TIME)) * SLIDE_PX; }

// Devuelve la opacidad de la fila n y el desplazamiento con el que entra.
static double EnterRow(cairo_t* cr, int n) {
    double e = EaseOut((Age() - 0.04 - n * 0.035) / 0.24);
    cairo_translate(cr, 0, (1 - e) * 14);
    return e;
}

static void Refresh();
static void Redraw() { if (g_area) gtk_widget_queue_draw(g_area); }
static void Wake();

static App* FindApp(const std::string& key) {
    for (auto& a : g_apps) if (a.key == key) return &a;
    return nullptr;
}

static void Drop(pa_operation* op) { if (op) pa_operation_unref(op); }

static void OnPeak(pa_stream* s, size_t, void* data) {
    auto* m = static_cast<Meter*>(data);
    const void* buf;
    size_t n;
    while (pa_stream_readable_size(s) > 0 && pa_stream_peek(s, &buf, &n) >= 0 && n) {
        if (buf)
            for (size_t i = 0; i < n / sizeof(float); i++)
                m->peak = std::max(m->peak, (double)std::fabs(static_cast<const float*>(buf)[i]));
        pa_stream_drop(s);
    }
}

// Flujo de grabación que solo entrega picos de una entrada concreta.
static pa_stream* MeterFor(uint32_t input) {
    for (auto& m : g_meters) if (m->input == input) return m->stream;
    if (g_monitor == PA_INVALID_INDEX) return nullptr;
    pa_sample_spec spec = {PA_SAMPLE_FLOAT32NE, 25, 1};
    pa_stream* s = pa_stream_new(g_pa, "Apolo: medidor", &spec, nullptr);
    if (!s) return nullptr;
    auto m = std::make_unique<Meter>(Meter{input, s, 0});
    pa_stream_set_monitor_stream(s, input);
    pa_stream_set_read_callback(s, OnPeak, m.get());
    pa_buffer_attr attr = {(uint32_t)-1, (uint32_t)-1, (uint32_t)-1, (uint32_t)-1, sizeof(float)};
    char dev[16];
    g_snprintf(dev, sizeof dev, "%u", g_monitor);
    pa_stream_connect_record(s, dev, &attr,
        (pa_stream_flags_t)(PA_STREAM_DONT_MOVE | PA_STREAM_PEAK_DETECT | PA_STREAM_ADJUST_LATENCY));
    g_meters.push_back(std::move(m));
    return s;
}

static void FreeMeter(Meter& m) {
    pa_stream_set_read_callback(m.stream, nullptr, nullptr);
    pa_stream_disconnect(m.stream);
    pa_stream_unref(m.stream);
}

static void OnInput(pa_context*, const pa_sink_input_info* in, int eol, void*) {
    if (eol) {
        for (auto& a : g_pending)
            if (App* old = FindApp(a.key)) {
                a.peak = old->peak;
                if (g_drag == DRAG_APP && g_dragKey == a.key) a.level = old->level;
            }
        std::sort(g_pending.begin(), g_pending.end(), [](const App& a, const App& b) {
            bool as = a.key == "*system", bs = b.key == "*system";
            if (as != bs) return bs;
            int c = g_utf8_collate(a.name.c_str(), b.name.c_str());
            return c ? c < 0 : a.key < b.key;
        });
        g_apps.swap(g_pending);
        g_pending.clear();
        for (size_t i = 0; i < g_meters.size();) {
            bool alive = false;
            for (auto& a : g_apps)
                for (auto& x : a.inputs) alive |= x.index == g_meters[i]->input;
            if (alive) i++;
            else { FreeMeter(*g_meters[i]); g_meters.erase(g_meters.begin() + i); }
        }
        g_querying = false;
        if (g_stale) Refresh();
        Wake();
        return;
    }
    if (!in->has_volume) return;
    auto prop = [&](const char* k) {
        const char* v = pa_proplist_gets(in->proplist, k);
        return std::string(v ? v : "");
    };
    std::string binary = prop(PA_PROP_APPLICATION_PROCESS_BINARY), name = prop(PA_PROP_APPLICATION_NAME);
    bool system = prop(PA_PROP_MEDIA_ROLE) == "event";
    if (name.empty()) name = !binary.empty() ? binary : in->name ? in->name : "Audio";
    std::string key = system ? "*system" : name + "\n" + binary;
    auto it = std::find_if(g_pending.begin(), g_pending.end(), [&](const App& a) { return a.key == key; });
    if (it == g_pending.end()) {
        App a;
        a.key = key;
        a.name = system ? "Sonidos del sistema" : name;
        a.icon = prop(PA_PROP_APPLICATION_ICON_NAME);
        a.binary = binary;
        a.muted = true;
        g_pending.push_back(std::move(a));
        it = g_pending.end() - 1;
    }
    it->level = std::max(it->level, std::min(1.0, pa_cvolume_max(&in->volume) / (double)PA_VOLUME_NORM));
    it->muted = it->muted && in->mute;
    it->inputs.push_back({in->index, in->volume, MeterFor(in->index)});
}

static void OnSink(pa_context* c, const pa_sink_info* s, int eol, void*) {
    if (!eol) {
        g_sinkVolume = s->volume;
        g_master = std::min(1.0, pa_cvolume_max(&s->volume) / (double)PA_VOLUME_NORM);
        g_masterMute = s->mute;
        g_monitor = s->monitor_source;
        return;
    }
    Drop(pa_context_get_sink_input_info_list(c, OnInput, nullptr));
}

static void OnServer(pa_context* c, const pa_server_info* info, void*) {
    g_sink = info->default_sink_name ? info->default_sink_name : "";
    pa_operation* op = g_sink.empty() ? nullptr : pa_context_get_sink_info_by_name(c, g_sink.c_str(), OnSink, nullptr);
    if (op) pa_operation_unref(op);
    else Drop(pa_context_get_sink_input_info_list(c, OnInput, nullptr));
}

// Una sola consulta en vuelo; los avisos que lleguen entretanto se agrupan en otra.
static void Refresh() {
    if (!g_pa || pa_context_get_state(g_pa) != PA_CONTEXT_READY) return;
    if (g_querying) { g_stale = true; return; }
    g_querying = true;
    g_stale = false;
    Drop(pa_context_get_server_info(g_pa, OnServer, nullptr));
}

static void OnState(pa_context* c, void*) {
    if (pa_context_get_state(c) != PA_CONTEXT_READY) return;
    pa_context_set_subscribe_callback(c, [](pa_context*, pa_subscription_event_type_t, uint32_t, void*) { Refresh(); }, nullptr);
    Drop(pa_context_subscribe(c, (pa_subscription_mask_t)(PA_SUBSCRIPTION_MASK_SINK_INPUT |
        PA_SUBSCRIPTION_MASK_SINK | PA_SUBSCRIPTION_MASK_SERVER), nullptr, nullptr));
    Refresh();
}

static void ConnectAudio() {
    g_loop = pa_glib_mainloop_new(nullptr);
    g_pa = pa_context_new(pa_glib_mainloop_get_api(g_loop), "Apolo");
    pa_context_set_state_callback(g_pa, OnState, nullptr);
    pa_context_connect(g_pa, nullptr, PA_CONTEXT_NOFLAGS, nullptr);
}

static void DisconnectAudio() {
    for (auto& m : g_meters) FreeMeter(*m);
    g_meters.clear();
    pa_context_set_state_callback(g_pa, nullptr, nullptr);
    pa_context_set_subscribe_callback(g_pa, nullptr, nullptr);
    pa_context_disconnect(g_pa);
    pa_context_unref(g_pa);
    pa_glib_mainloop_free(g_loop);
    g_pa = nullptr;
    g_loop = nullptr;
    std::vector<App>().swap(g_apps);
    std::vector<App>().swap(g_pending);
    g_querying = g_stale = false;
    g_monitor = PA_INVALID_INDEX;
}

// pa_cvolume_scale conserva el equilibrio entre canales.
static void SetLevel(App& a, double v) {
    a.level = std::clamp(v, 0.0, 1.0);
    for (auto& in : a.inputs) {
        pa_cvolume_scale(&in.volume, (pa_volume_t)lround(a.level * PA_VOLUME_NORM));
        Drop(pa_context_set_sink_input_volume(g_pa, in.index, &in.volume, nullptr, nullptr));
        if (a.muted && a.level > 0) Drop(pa_context_set_sink_input_mute(g_pa, in.index, 0, nullptr, nullptr));
    }
    if (a.level > 0) a.muted = false;
}

static void ToggleMute(App& a) {
    a.muted = !a.muted;
    for (auto& in : a.inputs) Drop(pa_context_set_sink_input_mute(g_pa, in.index, a.muted, nullptr, nullptr));
}

static void SetMaster(double v) {
    if (g_sink.empty()) return;
    g_master = std::clamp(v, 0.0, 1.0);
    pa_cvolume_scale(&g_sinkVolume, (pa_volume_t)lround(g_master * PA_VOLUME_NORM));
    Drop(pa_context_set_sink_volume_by_name(g_pa, g_sink.c_str(), &g_sinkVolume, nullptr, nullptr));
    Drop(pa_context_set_sink_mute_by_name(g_pa, g_sink.c_str(), 0, nullptr, nullptr));
    g_masterMute = false;
}

// ------------------------------------------------------------------ ajustes
static std::string ConfigPath(const char* file) {
    char* p = g_build_filename(g_get_user_config_dir(), file, nullptr);
    std::string s = p;
    g_free(p);
    return s;
}

static void LoadSettings() {
    GKeyFile* k = g_key_file_new();
    if (g_key_file_load_from_file(k, ConfigPath("apolo.ini").c_str(), G_KEY_FILE_NONE, nullptr)) {
        g_blur = std::clamp(g_key_file_get_integer(k, "apolo", "blur", nullptr), 0, 100);
        g_tint = std::clamp(g_key_file_get_integer(k, "apolo", "tint", nullptr), 0, 100);
    }
    g_key_file_free(k);
}

static void SaveSettings() {
    GKeyFile* k = g_key_file_new();
    g_key_file_set_integer(k, "apolo", "blur", g_blur);
    g_key_file_set_integer(k, "apolo", "tint", g_tint);
    g_key_file_save_to_file(k, ConfigPath("apolo.ini").c_str(), nullptr);
    g_key_file_free(k);
}

// ------------------------------------------------------------------ fondo
static void BoxLine(const uint32_t* src, uint32_t* dst, int n, int step, int radius) {
    auto at = [&](int i) { return src[(size_t)std::clamp(i, 0, n - 1) * step]; };
    int r = 0, g = 0, b = 0, count = radius * 2 + 1;
    auto add = [&](uint32_t p, int sign) {
        r += sign * (int)((p >> 16) & 255);
        g += sign * (int)((p >> 8) & 255);
        b += sign * (int)(p & 255);
    };
    for (int i = -radius; i <= radius; i++) add(at(i), 1);
    for (int i = 0; i < n; i++) {
        dst[(size_t)i * step] = 0xFF000000u | (r / count) << 16 | (g / count) << 8 | (b / count);
        add(at(i + radius + 1), 1);
        add(at(i - radius), -1);
    }
}

static void BuildBackground() {
    if (g_back) cairo_surface_destroy(g_back);
    g_back = nullptr;
    if (!g_shot || g_blur == 0) return;
    int w = gdk_pixbuf_get_width(g_shot), h = gdk_pixbuf_get_height(g_shot);
    g_back = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    cairo_t* cr = cairo_create(g_back);
    gdk_cairo_set_source_pixbuf(cr, g_shot, 0, 0);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_flush(g_back);
    auto* px = reinterpret_cast<uint32_t*>(cairo_image_surface_get_data(g_back));
    std::vector<uint32_t> tmp((size_t)w * h);
    int radius = std::max(1, (int)lround(g_blur * 0.24));
    for (int pass = 0; pass < 3; pass++) {  // tres pasadas de caja ≈ gaussiano
        for (int y = 0; y < h; y++) BoxLine(px + (size_t)y * w, &tmp[(size_t)y * w], w, 1, radius);
        for (int x = 0; x < w; x++) BoxLine(&tmp[x], px + x, h, w, radius);
    }
    cairo_surface_mark_dirty(g_back);
}

// ------------------------------------------------------------------ dibujo
static Visual& VisualOf(const std::string& key) {
    for (auto& v : g_visuals) if (v.key == key) return v;
    Visual v;
    v.key = key;
    g_visuals.push_back(v);
    return g_visuals.back();
}

static cairo_surface_t* LoadIcon(const App& a) {
    GtkIconTheme* theme = gtk_icon_theme_get_default();
    char* lower = g_ascii_strdown(a.name.c_str(), -1);
    std::string dashed = lower;
    g_free(lower);
    std::replace(dashed.begin(), dashed.end(), ' ', '-');
    const std::string names[] = {a.icon, a.binary, dashed,
        a.key == "*system" ? "preferences-system" : "application-x-executable", "audio-x-generic"};
    for (auto& n : names) {
        if (n.empty()) continue;
        GdkPixbuf* pix = gtk_icon_theme_load_icon(theme, n.c_str(), 64, GTK_ICON_LOOKUP_FORCE_SIZE, nullptr);
        if (!pix) continue;
        cairo_surface_t* s = gdk_cairo_surface_create_from_pixbuf(pix, 1, nullptr);
        g_object_unref(pix);
        return s;
    }
    return nullptr;
}

static void Color(cairo_t* cr, uint32_t rgb, double alpha) {
    cairo_set_source_rgba(cr, (rgb >> 16) / 255.0, ((rgb >> 8) & 255) / 255.0, (rgb & 255) / 255.0, alpha * g_open);
}

static void RoundRect(cairo_t* cr, double x, double y, double w, double h, double r) {
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -G_PI / 2, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, G_PI / 2);
    cairo_arc(cr, x + r, y + h - r, r, G_PI / 2, G_PI);
    cairo_arc(cr, x + r, y + r, r, G_PI, 3 * G_PI / 2);
    cairo_close_path(cr);
}

enum Align { LEFT, CENTER, RIGHT };

static void Text(cairo_t* cr, const char* text, double x, double y, double w, double size, uint32_t rgb,
                 double alpha = 1, Align align = LEFT, PangoWeight weight = PANGO_WEIGHT_NORMAL) {
    PangoLayout* l = pango_cairo_create_layout(cr);
    PangoFontDescription* f = pango_font_description_from_string("Sans");
    pango_font_description_set_absolute_size(f, size * PANGO_SCALE);
    pango_font_description_set_weight(f, weight);
    pango_layout_set_font_description(l, f);
    pango_layout_set_text(l, text, -1);
    pango_layout_set_width(l, (int)(w * PANGO_SCALE));
    pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
    pango_layout_set_alignment(l, align == LEFT ? PANGO_ALIGN_LEFT : align == CENTER ? PANGO_ALIGN_CENTER : PANGO_ALIGN_RIGHT);
    Color(cr, rgb, alpha);
    cairo_move_to(cr, x, y);
    pango_cairo_show_layout(cr, l);
    pango_font_description_free(f);
    g_object_unref(l);
}

static void Line(cairo_t* cr, double x0, double y0, double x1, double y1, double width, uint32_t rgb, double alpha) {
    Color(cr, rgb, alpha);
    cairo_set_line_width(cr, width);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_move_to(cr, x0, y0);
    cairo_line_to(cr, x1, y1);
    cairo_stroke(cr);
}

static void Circle(cairo_t* cr, double x, double y, double r, uint32_t rgb, double alpha = 1) {
    Color(cr, rgb, alpha);
    cairo_arc(cr, x, y, r, 0, 2 * G_PI);
    cairo_fill(cr);
}

static void Slider(cairo_t* cr, double x0, double x1, double y, double value, double peak, bool hot, double alpha = 1) {
    double x = x0 + (x1 - x0) * value;
    Line(cr, x0, y, x1, y, 4, 0xFFFFFF, 0.16 * alpha);
    if (value > 0) Line(cr, x0, y, x, y, 4, 0x60CDFF, alpha);
    if (peak > 0.005) Line(cr, x0, y, x0 + (x - x0) * std::min(1.0, peak), y, 2, 0xFFFFFF, 0.75 * alpha);
    Circle(cr, x, y, hot ? 8 : 6, 0xFFFFFF, alpha);
}

static void Speaker(cairo_t* cr, double cx, double cy, bool muted) {
    Color(cr, 0xFFFFFF, 1);
    cairo_move_to(cr, cx - 10, cy - 4);
    cairo_line_to(cr, cx - 5, cy - 4);
    cairo_line_to(cr, cx + 1, cy - 9);
    cairo_line_to(cr, cx + 1, cy + 9);
    cairo_line_to(cr, cx - 5, cy + 4);
    cairo_line_to(cr, cx - 10, cy + 4);
    cairo_close_path(cr);
    cairo_fill(cr);
    if (muted) Line(cr, cx - 10, cy + 10, cx + 10, cy - 10, 2.5, 0xFF6B6B, 1);
    else
        for (double r : {5.0, 9.0}) {
            cairo_new_path(cr);
            Color(cr, 0xFFFFFF, 1);
            cairo_set_line_width(cr, 1.5);
            cairo_arc(cr, cx + 2, cy, r, -0.8, 0.8);
            cairo_stroke(cr);
        }
}

static void Gear(cairo_t* cr, double cx, double cy) {
    cairo_new_path(cr);
    Color(cr, 0xFFFFFF, 0.85);
    cairo_set_line_width(cr, 1.5);
    for (int i = 0; i < 8; i++) {
        double a = i * G_PI / 4;
        Line(cr, cx + 7 * cos(a), cy + 7 * sin(a), cx + 9 * cos(a), cy + 9 * sin(a), 3, 0xFFFFFF, 0.85);
    }
    cairo_set_line_width(cr, 1.5);
    cairo_arc(cr, cx, cy, 6.5, 0, 2 * G_PI);
    cairo_stroke(cr);
    cairo_arc(cr, cx, cy, 2.5, 0, 2 * G_PI);
    cairo_stroke(cr);
}

static double RowTop(int i) { return LIST_TOP + ROW * (i + 1) - g_scroll; }  // fila 0 = general (fija)

static void Row(cairo_t* cr, double top, const char* name, double level, double peak, bool hot) {
    Text(cr, name, SL_X0 - 6, top + 8, W - PAD - SL_X0 + 6, 13, 0xFFFFFF);
    Slider(cr, SL_X0, SL_X1, top + 38, level, peak, hot);
    char pct[16];
    g_snprintf(pct, sizeof pct, "%ld", lround(level * 100));
    Text(cr, pct, SL_X1 + 6, top + 31, 30, 11, 0xFFFFFF, 0.65, RIGHT);
}

static void PaintMixer(cairo_t* cr) {
    Text(cr, "Apolo", PAD, 13, 160, 16, 0xFFFFFF, 1, LEFT, PANGO_WEIGHT_SEMIBOLD);
    Text(cr, "Esc", W / 2, 17, GEAR_X - 20 - W / 2, 11, 0xFFFFFF, 0.45, RIGHT);
    double base = g_open;
    cairo_save(cr);
    g_open = base * EnterRow(cr, 0);
    Row(cr, LIST_TOP, g_masterMute ? "Volumen general (silenciado)" : "Volumen general", g_master, 0, g_drag == DRAG_MASTER);
    Speaker(cr, PAD + 18, LIST_TOP + ROW / 2, g_masterMute);
    cairo_restore(cr);
    g_open = base;

    cairo_save(cr);
    cairo_rectangle(cr, 0, LIST_TOP + ROW, W, g_height - 6 - LIST_TOP - ROW);
    cairo_clip(cr);
    double open = g_open;
    for (int i = 0; i < (int)g_apps.size(); i++) {
        App& app = g_apps[i];
        double top = RowTop(i);
        if (top > g_height || top + ROW < LIST_TOP + ROW) continue;
        Visual& v = VisualOf(app.key);
        cairo_save(cr);
        g_open = open * v.fade * EnterRow(cr, i + 1);
        if (g_my >= top && g_my < top + ROW && g_my >= LIST_TOP + ROW) {
            Color(cr, 0xFFFFFF, 0.06);
            RoundRect(cr, PAD - 6, top + 2, W - 2 * PAD + 12, ROW - 4, 8);
            cairo_fill(cr);
        }
        Row(cr, top, app.name.c_str(), app.level, app.muted ? 0 : app.peak, g_drag == DRAG_APP && g_dragKey == app.key);
        if (!v.icon) v.icon = LoadIcon(app);
        double side = ICON * v.zoom, cx = PAD + 18, cy = top + ROW / 2;
        if (v.icon) {
            cairo_save(cr);
            cairo_translate(cr, cx - side / 2, cy - side / 2);
            cairo_scale(cr, side / cairo_image_surface_get_width(v.icon), side / cairo_image_surface_get_height(v.icon));
            cairo_set_source_surface(cr, v.icon, 0, 0);
            cairo_paint_with_alpha(cr, g_open * (1 - 0.6 * v.mute));
            cairo_restore(cr);
        }
        if (v.mute > 0.01)
            Line(cr, cx - side / 2 + 2, cy + side / 2 - 2, cx + side / 2 - 2, cy - side / 2 + 2, 2.5, 0xFF6B6B, v.mute);
        cairo_restore(cr);
        g_open = open;
    }
    cairo_restore(cr);
    if (g_apps.empty())
        Text(cr, "Ninguna aplicación está usando el audio", PAD, LIST_TOP + ROW + 10, W - 2 * PAD, 11, 0xFFFFFF, 0.6, CENTER);
}

static void Setting(cairo_t* cr, const char* name, const char* help, double y, int value, double alpha, bool hot) {
    Text(cr, name, PAD, y - 34, W - 2 * PAD, 13, 0xFFFFFF, alpha);
    Slider(cr, SET_X0, SET_X1, y, value / 100.0, 0, hot, alpha);
    char pct[16];
    g_snprintf(pct, sizeof pct, "%d %%", value);
    Text(cr, pct, SET_X1 + 4, y - 7, W - PAD - SET_X1 - 4, 11, 0xFFFFFF, 0.65, RIGHT);
    Text(cr, help, PAD, y + 14, W - 2 * PAD, 11, 0xFFFFFF, 0.55);
}

static void PaintSettings(cairo_t* cr) {
    Text(cr, "Ajustes", GEAR_HOME + 18, 13, 140, 16, 0xFFFFFF, 1, LEFT, PANGO_WEIGHT_SEMIBOLD);
    Text(cr, "Esc para volver", W / 2, 17, W / 2 - PAD, 11, 0xFFFFFF, 0.45, RIGHT);
    Setting(cr, "Intensidad del desenfoque",
            g_wayland ? "No disponible en Wayland" : "Sobre una foto del fondo, tomada al abrir",
            BLUR_Y, g_blur, g_wayland ? 0.4 : 1, g_drag == DRAG_BLUR);
    Setting(cr, "Oscurecer el fondo", "Más alto, más legible", TINT_Y, g_tint, 1, g_drag == DRAG_TINT);
}

static gboolean OnDraw(GtkWidget*, cairo_t* cr, gpointer) {
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    bool composited = gdk_screen_is_composited(gdk_screen_get_default());
    if (composited) {  // esquinas redondeadas solo si hay transparencia real
        RoundRect(cr, 0, 0, W, g_height, 8);
        cairo_clip(cr);
    }
    if (g_back) {
        cairo_set_source_surface(cr, g_back, 0, g_shotY - g_winY - SlideOffset());  // la foto no se mueve
        cairo_paint(cr);
    }
    double tint = g_tint / 100.0;
    if (!composited && !g_back) tint = 1;
    double reveal = std::clamp(Age() / REVEAL_TIME, 0.0, 1.0);
    tint += (1 - tint) * (1 - reveal * reveal * (3 - 2 * reveal));
    cairo_set_source_rgba(cr, 0x1C / 255.0, 0x1C / 255.0, 0x22 / 255.0, tint);
    cairo_paint(cr);

    double open = g_open;
    if (g_view < 0.999) { g_open = open * (1 - g_view); PaintMixer(cr); }
    if (g_view > 0.001) { g_open = open * g_view; PaintSettings(cr); }
    g_open = open;
    double e = g_view * g_view * (3 - 2 * g_view);  // el engranaje viaja entre las dos vistas
    Gear(cr, GEAR_X + (GEAR_HOME - GEAR_X) * e, GEAR_Y);
    return TRUE;
}

// ------------------------------------------------------------------ ventana
static GdkRectangle WorkArea(int* pointerY) {
    GdkDisplay* d = gdk_display_get_default();
    int x, y;
    gdk_device_get_position(gdk_seat_get_pointer(gdk_display_get_default_seat(d)), nullptr, &x, &y);
    GdkRectangle r;
    gdk_monitor_get_workarea(gdk_display_get_monitor_at_point(d, x, y), &r);
    *pointerY = y;
    return r;
}

static int g_anchorRight;

// El panel se pega arriba o abajo según dónde esté la bandeja (donde acaba de hacerse clic).
static void Fit() {
    int py;
    GdkRectangle area = WorkArea(&py);
    static bool top;
    static int anchorEdge;
    if (!gtk_widget_get_visible(g_win)) {
        top = py < area.y + area.height / 2;
        g_anchorRight = area.x + area.width - 12;
        anchorEdge = top ? area.y + 12 : area.y + area.height - 12;
    }
    double content = LIST_TOP + ROW * (std::max<size_t>(g_apps.size(), 1) + 1) + 10;
    double height = std::min(std::max(content, MIN_H), area.height - 24.0);
    g_scroll = std::clamp(g_scroll, 0.0, std::max(0.0, content - height));
    g_winY = top ? anchorEdge : anchorEdge - (int)height;
    if (height != g_height || !gtk_widget_get_visible(g_win)) {
        g_height = height;
        gtk_window_resize(GTK_WINDOW(g_win), (int)W, (int)height);
        gtk_window_move(GTK_WINDOW(g_win), g_anchorRight - (int)W, g_winY + (int)lround(SlideOffset()));
    }
}

static bool Approach(double& v, double target, double dt, double speed) {
    if (std::fabs(target - v) < 0.002) {
        bool changed = v != target;
        v = target;
        return changed;
    }
    v += (target - v) * (1 - std::exp(-speed * dt));
    return true;
}

static guint g_interval;
static gboolean Tick(gpointer);

static void SetInterval(guint ms) {
    if (ms == g_interval) return;
    if (g_timer) g_source_remove(g_timer);
    g_interval = ms;
    g_timer = g_timeout_add(ms, Tick, nullptr);
}

static gboolean Tick(gpointer) {
    gint64 now = g_get_monotonic_time();
    double dt = std::min(0.05, (now - g_lastTick) / 1e6);
    g_lastTick = now;
    bool anim = false, dirty = false;
    if (Age() < 0.7) {
        anim = true;
        gtk_window_move(GTK_WINDOW(g_win), g_anchorRight - (int)W, g_winY + (int)lround(SlideOffset()));
    }
    anim |= Approach(g_view, g_settings ? 1 : 0, dt, 14);
    for (int i = 0; i < (int)g_apps.size(); i++) {
        App& app = g_apps[i];
        double peak = 0;
        for (auto& m : g_meters)
            for (auto& in : app.inputs)
                if (in.index == m->input) { peak = std::max(peak, m->peak); m->peak *= 0.6; }
        double shown = std::max(peak, app.peak - dt * 2);
        if (shown < 0.005) shown = 0;
        if (shown != app.peak) { app.peak = shown; dirty = true; }
        // Lupa estilo dock: crece según la cercanía del puntero a la columna de iconos.
        double closeness = g_mx >= 0 && g_mx < SL_X0 - 6 && g_my >= LIST_TOP + ROW
            ? std::max(0.0, 1 - std::fabs(g_my - (RowTop(i) + ROW / 2)) / (ROW * 1.4)) : 0;
        Visual& v = VisualOf(app.key);
        anim |= Approach(v.zoom, 1 + 0.5 * closeness, dt, 18);
        anim |= Approach(v.fade, 1, dt, 12);
        anim |= Approach(v.mute, app.muted ? 1 : 0, dt, 14);
    }
    if (anim || dirty) Redraw();
    guint next = anim || g_drag ? 15 : 50;
    if (next == g_interval) return G_SOURCE_CONTINUE;
    g_timer = 0;
    g_interval = 0;
    SetInterval(next);
    return G_SOURCE_REMOVE;
}

static void Wake() {
    if (!g_win) return;
    Fit();
    SetInterval(15);
    Redraw();
}

static void ClosePanel() {
    if (!g_win) return;
    GtkWidget* win = g_win;
    g_win = g_area = nullptr;
    if (g_timer) g_source_remove(g_timer);
    g_timer = g_interval = 0;
    gtk_widget_destroy(win);
    DisconnectAudio();
    for (auto& v : g_visuals) if (v.icon) cairo_surface_destroy(v.icon);
    std::vector<Visual>().swap(g_visuals);
    if (g_back) cairo_surface_destroy(g_back);
    if (g_shot) g_object_unref(g_shot);
    g_back = nullptr;
    g_shot = nullptr;
    g_drag = DRAG_NONE;
    g_closedAt = g_get_monotonic_time();
}

static int RowAt(double y) {
    if (y < LIST_TOP + ROW || y >= g_height - 6) return -1;
    int i = (int)((y - LIST_TOP - ROW + g_scroll) / ROW);
    return i < (int)g_apps.size() ? i : -1;
}

static void DragTo(double x) {
    if (g_drag == DRAG_BLUR || g_drag == DRAG_TINT) {
        int v = (int)lround(std::clamp((x - SET_X0) / (SET_X1 - SET_X0), 0.0, 1.0) * 100);
        if (g_drag == DRAG_TINT) g_tint = v;
        else if (v != g_blur) { g_blur = v; BuildBackground(); }
        return;
    }
    double v = std::clamp((x - SL_X0) / (SL_X1 - SL_X0), 0.0, 1.0);
    if (g_drag == DRAG_MASTER) SetMaster(v);
    else if (g_drag == DRAG_APP)
        if (App* a = FindApp(g_dragKey)) SetLevel(*a, v);
}

static gboolean OnPress(GtkWidget*, GdkEventButton* e, gpointer) {
    if (e->button != 1 || e->type != GDK_BUTTON_PRESS) return TRUE;
    double x = e->x, y = e->y;
    if (std::fabs(x - (g_settings ? GEAR_HOME : GEAR_X)) < 16 && std::fabs(y - GEAR_Y) < 16) {
        g_settings = !g_settings;
    } else if (g_settings) {
        if (std::fabs(y - BLUR_Y) < 14 && !g_wayland) g_drag = DRAG_BLUR;
        else if (std::fabs(y - TINT_Y) < 14) g_drag = DRAG_TINT;
    } else if (y >= LIST_TOP && y < LIST_TOP + ROW) {
        if (x < SL_X0 - 8 && !g_sink.empty()) {
            g_masterMute = !g_masterMute;
            Drop(pa_context_set_sink_mute_by_name(g_pa, g_sink.c_str(), g_masterMute, nullptr, nullptr));
        } else if (x >= SL_X0 - 8 && x <= SL_X1 + 8) g_drag = DRAG_MASTER;
    } else {
        int i = RowAt(y);
        if (i >= 0) {
            if (x < SL_X0 - 8) ToggleMute(g_apps[i]);
            else if (x <= SL_X1 + 8 && y > RowTop(i) + 24) { g_drag = DRAG_APP; g_dragKey = g_apps[i].key; }
        }
    }
    if (g_drag) DragTo(x);
    Wake();
    return TRUE;
}

static gboolean OnRelease(GtkWidget*, GdkEventButton*, gpointer) {
    if (g_drag == DRAG_BLUR || g_drag == DRAG_TINT) SaveSettings();
    g_drag = DRAG_NONE;
    Wake();
    return TRUE;
}

static gboolean OnMotion(GtkWidget*, GdkEventMotion* e, gpointer) {
    g_mx = e->x;
    g_my = e->y;
    if (g_drag) DragTo(e->x);
    Wake();
    return TRUE;
}

static gboolean OnScroll(GtkWidget*, GdkEventScroll* e, gpointer) {
    double steps = 0, dx, dy;
    if (e->direction == GDK_SCROLL_UP) steps = 1;
    else if (e->direction == GDK_SCROLL_DOWN) steps = -1;
    else if (gdk_event_get_scroll_deltas((GdkEvent*)e, &dx, &dy)) steps = -dy;
    if (g_settings) return TRUE;
    if (e->y >= LIST_TOP && e->y < LIST_TOP + ROW) SetMaster(g_master + steps * 0.02);
    else {
        int i = RowAt(e->y);
        if (i >= 0 && e->x >= SL_X0 - 8) SetLevel(g_apps[i], g_apps[i].level + steps * 0.02);
        else g_scroll -= steps * ROW / 2;
    }
    Wake();
    return TRUE;
}

static void OpenPanel() {
    if (g_win) { gtk_window_present(GTK_WINDOW(g_win)); return; }
    LoadSettings();
    g_open = 1;
    g_view = g_scroll = 0;
    g_openedAt = g_get_monotonic_time();
    g_settings = false;
    g_mx = g_my = -1000;
    g_win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    GtkWindow* w = GTK_WINDOW(g_win);
    gtk_window_set_title(w, "Apolo");
    gtk_window_set_decorated(w, FALSE);
    gtk_window_set_resizable(w, FALSE);
    gtk_window_set_keep_above(w, TRUE);
    gtk_window_set_skip_taskbar_hint(w, TRUE);
    gtk_window_set_skip_pager_hint(w, TRUE);
    gtk_window_set_type_hint(w, GDK_WINDOW_TYPE_HINT_UTILITY);
    if (GdkVisual* vis = gdk_screen_get_rgba_visual(gdk_screen_get_default())) gtk_widget_set_visual(g_win, vis);
    gtk_widget_set_app_paintable(g_win, TRUE);
    g_area = gtk_drawing_area_new();
    gtk_widget_set_size_request(g_area, (int)W, (int)MIN_H);
    gtk_widget_add_events(g_area, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK |
                                  GDK_LEAVE_NOTIFY_MASK | GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK);
    gtk_container_add(GTK_CONTAINER(g_win), g_area);
    g_signal_connect(g_area, "draw", G_CALLBACK(OnDraw), nullptr);
    g_signal_connect(g_area, "button-press-event", G_CALLBACK(OnPress), nullptr);
    g_signal_connect(g_area, "button-release-event", G_CALLBACK(OnRelease), nullptr);
    g_signal_connect(g_area, "motion-notify-event", G_CALLBACK(OnMotion), nullptr);
    g_signal_connect(g_area, "scroll-event", G_CALLBACK(OnScroll), nullptr);
    g_signal_connect(g_area, "leave-notify-event", G_CALLBACK(+[](GtkWidget*, GdkEvent*, gpointer) -> gboolean {
        g_mx = g_my = -1000;
        Wake();
        return TRUE;
    }), nullptr);
    g_signal_connect(g_win, "key-press-event", G_CALLBACK(+[](GtkWidget*, GdkEventKey* e, gpointer) -> gboolean {
        if (e->keyval != GDK_KEY_Escape) return FALSE;
        if (g_settings) { g_settings = false; Wake(); }
        else ClosePanel();
        return TRUE;
    }), nullptr);
    g_signal_connect(g_win, "focus-out-event", G_CALLBACK(+[](GtkWidget*, GdkEvent*, gpointer) -> gboolean {
        g_idle_add(+[](gpointer) -> gboolean { ClosePanel(); return G_SOURCE_REMOVE; }, nullptr);
        return FALSE;
    }), nullptr);

    ConnectAudio();
    Fit();
    if (!g_wayland) {  // antes de mostrar la ventana, para no capturarse a sí misma
        int py;
        GdkRectangle area = WorkArea(&py);
        int x;
        gtk_window_get_position(w, &x, nullptr);
        g_shotY = area.y;
        g_shot = gdk_pixbuf_get_from_window(gdk_get_default_root_window(), area.x + area.width - 12 - (int)W,
                                            area.y, (int)W, area.height);
        BuildBackground();
    }
    g_openedAt = g_get_monotonic_time();
    gtk_widget_show_all(g_win);
    gtk_window_present(w);
    g_lastTick = g_get_monotonic_time();
    Wake();
}

static void Toggle() {
    if (g_win) ClosePanel();
    else OpenPanel();
}

// ------------------------------------------------------------------ atajo y bandeja
// Ctrl+Alt+V. Solo en X11: Wayland no deja capturar teclas globales, ahí se asigna "apolo" en el escritorio.
static GdkFilterReturn OnXEvent(GdkXEvent* xe, GdkEvent*, gpointer) {
    auto* ev = static_cast<XEvent*>(xe);
    if (ev->type != KeyPress) return GDK_FILTER_CONTINUE;
    Display* dpy = GDK_DISPLAY_XDISPLAY(gdk_display_get_default());
    if (ev->xkey.keycode != XKeysymToKeycode(dpy, XK_v) || !(ev->xkey.state & ControlMask) || !(ev->xkey.state & Mod1Mask))
        return GDK_FILTER_CONTINUE;
    Toggle();
    return GDK_FILTER_REMOVE;
}

static void GrabHotkey() {
    GdkDisplay* gd = gdk_display_get_default();
    if (g_wayland || !GDK_IS_X11_DISPLAY(gd)) return;
    Display* dpy = GDK_DISPLAY_XDISPLAY(gd);
    KeyCode v = XKeysymToKeycode(dpy, XK_v);
    gdk_x11_display_error_trap_push(gd);
    for (unsigned extra : {0u, (unsigned)LockMask, (unsigned)Mod2Mask, (unsigned)(LockMask | Mod2Mask)})
        XGrabKey(dpy, v, ControlMask | Mod1Mask | extra, DefaultRootWindow(dpy), True, GrabModeAsync, GrabModeAsync);
    gdk_x11_display_error_trap_pop_ignored(gd);
    gdk_window_add_filter(nullptr, OnXEvent, nullptr);
}

static std::string AutostartFile() { return ConfigPath("autostart/apolo.desktop"); }

static void SetAutostart(bool on) {
    if (!on) { g_unlink(AutostartFile().c_str()); return; }
    char* exe = g_file_read_link("/proc/self/exe", nullptr);
    if (!exe) return;
    g_mkdir_with_parents(ConfigPath("autostart").c_str(), 0700);
    char* quoted = g_shell_quote(exe);
    std::string text = std::string("[Desktop Entry]\nType=Application\nName=Apolo\nIcon=apolo\nExec=") + quoted + " --hidden\n";
    g_file_set_contents(AutostartFile().c_str(), text.c_str(), -1, nullptr);
    g_free(quoted);
    g_free(exe);
}

static void BuildTray(GtkApplication* app) {
    AppIndicator* ind = app_indicator_new("apolo", "apolo-symbolic", APP_INDICATOR_CATEGORY_HARDWARE);
    app_indicator_set_status(ind, APP_INDICATOR_STATUS_ACTIVE);
    app_indicator_set_title(ind, "Apolo");

    GtkWidget* menu = gtk_menu_new();
    GtkWidget* open = gtk_menu_item_new_with_label("Abrir");
    GtkWidget* autostart = gtk_check_menu_item_new_with_label("Iniciar con la sesión");
    GtkWidget* quit = gtk_menu_item_new_with_label("Salir");
    gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(autostart), g_file_test(AutostartFile().c_str(), G_FILE_TEST_EXISTS));
    g_signal_connect(open, "activate", G_CALLBACK(+[](GtkMenuItem*, gpointer) {
        // Tras cerrarse el menú, para que no nos quite el foco.
        g_timeout_add(120, +[](gpointer) -> gboolean { OpenPanel(); return G_SOURCE_REMOVE; }, nullptr);
    }), nullptr);
    g_signal_connect(autostart, "toggled", G_CALLBACK(+[](GtkCheckMenuItem* i, gpointer) {
        SetAutostart(gtk_check_menu_item_get_active(i));
    }), nullptr);
    g_signal_connect(quit, "activate", G_CALLBACK(+[](GtkMenuItem*, gpointer a) {
        ClosePanel();
        g_application_quit(G_APPLICATION(a));
    }), app);
    for (GtkWidget* item : {open, autostart, quit}) gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
    gtk_widget_show_all(menu);
    app_indicator_set_menu(ind, GTK_MENU(menu));
    app_indicator_set_secondary_activate_target(ind, open);  // clic central
}

// Una sola instancia: volver a ejecutar "apolo" abre o cierra el panel de la que ya está.
static int OnCommandLine(GApplication* app, GApplicationCommandLine* cl, gpointer) {
    int argc;
    char** argv = g_application_command_line_get_arguments(cl, &argc);
    bool hidden = argc > 1 && std::string(argv[1]) == "--hidden";
    g_strfreev(argv);
    static bool started;
    if (!started) {
        started = true;
        g_application_hold(app);
        BuildTray(GTK_APPLICATION(app));
        GrabHotkey();
        if (!hidden) OpenPanel();
    } else if (!hidden && g_get_monotonic_time() - g_closedAt > 300000) {
        Toggle();
    }
    return 0;
}

int main(int argc, char** argv) {
    g_wayland = g_getenv("WAYLAND_DISPLAY") != nullptr;
    // Con XWayland el panel se puede colocar junto a la bandeja; en Wayland puro lo decide el compositor.
    gdk_set_allowed_backends("x11,wayland,*");
    GtkApplication* app = gtk_application_new("io.github.danimnr.Apolo", G_APPLICATION_HANDLES_COMMAND_LINE);
    g_signal_connect(app, "command-line", G_CALLBACK(OnCommandLine), nullptr);
    int status = g_application_run(G_APPLICATION(app), argc, argv);
    g_object_unref(app);
    return status;
}
