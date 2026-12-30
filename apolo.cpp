// Apolo: mezclador de volumen por aplicación para Windows 11.
// En reposo solo existe una ventana oculta con el icono de bandeja; toda la UI
// y los objetos de audio se crean al abrir el panel y se destruyen al cerrarlo.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <shlobj.h>
#include <dwmapi.h>
#include <d2d1.h>
#include <dwrite.h>
#include <mmdeviceapi.h>
#include <audiopolicy.h>
#include <endpointvolume.h>
#include <algorithm>
#include <cmath>
#include <cwchar>
#include <string>
#include <vector>

template <class T> void Release(T*& p) { if (p) { p->Release(); p = nullptr; } }

static const wchar_t* kCtlClass = L"Apolo.Ctl";
static const wchar_t* kUiClass = L"Apolo.Panel";
static const wchar_t* kRegKey = L"Software\\Apolo";
static const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const wchar_t* kSystemKey = L"*system";
static const wchar_t* kMasterKey = L"*master";
enum : UINT { WM_APP_TRAY = WM_APP + 1, WM_APP_SHOW };
enum : int { HOTKEY_ID = 1, TIMER_ID = 1, PIN_TIMER = 2, CMD_OPEN = 1, CMD_AUTOSTART, CMD_EXIT };

// Geometría en DIPs.
constexpr float W = 400, PAD = 16, HEADER = 44, ROW = 56, ICON = 30, SETTINGS_H = 292;
constexpr float LIST_TOP = HEADER + 4;

// ------------------------------------------------------------------ audio
struct App {
    std::wstring key, name;
    std::vector<ISimpleAudioVolume*> vol;
    std::vector<IAudioMeterInformation*> meter;
    float level = 0, peak = 0;
    bool muted = false;
};

struct Visual {  // estado que sobrevive a los refrescos de sesiones
    std::wstring key;
    ID2D1Bitmap* icon = nullptr;
    float zoom = 1, fade = 0, mute = 0;
};

static HINSTANCE g_inst;
static HWND g_ctl, g_ui;
static ULONGLONG g_closedAt;
static IMMDeviceEnumerator* g_devices;
static IAudioEndpointVolume* g_master;
static std::vector<App> g_apps;
static std::vector<App> g_system;  // sonidos del sistema (0 o 1): van en ajustes, no en la lista
static std::vector<Visual> g_visuals;

static void FreeApps(std::vector<App>& apps) {
    for (auto& a : apps) {
        for (auto*& v : a.vol) Release(v);
        for (auto*& m : a.meter) Release(m);
    }
    apps.clear();
}

static std::wstring ProcessPath(DWORD pid) {
    wchar_t buf[1024];
    DWORD n = ARRAYSIZE(buf);
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return L"";
    bool ok = QueryFullProcessImageNameW(h, 0, buf, &n) != 0;
    CloseHandle(h);
    return ok ? std::wstring(buf, n) : L"";
}

static std::wstring FriendlyName(const std::wstring& path) {
    DWORD ignored, size = GetFileVersionInfoSizeW(path.c_str(), &ignored);
    if (size) {
        std::vector<BYTE> data(size);
        struct Lang { WORD lang, page; }* tr;
        UINT len;
        if (GetFileVersionInfoW(path.c_str(), 0, size, data.data()) &&
            VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation", (void**)&tr, &len) && len >= sizeof(Lang)) {
            wchar_t query[64];
            swprintf_s(query, L"\\StringFileInfo\\%04x%04x\\FileDescription", tr->lang, tr->page);
            wchar_t* desc;
            if (VerQueryValueW(data.data(), query, (void**)&desc, &len) && len > 1) return desc;
        }
    }
    size_t slash = path.find_last_of(L'\\');
    std::wstring file = path.substr(slash + 1);
    size_t dot = file.find_last_of(L'.');
    return file.substr(0, dot);
}

static void AddSession(std::vector<App>& apps, IAudioSessionControl* ctl) {
    IAudioSessionControl2* c2 = nullptr;
    if (FAILED(ctl->QueryInterface(IID_PPV_ARGS(&c2)))) return;
    AudioSessionState state = AudioSessionStateExpired;
    c2->GetState(&state);
    std::wstring key;
    if (c2->IsSystemSoundsSession() == S_OK) key = kSystemKey;
    else {
        DWORD pid = 0;
        c2->GetProcessId(&pid);
        if (pid) key = ProcessPath(pid);
    }
    ISimpleAudioVolume* vol = nullptr;
    if (state != AudioSessionStateExpired && !key.empty() && SUCCEEDED(c2->QueryInterface(IID_PPV_ARGS(&vol)))) {
        auto it = std::find_if(apps.begin(), apps.end(), [&](const App& a) { return a.key == key; });
        if (it == apps.end()) {
            App a;
            a.key = key;
            apps.push_back(std::move(a));
            it = apps.end() - 1;
        }
        float level = 0;
        BOOL mute = FALSE;
        vol->GetMasterVolume(&level);
        vol->GetMute(&mute);
        it->muted = it->vol.empty() ? mute != 0 : it->muted && mute;
        it->level = std::max(it->level, level);
        it->vol.push_back(vol);
        IAudioMeterInformation* meter = nullptr;
        if (SUCCEEDED(c2->QueryInterface(IID_PPV_ARGS(&meter)))) it->meter.push_back(meter);
    }
    c2->Release();
}

static void RefreshAudio() {
    std::vector<App> apps;
    Release(g_master);
    IMMDevice* def = nullptr;
    if (SUCCEEDED(g_devices->GetDefaultAudioEndpoint(eRender, eMultimedia, &def))) {
        def->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, (void**)&g_master);
        def->Release();
    }
    // Todos los dispositivos de salida: una app puede estar enviada a otro distinto del predeterminado.
    IMMDeviceCollection* list = nullptr;
    if (SUCCEEDED(g_devices->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &list))) {
        UINT count = 0;
        list->GetCount(&count);
        for (UINT d = 0; d < count; d++) {
            IMMDevice* dev = nullptr;
            IAudioSessionManager2* mgr = nullptr;
            IAudioSessionEnumerator* sessions = nullptr;
            if (SUCCEEDED(list->Item(d, &dev)) &&
                SUCCEEDED(dev->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, (void**)&mgr)) &&
                SUCCEEDED(mgr->GetSessionEnumerator(&sessions))) {
                int n = 0;
                sessions->GetCount(&n);
                for (int i = 0; i < n; i++) {
                    IAudioSessionControl* ctl = nullptr;
                    if (SUCCEEDED(sessions->GetSession(i, &ctl))) { AddSession(apps, ctl); ctl->Release(); }
                }
            }
            Release(sessions);
            Release(mgr);
            Release(dev);
        }
        list->Release();
    }
    for (auto& a : apps) {
        auto old = std::find_if(g_apps.begin(), g_apps.end(), [&](const App& o) { return o.key == a.key; });
        if (old != g_apps.end()) { a.name = old->name; a.peak = old->peak; }
        else a.name = a.key == kSystemKey ? L"Sonidos del sistema" : FriendlyName(a.key);
    }
    std::sort(apps.begin(), apps.end(), [](const App& a, const App& b) {
        bool as = a.key == kSystemKey, bs = b.key == kSystemKey;
        if (as != bs) return bs;
        int c = _wcsicmp(a.name.c_str(), b.name.c_str());
        return c ? c < 0 : a.key < b.key;
    });
    FreeApps(g_apps);
    FreeApps(g_system);
    if (!apps.empty() && apps.back().key == kSystemKey) {  // el orden los deja al final
        g_system.push_back(std::move(apps.back()));
        apps.pop_back();
    }
    g_apps.swap(apps);
}

static App* FindApp(const std::wstring& key) {
    for (auto& a : g_apps) if (a.key == key) return &a;
    return nullptr;
}

static void SetLevel(App& a, float v) {
    a.level = std::clamp(v, 0.f, 1.f);
    for (auto* s : a.vol) s->SetMasterVolume(a.level, nullptr);
    if (a.muted && a.level > 0) {
        a.muted = false;
        for (auto* s : a.vol) s->SetMute(FALSE, nullptr);
    }
}

static void ToggleMute(App& a) {
    a.muted = !a.muted;
    for (auto* s : a.vol) s->SetMute(a.muted, nullptr);
}

// Ajustes del fondo: se desenfoca una captura de lo que había detrás al abrir.
static bool g_settings;
static int g_blur = 60, g_tint = 45;  // 0..100
static float g_view;                  // fundido entre mezclador (0) y ajustes (1)
static std::vector<UINT32> g_shot;
static int g_shotW, g_shotH;

// ------------------------------------------------------------------ registro
static void RegWrite(const wchar_t* key, const wchar_t* name, const std::wstring& value) {
    RegSetKeyValueW(HKEY_CURRENT_USER, key, name, REG_SZ, value.c_str(), (DWORD)((value.size() + 1) * sizeof(wchar_t)));
}

static int RegNumber(const wchar_t* name, int fallback) {
    DWORD v = 0, size = sizeof(v);
    return RegGetValueW(HKEY_CURRENT_USER, kRegKey, name, RRF_RT_REG_DWORD, nullptr, &v, &size) ? fallback : (int)v;
}

static void SaveSettings() {
    const struct { const wchar_t* name; DWORD value; } all[] =
        {{L"Blur", (DWORD)g_blur}, {L"Tint", (DWORD)g_tint}};
    for (auto& s : all) RegSetKeyValueW(HKEY_CURRENT_USER, kRegKey, s.name, REG_DWORD, &s.value, sizeof(DWORD));
}

static bool AutoStartEnabled() {
    return RegGetValueW(HKEY_CURRENT_USER, kRunKey, L"Apolo", RRF_RT_REG_SZ, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
}

// ------------------------------------------------------------------ dibujo
static ID2D1Factory* g_d2d;
static IDWriteFactory* g_dwrite;
static ID2D1DCRenderTarget* g_rt;
static ID2D1Bitmap* g_back;  // fondo desenfocado (modo ajustable)
static ID2D1SolidColorBrush* g_brush;
static ID2D1StrokeStyle* g_round;
static IDWriteTextFormat *g_fTitle, *g_fText, *g_fTextC, *g_fSmall, *g_fSmallR, *g_fSmallC;
static HDC g_mem;
static HBITMAP g_dib;
static int g_pxW, g_pxH;
static float g_dpi = 96, g_height = 300, g_scroll, g_open;
static POINT g_anchor;  // esquina inferior derecha del panel, en px
static float g_mx = -1000, g_my = -1000;
static ULONGLONG g_lastTick, g_lastRefresh;
static UINT g_interval;
enum Drag { DRAG_NONE, DRAG_MASTER, DRAG_APP, DRAG_SYSTEM, DRAG_BLUR, DRAG_TINT };
static Drag g_drag;
static std::wstring g_dragKey;


static Visual& VisualOf(const std::wstring& key) {
    for (auto& v : g_visuals) if (v.key == key) return v;
    Visual v;
    v.key = key;
    g_visuals.push_back(v);
    return g_visuals.back();
}

static ID2D1Bitmap* LoadIconBitmap(const std::wstring& key) {
    constexpr int N = 64;
    HICON icon = nullptr;
    int own_id = key == kSystemKey ? 4 : key == kMasterKey ? 5 : 0;
    if (own_id) icon = (HICON)LoadImageW(g_inst, MAKEINTRESOURCEW(own_id), IMAGE_ICON, N, N, LR_DEFAULTCOLOR);
    else SHDefExtractIconW(key.c_str(), 0, 0, &icon, nullptr, N);
    bool own = icon != nullptr;
    if (!icon) icon = LoadIconW(nullptr, IDI_APPLICATION);

    BITMAPINFO bi = {{sizeof(BITMAPINFOHEADER), N, -N, 1, 32, BI_RGB}};
    UINT32* bits = nullptr;
    HDC dc = CreateCompatibleDC(nullptr);
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void**)&bits, nullptr, 0);
    ID2D1Bitmap* out = nullptr;
    if (bmp) {
        HGDIOBJ old = SelectObject(dc, bmp);
        DrawIconEx(dc, 0, 0, icon, N, N, 0, nullptr, DI_NORMAL);
        GdiFlush();
        // Iconos antiguos sin canal alfa: hacer opaco lo pintado.
        if (std::none_of(bits, bits + N * N, [](UINT32 p) { return p >> 24; }))
            for (int i = 0; i < N * N; i++) if (bits[i]) bits[i] |= 0xFF000000;
        g_rt->CreateBitmap(D2D1::SizeU(N, N), bits, N * 4,
            D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)), &out);
        SelectObject(dc, old);
        DeleteObject(bmp);
    }
    DeleteDC(dc);
    if (own) DestroyIcon(icon);
    return out;
}

static void CaptureBehind(int x, int y, int w, int h) {
    BITMAPINFO bi = {{sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB}};
    UINT32* bits = nullptr;
    HDC screen = GetDC(nullptr), dc = CreateCompatibleDC(screen);
    HBITMAP bmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, (void**)&bits, nullptr, 0);
    if (bmp) {
        HGDIOBJ old = SelectObject(dc, bmp);
        BitBlt(dc, 0, 0, w, h, screen, x, y, SRCCOPY);
        GdiFlush();
        g_shot.assign(bits, bits + (size_t)w * h);
        g_shotW = w;
        g_shotH = h;
        SelectObject(dc, old);
        DeleteObject(bmp);
    }
    DeleteDC(dc);
    ReleaseDC(nullptr, screen);
}

// Media móvil sobre una línea: coste independiente del radio.
static void BoxLine(const UINT32* src, UINT32* dst, int n, int step, int radius) {
    auto at = [&](int i) { return src[(size_t)std::clamp(i, 0, n - 1) * step]; };
    int r = 0, g = 0, b = 0, count = radius * 2 + 1;
    auto add = [&](UINT32 p, int sign) {
        r += sign * (int)((p >> 16) & 255);
        g += sign * (int)((p >> 8) & 255);
        b += sign * (int)(p & 255);
    };
    for (int i = -radius; i <= radius; i++) add(at(i), 1);
    for (int i = 0; i < n; i++) {
        dst[(size_t)i * step] = 0xFF000000 | (r / count) << 16 | (g / count) << 8 | (b / count);
        add(at(i + radius + 1), 1);
        add(at(i - radius), -1);
    }
}

static void BuildBackground() {
    Release(g_back);
    if (g_shot.empty()) return;
    std::vector<UINT32> a = g_shot, b(a.size());
    int radius = (int)lroundf(g_blur * 0.24f * g_dpi / 96);
    for (int pass = 0; pass < 3; pass++) {  // tres pasadas de caja ≈ gaussiano
        for (int y = 0; y < g_shotH; y++) BoxLine(&a[(size_t)y * g_shotW], &b[(size_t)y * g_shotW], g_shotW, 1, radius);
        for (int x = 0; x < g_shotW; x++) BoxLine(&b[x], &a[x], g_shotH, g_shotW, radius);
    }
    // Material esmerilado, para que sobre un fondo negro siga pareciendo cristal y no un hueco:
    // más color, el negro levantado a grafito y un grano fino.
    UINT32 seed = 0x9E3779B9;
    for (UINT32& p : a) {
        int c[3] = {(int)(p & 255), (int)((p >> 8) & 255), (int)((p >> 16) & 255)};
        int luma = (c[0] + c[1] * 6 + c[2] * 3) / 10;
        seed = seed * 1664525 + 1013904223;
        int grain = (int)(seed >> 29) - 4;
        UINT32 out = 0xFF000000;
        for (int i = 0; i < 3; i++) {
            int v = std::clamp(luma + (c[i] - luma) * 3 / 2, 0, 255);
            const int floor = i == 0 ? 60 : 50;  // un punto azulado
            v = std::clamp(floor + v * (255 - floor) / 255 + grain, 0, 255);
            out |= (UINT32)v << (i * 8);
        }
        p = out;
    }
    g_rt->CreateBitmap(D2D1::SizeU(g_shotW, g_shotH), a.data(), g_shotW * 4,
        D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE)), &g_back);
}

static ID2D1SolidColorBrush* Color(UINT32 rgb, float alpha = 1) {
    g_brush->SetColor(D2D1::ColorF(rgb, alpha * g_open));
    return g_brush;
}

static void Text(const wchar_t* s, IDWriteTextFormat* f, D2D1_RECT_F r, UINT32 rgb, float alpha = 1) {
    g_rt->DrawText(s, (UINT32)wcslen(s), f, r, Color(rgb, alpha), D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

static void RoundRect(D2D1_RECT_F r, float radius, UINT32 rgb, float alpha) {
    g_rt->FillRoundedRectangle(D2D1::RoundedRect(r, radius, radius), Color(rgb, alpha));
}

static void DrawIcon(const std::wstring& key, D2D1_RECT_F r, float alpha) {
    Visual& v = VisualOf(key);
    if (!v.icon) v.icon = LoadIconBitmap(key);
    if (v.icon) g_rt->DrawBitmap(v.icon, r, alpha * g_open * (1 - 0.6f * v.mute), D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    if (v.mute > 0.01f)
        g_rt->DrawLine({r.left + 2, r.bottom - 2}, {r.right - 2, r.top + 2}, Color(0xFF6B6B, v.mute), 2.5f, g_round);
}

static D2D1_RECT_F Square(float cx, float cy, float side) {
    return {cx - side / 2, cy - side / 2, cx + side / 2, cy + side / 2};
}

static void Slider(float x0, float x1, float y, float value, float peak, bool hot) {
    float x = x0 + (x1 - x0) * value;
    g_rt->DrawLine({x0, y}, {x1, y}, Color(0xFFFFFF, 0.16f), 4, g_round);
    if (value > 0) g_rt->DrawLine({x0, y}, {x, y}, Color(0x60CDFF), 4, g_round);
    if (peak > 0.005f) g_rt->DrawLine({x0, y}, {x0 + (x - x0) * std::min(1.f, peak), y}, Color(0xFFFFFF, 0.75f), 2, g_round);
    g_rt->FillEllipse(D2D1::Ellipse({x, y}, hot ? 8.f : 6.f, hot ? 8.f : 6.f), Color(0xFFFFFF));
}

// Posiciones compartidas entre dibujo y ratón.
static float RowTop(int i) { return LIST_TOP + ROW * (i + 1) - g_scroll; }  // fila 0 = volumen general (fija)
constexpr float SL_X0 = PAD + 52, SL_X1 = W - PAD - 40;
constexpr float GEAR_X = W - PAD - 10, GEAR_HOME = PAD + 10, GEAR_Y = 24;
constexpr float BLUR_Y = 100, TINT_Y = 178, SYS_Y = 262, SET_X0 = PAD + 8, SET_X1 = W - PAD - 52;

static void PaintMixer();
static void PaintSettings();

static void Glow(D2D1_POINT_2F center, float radius, UINT32 rgb, float alpha) {
    D2D1_GRADIENT_STOP stops[] = {{0, D2D1::ColorF(rgb, alpha)}, {0.5f, D2D1::ColorF(rgb, alpha * 0.4f)}, {1, D2D1::ColorF(rgb, 0)}};
    ID2D1GradientStopCollection* list = nullptr;
    ID2D1RadialGradientBrush* brush = nullptr;
    if (SUCCEEDED(g_rt->CreateGradientStopCollection(stops, 3, &list)) &&
        SUCCEEDED(g_rt->CreateRadialGradientBrush(D2D1::RadialGradientBrushProperties(center, {0, 0}, radius, radius), list, &brush)))
        g_rt->FillRectangle({0, 0, W, g_height}, brush);
    Release(brush);
    Release(list);
}

static void Paint() {
    RECT px = {0, 0, g_pxW, g_pxH};
    g_rt->BindDC(g_mem, &px);
    g_rt->BeginDraw();
    g_rt->Clear(D2D1::ColorF(0x202024));  // base por si no hubiera captura del fondo
    if (g_back) {  // la captura cubre la altura máxima; el panel ocupa su parte inferior
        float h = g_shotH * 96 / g_dpi;
        g_rt->DrawBitmap(g_back, {0, g_height - h, W, g_height}, 1);
    }
    g_rt->FillRectangle({0, 0, W, g_height}, Color(0x101014, std::min(0.95f, g_tint / 100.f)));

    // Halos muy difusos y un filo de luz: dan profundidad aunque detrás no haya nada.
    Glow({W * 0.08f, 0}, 260, 0x4DA3FF, 0.17f);
    Glow({W * 0.95f, g_height}, 250, 0xB36BFF, 0.14f);
    g_rt->DrawRoundedRectangle(D2D1::RoundedRect({0.5f, 0.5f, W - 0.5f, g_height - 0.5f}, 8, 8), Color(0xFFFFFF, 0.12f), 1);

    float open = g_open;
    if (g_view < 0.999f) { g_open = open * (1 - g_view); PaintMixer(); }
    if (g_view > 0.001f) { g_open = open * g_view; PaintSettings(); }
    g_open = open;
    float e = g_view * g_view * (3 - 2 * g_view);
    Text(L"\uE713", g_fTextC, Square(GEAR_X + (GEAR_HOME - GEAR_X) * e, GEAR_Y, 24), 0xFFFFFF, 0.8f);
    if (g_rt->EndDraw() == D2DERR_RECREATE_TARGET) InvalidateRect(g_ui, nullptr, FALSE);
}

static void PaintSettings() {
    Text(L"Ajustes", g_fTitle, {GEAR_HOME + 18, 12, W / 2 + 40, 36}, 0xFFFFFF);
    Text(L"Esc para volver", g_fSmallR, {W / 2, 16, W - PAD, 36}, 0xFFFFFF, 0.45f);

    auto setting = [](const wchar_t* name, const wchar_t* help, float y, int value, float alpha, bool hot) {
        Text(name, g_fText, {PAD, y - 34, W - PAD, y - 14}, 0xFFFFFF, alpha);
        float save = g_open;
        g_open *= alpha;
        Slider(SET_X0, SET_X1, y, value / 100.f, 0, hot);
        g_open = save;
        wchar_t pct[16];
        swprintf_s(pct, L"%d %%", value);
        Text(pct, g_fSmallR, {SET_X1 + 4, y - 8, W - PAD, y + 10}, 0xFFFFFF, 0.65f);
        Text(help, g_fSmall, {PAD, y + 12, W - PAD, y + 30}, 0xFFFFFF, 0.55f);
    };
    setting(L"Intensidad del desenfoque", L"Sobre el fondo que había al abrir",
            BLUR_Y, g_blur, 1, g_drag == DRAG_BLUR);
    setting(L"Oscurecer el fondo", L"Más alto, más legible", TINT_Y, g_tint, 1, g_drag == DRAG_TINT);

    if (g_system.empty()) return;
    App& sys = g_system[0];
    Text(sys.name.c_str(), g_fText, {SL_X0 - 6, SYS_Y - 30, W - PAD, SYS_Y - 10}, 0xFFFFFF);
    Slider(SL_X0, SET_X1, SYS_Y, sys.level, sys.muted ? 0 : sys.peak, g_drag == DRAG_SYSTEM);
    wchar_t pct[16];
    swprintf_s(pct, L"%d %%", (int)lroundf(sys.level * 100));
    Text(pct, g_fSmallR, {SET_X1 + 4, SYS_Y - 8, W - PAD, SYS_Y + 10}, 0xFFFFFF, 0.65f);
    DrawIcon(sys.key, Square(PAD + 18, SYS_Y - 12, ICON), 1);
}

static void PaintMixer() {
    Text(L"Apolo", g_fTitle, {PAD, 12, W / 2, 36}, 0xFFFFFF);
    Text(L"Ctrl+Alt+V  \u00B7  Esc", g_fSmallR, {W / 2, 16, GEAR_X - 20, 36}, 0xFFFFFF, 0.45f);

    // Volumen general
    float master = 0;
    BOOL masterMute = FALSE;
    if (g_master) { g_master->GetMasterVolumeLevelScalar(&master); g_master->GetMute(&masterMute); }
    wchar_t pct[16];
    auto row = [&](float top, const wchar_t* name, float level, float peak, bool hot) {
        Text(name, g_fText, {SL_X0 - 6, top + 6, W - PAD, top + 26}, 0xFFFFFF);
        Slider(SL_X0, SL_X1, top + 38, level, peak, hot);
        swprintf_s(pct, L"%d", (int)lroundf(level * 100));
        Text(pct, g_fSmallR, {SL_X1 + 6, top + 30, SL_X1 + 36, top + 48}, 0xFFFFFF, 0.65f);
    };
    row(LIST_TOP, masterMute ? L"Volumen general (silenciado)" : L"Volumen general", master, 0, g_drag == DRAG_MASTER);
    DrawIcon(kMasterKey, Square(PAD + 18, LIST_TOP + ROW / 2, ICON * VisualOf(kMasterKey).zoom), 1);

    g_rt->PushAxisAlignedClip({0, LIST_TOP + ROW, W, g_height - 6}, D2D1_ANTIALIAS_MODE_ALIASED);
    for (int i = 0; i < (int)g_apps.size(); i++) {
        App& app = g_apps[i];
        float top = RowTop(i);
        if (top > g_height || top + ROW < LIST_TOP + ROW) continue;
        Visual& v = VisualOf(app.key);
        float save = g_open;
        g_open *= v.fade;
        if (g_my >= top && g_my < top + ROW && g_my >= LIST_TOP + ROW)
            RoundRect({PAD - 6, top + 2, W - PAD + 6, top + ROW - 2}, 8, 0xFFFFFF, 0.06f);
        row(top, app.name.c_str(), app.level, app.muted ? 0 : app.peak, g_drag == DRAG_APP && g_dragKey == app.key);
        DrawIcon(app.key, Square(PAD + 18, top + ROW / 2, ICON * v.zoom), 1);
        g_open = save;
    }
    g_rt->PopAxisAlignedClip();

}

static void Render() {
    if (!g_ui) return;
    Paint();
    HDC dc = GetDC(g_ui);
    BitBlt(dc, 0, 0, g_pxW, g_pxH, g_mem, 0, 0, SRCCOPY);
    ReleaseDC(g_ui, dc);
}

// Ajusta alto según el número de apps, anclado sobre la bandeja.
static void Fit() {
    MONITORINFO mi = {sizeof(mi)};
    GetMonitorInfoW(MonitorFromPoint(g_anchor, MONITOR_DEFAULTTONEAREST), &mi);
    float scale = g_dpi / 96;
    float maxH = (mi.rcWork.bottom - mi.rcWork.top) / scale - 24;
    float content = LIST_TOP + ROW * (g_apps.size() + 1) + 10;
    float list = std::min(content, maxH);
    g_height = list + (SETTINGS_H - list) * g_view;
    g_scroll = std::clamp(g_scroll, 0.f, std::max(0.f, content - list));
    int w = (int)lroundf(W * scale), h = (int)lroundf(g_height * scale);
    if (w != g_pxW || h != g_pxH) {
        BITMAPINFO bi = {{sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB}};
        void* bits;
        HBITMAP dib = CreateDIBSection(g_mem, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        SelectObject(g_mem, dib);
        if (g_dib) DeleteObject(g_dib);
        g_dib = dib;
        g_pxW = w;
        g_pxH = h;
        SetWindowPos(g_ui, HWND_TOPMOST, g_anchor.x - w, g_anchor.y - h, w, h, SWP_NOACTIVATE);
    }
}

static bool Approach(float& v, float target, float dt, float speed) {
    if (fabsf(target - v) < 0.002f) {
        bool changed = v != target;
        v = target;
        return changed;
    }
    v += (target - v) * (1 - expf(-speed * dt));
    return true;
}

static void SetInterval(UINT ms) {
    if (ms != g_interval) { g_interval = ms; SetTimer(g_ui, TIMER_ID, ms, nullptr); }
}

static void Tick() {
    ULONGLONG now = GetTickCount64();
    float dt = std::min(0.05f, (now - g_lastTick) / 1000.f);
    g_lastTick = now;
    bool anim = false, dirty = false;
    if (g_drag == DRAG_NONE && now - g_lastRefresh > 1000) {
        g_lastRefresh = now;
        RefreshAudio();
        Fit();
        dirty = true;
    }
    for (int i = 0; i < (int)g_apps.size(); i++) {
        App& app = g_apps[i];
        float peak = 0;
        for (auto* m : app.meter) { float p = 0; if (SUCCEEDED(m->GetPeakValue(&p))) peak = std::max(peak, p); }
        float shown = std::max(peak, app.peak - dt * 2);
        if (shown != app.peak) { app.peak = shown; dirty = true; }
        // Lupa estilo dock: crece según la cercanía del puntero a la columna de iconos.
        float cy = RowTop(i) + ROW / 2;
        float closeness = g_mx >= 0 && g_mx < SL_X0 - 6 && g_my >= LIST_TOP + ROW
            ? std::max(0.f, 1 - fabsf(g_my - cy) / (ROW * 1.4f)) : 0;
        Visual& v = VisualOf(app.key);
        anim |= Approach(v.zoom, 1 + 0.5f * closeness, dt, 18);
        anim |= Approach(v.fade, 1, dt, 12);
        anim |= Approach(v.mute, app.muted ? 1.f : 0.f, dt, 14);
    }
    BOOL masterMute = FALSE;
    if (g_master) g_master->GetMute(&masterMute);
    float nearMaster = g_mx >= 0 && g_mx < SL_X0 - 6 && !g_settings
        ? std::max(0.f, 1 - fabsf(g_my - (LIST_TOP + ROW / 2)) / (ROW * 1.4f)) : 0;
    anim |= Approach(VisualOf(kMasterKey).zoom, 1 + 0.35f * nearMaster, dt, 18);
    anim |= Approach(VisualOf(kMasterKey).mute, masterMute ? 1.f : 0.f, dt, 14);
    for (auto& app : g_system) {
        float peak = 0;
        for (auto* m : app.meter) { float p = 0; if (SUCCEEDED(m->GetPeakValue(&p))) peak = std::max(peak, p); }
        float shown = std::max(peak, app.peak - dt * 2);
        if (shown != app.peak) { app.peak = shown; dirty |= g_settings; }
        anim |= Approach(VisualOf(app.key).mute, app.muted ? 1.f : 0.f, dt, 14);
    }
    if (anim || dirty) Render();
    SetInterval(anim || g_drag ? 15 : 50);
}

static void Wake() {
    if (!g_ui) return;
    SetInterval(15);
    Render();
}

// ------------------------------------------------------------------ entrada
static int RowAt(float y) {
    if (y < LIST_TOP + ROW || y >= g_height - 6) return -1;
    int i = (int)((y - LIST_TOP - ROW + g_scroll) / ROW);
    return i < (int)g_apps.size() ? i : -1;
}

static void DragTo(float x) {
    if (g_drag == DRAG_SYSTEM) {
        if (!g_system.empty()) SetLevel(g_system[0], (x - SL_X0) / (SET_X1 - SL_X0));
        return;
    }
    if (g_drag == DRAG_BLUR || g_drag == DRAG_TINT) {
        int v = (int)lroundf(std::clamp((x - SET_X0) / (SET_X1 - SET_X0), 0.f, 1.f) * 100);
        if (g_drag == DRAG_TINT) g_tint = v;
        else if (v != g_blur) { g_blur = v; BuildBackground(); }
        return;
    }
    float v = std::clamp((x - SL_X0) / (SL_X1 - SL_X0), 0.f, 1.f);
    if (g_drag == DRAG_MASTER && g_master) {
        g_master->SetMasterVolumeLevelScalar(v, nullptr);
        g_master->SetMute(FALSE, nullptr);
    } else if (g_drag == DRAG_APP) {
        if (App* a = FindApp(g_dragKey)) SetLevel(*a, v);
    }
}

// Cambio de vista: se funden y el panel cambia de alto, un fotograma por refresco de pantalla.
static void SwitchView(bool settings) {
    g_settings = settings;
    const float from = g_view, to = settings ? 1.f : 0.f;
    LARGE_INTEGER freq, start, now;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&start);
    float t = 0;
    while (t < 1) {
        DwmFlush();
        QueryPerformanceCounter(&now);
        t = std::min(1.f, (float)(now.QuadPart - start.QuadPart) / freq.QuadPart / 0.22f);
        float left = 1 - t;
        g_view = from + (to - from) * (1 - left * left * left);
        Fit();
        Render();
    }
}

static void MouseDown(float x, float y) {
    if (fabsf(x - (g_settings ? GEAR_HOME : GEAR_X)) < 16 && fabsf(y - GEAR_Y) < 16) {
        SwitchView(!g_settings);
    } else if (g_settings) {
        if (!g_system.empty() && fabsf(y - (SYS_Y - 8)) < 20) {
            if (x < SL_X0 - 8) ToggleMute(g_system[0]);
            else if (x <= SET_X1 + 8) g_drag = DRAG_SYSTEM;
        }
        else if (fabsf(y - BLUR_Y) < 14) g_drag = DRAG_BLUR;
        else if (fabsf(y - TINT_Y) < 14) g_drag = DRAG_TINT;
    } else if (y >= LIST_TOP && y < LIST_TOP + ROW) {
        if (x < SL_X0 - 8 && g_master) {
            BOOL m = FALSE;
            g_master->GetMute(&m);
            g_master->SetMute(!m, nullptr);
        } else if (x >= SL_X0 - 8 && x <= SL_X1 + 8) g_drag = DRAG_MASTER;
    } else {
        int i = RowAt(y);
        if (i < 0) return;
        App& app = g_apps[i];
        float top = RowTop(i);
        if (x < SL_X0 - 8) ToggleMute(app);
        else if (x <= SL_X1 + 8 && y > top + 24) { g_drag = DRAG_APP; g_dragKey = app.key; }
    }
    if (g_drag) { SetCapture(g_ui); DragTo(x); }
}

static void Wheel(float x, float y, float steps) {
    if (g_settings) {
        if (!g_system.empty() && fabsf(y - (SYS_Y - 8)) < 20) SetLevel(g_system[0], g_system[0].level + steps * 0.02f);
        return;
    }
    float delta = steps * 0.02f;
    if (y >= LIST_TOP && y < LIST_TOP + ROW && g_master) {
        float v = 0;
        g_master->GetMasterVolumeLevelScalar(&v);
        g_master->SetMasterVolumeLevelScalar(std::clamp(v + delta, 0.f, 1.f), nullptr);
    } else {
        int i = RowAt(y);
        if (i >= 0 && x >= SL_X0 - 8 && x <= SL_X1 + 40) SetLevel(g_apps[i], g_apps[i].level + delta);
        else { g_scroll -= steps * ROW / 2; Fit(); }
    }
}

// ------------------------------------------------------------------ panel
static void Animate(bool opening);

static void ClosePanel() {
    static bool closing;
    if (!g_ui || closing) return;
    closing = true;
    KillTimer(g_ui, TIMER_ID);
    Animate(false);
    DestroyWindow(g_ui);
    closing = false;
}

static void FreePanel() {
    for (auto& v : g_visuals) Release(v.icon);
    std::vector<Visual>().swap(g_visuals);
    FreeApps(g_apps);
    FreeApps(g_system);
    std::vector<App>().swap(g_apps);
    std::vector<App>().swap(g_system);
    Release(g_master);
    Release(g_devices);
    Release(g_brush);
    Release(g_back);
    std::vector<UINT32>().swap(g_shot);
    Release(g_rt);
    Release(g_round);
    Release(g_fTitle); Release(g_fText); Release(g_fTextC); Release(g_fSmall); Release(g_fSmallR); Release(g_fSmallC);
    Release(g_dwrite);
    Release(g_d2d);
    if (g_mem) DeleteDC(g_mem);
    if (g_dib) DeleteObject(g_dib);
    g_mem = nullptr;
    g_dib = nullptr;
    g_pxW = g_pxH = 0;
    g_ui = nullptr;
    g_closedAt = GetTickCount64();
    CoFreeUnusedLibraries();
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
}

static IDWriteTextFormat* Format(float size, DWRITE_FONT_WEIGHT weight, DWRITE_TEXT_ALIGNMENT align,
                                 const wchar_t* font = L"Segoe UI Variable Text") {
    IDWriteTextFormat* f = nullptr;
    g_dwrite->CreateTextFormat(font, nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"es-ES", &f);
    f->SetTextAlignment(align);
    f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    DWRITE_TRIMMING trim = {DWRITE_TRIMMING_GRANULARITY_CHARACTER};
    IDWriteInlineObject* dots = nullptr;
    if (SUCCEEDED(g_dwrite->CreateEllipsisTrimmingSign(f, &dots))) { f->SetTrimming(&trim, dots); dots->Release(); }
    return f;
}

static LRESULT CALLBACK UiProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    float scale = g_dpi / 96;
    float x = GET_X_LPARAM(l) / scale, y = GET_Y_LPARAM(l) / scale;
    switch (m) {
    case WM_NCCALCSIZE: return 0;  // sin marco, pero conservando sombra y fondo acrílico
    case WM_NCHITTEST: return HTCLIENT;
    case WM_NCACTIVATE: return DefWindowProcW(h, m, w, -1);  // no repintar el marco clásico encima
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(h, &ps);
        Paint();
        BitBlt(ps.hdc, 0, 0, g_pxW, g_pxH, g_mem, 0, 0, SRCCOPY);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_TIMER: Tick(); return 0;
    case WM_MOUSEMOVE: {
        g_mx = x;
        g_my = y;
        TRACKMOUSEEVENT tme = {sizeof(tme), TME_LEAVE, h};
        TrackMouseEvent(&tme);
        if (g_drag) DragTo(x);
        Wake();
        return 0;
    }
    case WM_MOUSELEAVE: g_mx = g_my = -1000; Wake(); return 0;
    case WM_LBUTTONDOWN: MouseDown(x, y); Wake(); return 0;
    case WM_LBUTTONUP: if (g_drag) ReleaseCapture(); return 0;
    case WM_CAPTURECHANGED:
        if (g_drag == DRAG_BLUR || g_drag == DRAG_TINT) SaveSettings();
        g_drag = DRAG_NONE;
        return 0;
    case WM_MOUSEWHEEL: {
        POINT p = {GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        ScreenToClient(h, &p);
        Wheel(p.x / scale, p.y / scale, GET_WHEEL_DELTA_WPARAM(w) / (float)WHEEL_DELTA);
        Wake();
        return 0;
    }
    case WM_KEYDOWN:
        if (w == VK_ESCAPE) { if (g_settings) { SwitchView(false); Wake(); } else ClosePanel(); }
        return 0;
    case WM_ACTIVATE:
        if (LOWORD(w) == WA_INACTIVE) PostMessageW(h, WM_CLOSE, 0, 0);
        return 0;
    case WM_CLOSE: ClosePanel(); return 0;
    case WM_DESTROY: FreePanel(); return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

// Entrada y salida al estilo de Windows 11: el panel entero se funde mientras sube (o baja) unos píxeles.
// Un paso por refresco de pantalla (DwmFlush); duran poco, así que no hace falta un temporizador.
constexpr float SLIDE_DIPS = 40, IN_SECONDS = 0.26f, OUT_SECONDS = 0.15f;

// shown ∈ [0, 1] es la opacidad; rest ∈ [0, 1] lo que falta por subir.
static void Pose(float shown, float rest) {
    SetLayeredWindowAttributes(g_ui, 0, (BYTE)lroundf(shown * 255), LWA_ALPHA);
    SetWindowPos(g_ui, nullptr, g_anchor.x - g_pxW,
                 g_anchor.y - g_pxH + (int)lroundf(SLIDE_DIPS * rest * g_dpi / 96),
                 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

static void Animate(bool opening) {
    LARGE_INTEGER freq, start, now;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&start);
    const float length = opening ? IN_SECONDS : OUT_SECONDS;
    float t = 0;
    while (t < 1) {
        DwmFlush();
        QueryPerformanceCounter(&now);
        t = std::min(1.f, (float)(now.QuadPart - start.QuadPart) / freq.QuadPart / length);
        float left = 1 - t;
        if (opening)  // frena al llegar; la opacidad va algo por delante del movimiento
            Pose(1 - left * left * left, left * left * left * left);
        else          // sale acelerando
            Pose(1 - t * t, t * t * t * 0.6f);
    }
}

static void OpenPanel() {
    if (g_ui) { SetForegroundWindow(g_ui); return; }
    POINT cursor;
    GetCursorPos(&cursor);
    MONITORINFO mi = {sizeof(mi)};
    GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST), &mi);

    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&g_devices)))) return;
    g_ui = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_LAYERED, kUiClass, L"Apolo", WS_POPUP | WS_THICKFRAME,
                           mi.rcWork.right - 1, mi.rcWork.bottom - 1, 1, 1, nullptr, nullptr, g_inst, nullptr);
    g_dpi = (float)GetDpiForWindow(g_ui);
    int margin = MulDiv(12, (int)g_dpi, 96);
    g_anchor = {mi.rcWork.right - margin, mi.rcWork.bottom - margin};

    BOOL dark = TRUE;
    DwmSetWindowAttribute(g_ui, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    int corner = DWMWCP_ROUND;
    DwmSetWindowAttribute(g_ui, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));

    D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &g_d2d);
    DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)&g_dwrite);
    // Render por software: no se carga el controlador de la GPU ni se compite con el juego.
    auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), g_dpi, g_dpi);
    g_d2d->CreateDCRenderTarget(&props, &g_rt);
    g_rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    g_rt->CreateSolidColorBrush(D2D1::ColorF(0), &g_brush);
    g_d2d->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND), nullptr, 0, &g_round);
    g_fTitle = Format(16, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING);
    g_fText = Format(13, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING);
    g_fTextC = Format(18, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER, L"Segoe Fluent Icons");
    g_fSmall = Format(11, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING);
    g_fSmallR = Format(11, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_TRAILING);
    g_fSmallC = Format(11, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
    g_mem = CreateCompatibleDC(nullptr);

    g_open = 1;
    g_scroll = g_view = 0;
    g_settings = false;
    g_blur = std::clamp(RegNumber(L"Blur", 60), 0, 100);
    g_tint = std::clamp(RegNumber(L"Tint", 45), 0, 100);
    g_mx = g_my = -1000;
    g_drag = DRAG_NONE;
    g_interval = 0;
    RefreshAudio();
    g_lastTick = g_lastRefresh = GetTickCount64();
    Fit();
    // Antes de mostrar la ventana, para no capturarse a sí misma.
    int maxPx = (int)(mi.rcWork.bottom - mi.rcWork.top) - 2 * margin;
    CaptureBehind(g_anchor.x - g_pxW, g_anchor.y - maxPx, g_pxW, maxPx);
    BuildBackground();
    for (auto& app : g_apps) VisualOf(app.key).fade = 1;  // lo que ya suena sale dibujado desde el principio
    // Se muestra totalmente transparente, se pinta el primer fotograma y entonces entra.
    BOOL still = TRUE;
    DwmSetWindowAttribute(g_ui, DWMWA_TRANSITIONS_FORCEDISABLED, &still, sizeof(still));
    Pose(0, 1);
    ShowWindow(g_ui, SW_SHOW);
    SetForegroundWindow(g_ui);
    Wake();
    Animate(true);
}

// ------------------------------------------------------------------ bandeja
// Glifo monocromo como los de sonido o wifi: blanco en barra oscura, negro en barra clara.
static HICON LoadTrayIcon() {
    DWORD light = 0, size = sizeof(light);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"SystemUsesLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size);
    int n = GetSystemMetricsForDpi(SM_CXSMICON, GetDpiForSystem());
    return (HICON)LoadImageW(g_inst, MAKEINTRESOURCEW(light ? 3 : 2), IMAGE_ICON, n, n, LR_DEFAULTCOLOR);
}

static NOTIFYICONDATAW g_nid;

static void AddTray() {
    Shell_NotifyIconW(NIM_ADD, &g_nid);
    Shell_NotifyIconW(NIM_SETVERSION, &g_nid);
}

// Windows 11 esconde los iconos nuevos tras la flecha "^". Esto muestra el nuestro junto al
// reloj, solo la primera vez: si el usuario lo oculta después, se respeta. La clave no está
// documentada; si cambia, simplemente no hace nada y el icono se puede arrastrar a mano.
static void ShowNextToClock() {
    HKEY root;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Control Panel\\NotifyIconSettings", 0, KEY_READ, &root)) return;
    wchar_t self[MAX_PATH];
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    wchar_t sub[64];
    for (DWORD i = 0, len = ARRAYSIZE(sub); !RegEnumKeyExW(root, i, sub, &len, 0, 0, 0, 0); i++, len = ARRAYSIZE(sub)) {
        wchar_t path[1024];
        DWORD size = sizeof(path);
        if (RegGetValueW(root, sub, L"ExecutablePath", RRF_RT_REG_SZ, nullptr, path, &size) || _wcsicmp(path, self)) continue;
        if (RegGetValueW(root, sub, L"IsPromoted", RRF_RT_ANY, nullptr, nullptr, nullptr) == ERROR_FILE_NOT_FOUND) {
            DWORD on = 1;
            RegSetKeyValueW(root, sub, L"IsPromoted", REG_DWORD, &on, sizeof(on));
        }
    }
    RegCloseKey(root);
}

static LRESULT CALLBACK CtlProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    static UINT taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    if (m == taskbarCreated) { AddTray(); return 0; }
    switch (m) {
    case WM_APP_TRAY:
        switch (LOWORD(l)) {
        case NIN_SELECT:
        case NIN_KEYSELECT:
            // Un clic sobre el icono con el panel abierto ya lo cerró al quitarle el foco: no reabrir.
            if (GetTickCount64() - g_closedAt > 400) OpenPanel();
            break;
        case WM_CONTEXTMENU: {
            HMENU menu = CreatePopupMenu();
            AppendMenuW(menu, MF_STRING, CMD_OPEN, L"Abrir\tCtrl+Alt+V");
            AppendMenuW(menu, MF_STRING | (AutoStartEnabled() ? MF_CHECKED : 0), CMD_AUTOSTART, L"Iniciar con Windows");
            AppendMenuW(menu, MF_STRING, CMD_EXIT, L"Salir");
            SetForegroundWindow(h);
            int cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, GET_X_LPARAM(w), GET_Y_LPARAM(w), 0, h, nullptr);
            DestroyMenu(menu);
            if (cmd == CMD_OPEN) OpenPanel();
            else if (cmd == CMD_EXIT) DestroyWindow(h);
            else if (cmd == CMD_AUTOSTART) {
                if (AutoStartEnabled()) RegDeleteKeyValueW(HKEY_CURRENT_USER, kRunKey, L"Apolo");
                else {
                    wchar_t exe[MAX_PATH];
                    GetModuleFileNameW(nullptr, exe, MAX_PATH);
                    RegWrite(kRunKey, L"Apolo", L"\"" + std::wstring(exe) + L"\"");
                }
            }
            break;
        }
        }
        return 0;
    case WM_HOTKEY: if (g_ui) ClosePanel(); else OpenPanel(); return 0;
    case WM_APP_SHOW: OpenPanel(); return 0;
    case WM_SETTINGCHANGE:  // cambio de tema claro/oscuro
        if (l && !wcscmp((const wchar_t*)l, L"ImmersiveColorSet")) {
            HICON old = g_nid.hIcon;
            g_nid.hIcon = LoadTrayIcon();
            Shell_NotifyIconW(NIM_MODIFY, &g_nid);
            DestroyIcon(old);
        }
        return 0;
    case WM_TIMER: KillTimer(h, PIN_TIMER); ShowNextToClock(); return 0;
    case WM_DESTROY:
        ClosePanel();
        Shell_NotifyIconW(NIM_DELETE, &g_nid);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    CreateMutexW(nullptr, FALSE, L"Local\\Apolo.SingleInstance");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {  // segunda ejecución: abre el panel de la primera
        if (HWND other = FindWindowW(kCtlClass, nullptr)) {
            DWORD pid = 0;
            GetWindowThreadProcessId(other, &pid);
            AllowSetForegroundWindow(pid);
            PostMessageW(other, WM_APP_SHOW, 0, 0);
        }
        return 0;
    }
    g_inst = inst;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))) return 1;

    WNDCLASSW wc = {};
    wc.hInstance = inst;
    wc.lpfnWndProc = CtlProc;
    wc.lpszClassName = kCtlClass;
    RegisterClassW(&wc);
    wc.lpfnWndProc = UiProc;
    wc.lpszClassName = kUiClass;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassW(&wc);

    g_ctl = CreateWindowExW(0, kCtlClass, L"Apolo", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, inst, nullptr);
    g_nid = {sizeof(g_nid)};
    g_nid.hWnd = g_ctl;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    g_nid.uCallbackMessage = WM_APP_TRAY;
    g_nid.uVersion = NOTIFYICON_VERSION_4;
    g_nid.hIcon = LoadTrayIcon();
    wcscpy_s(g_nid.szTip, L"Apolo \u00B7 Ctrl+Alt+V");
    AddTray();
    SetTimer(g_ctl, PIN_TIMER, 3000, nullptr);  // Explorer crea la entrada del icono con retraso
    RegisterHotKey(g_ctl, HOTKEY_ID, MOD_CONTROL | MOD_ALT | MOD_NOREPEAT, 'V');
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    CoUninitialize();
    return 0;
}
