"""Genera los iconos de Apolo (una lira) en assets/. Requiere Pillow."""
from pathlib import Path

from PIL import Image, ImageDraw

HERE = Path(__file__).parent
SIZES = (16, 20, 24, 32, 40, 48, 64, 256)
SS = 8  # supermuestreo para suavizar bordes

# La lira sobre una rejilla de 16x16, al estilo de los iconos de sistema de Windows 11.
# Brazo izquierdo como Bézier cúbicas (de la base a la punta); el derecho es su reflejo.
ARM = (((8, 14.4), (2.6, 14.4), (1.6, 10.2), (3.8, 7.6)),
       ((3.8, 7.6), (5.8, 5.2), (5.0, 2.0), (2.0, 1.6)))
YOKE = ((3.4, 4.0), (12.6, 4.0))        # travesaño
BRIDGE = ((5.2, 11.8), (10.8, 11.8))    # puente


def strings(size):
    """Con pocos píxeles, tres cuerdas se emborronan: se usan dos."""
    xs = (6.7, 9.3) if size <= 24 else (6.4, 8.0, 9.6)
    return [((x, YOKE[0][1]), (x, BRIDGE[0][1])) for x in xs]


def arms():
    """Los dos brazos como polilíneas."""
    left = []
    for p0, p1, p2, p3 in ARM:
        for i in range(33):
            t = i / 32
            left.append(tuple((1 - t) ** 3 * a + 3 * (1 - t) ** 2 * t * b + 3 * (1 - t) * t * t * c + t ** 3 * d
                              for a, b, c, d in zip(p0, p1, p2, p3)))
    return left, [(16 - x, y) for x, y in left]


def lyre(size, color, stroke, scale=1.0):
    """Lira centrada; stroke en unidades de la rejilla, scale encoge el dibujo dentro del lienzo."""
    n = size * SS
    img = Image.new("RGBA", (n, n))
    d = ImageDraw.Draw(img)
    unit = n * scale / 16
    off = n * (1 - scale) / 2
    w = stroke * unit
    p = lambda x, y: (off + x * unit, off + y * unit)

    def dot(x, y):
        cx, cy = p(x, y)
        d.ellipse((cx - w / 2, cy - w / 2, cx + w / 2, cy + w / 2), fill=color)

    def line(a, b):
        d.line((p(*a), p(*b)), fill=color, width=round(w))
        dot(*a)
        dot(*b)

    for arm in arms():
        d.line([p(*q) for q in arm], fill=color, width=round(w), joint="curve")
        dot(*arm[0])
        dot(*arm[-1])
    line(*YOKE)
    line(*BRIDGE)
    w *= 0.8  # cuerdas más finas que el marco
    for a, b in strings(size):
        line(a, b)
    return img.resize((size, size), Image.LANCZOS)


def app_icon(size):
    """Icono del ejecutable: lira blanca sobre una ficha azul redondeada."""
    n = size * SS
    top, bottom = (96, 205, 255), (0, 95, 184)
    grad = Image.new("RGBA", (1, n))
    for y in range(n):
        t = y / (n - 1)
        grad.putpixel((0, y), tuple(round(a + (b - a) * t) for a, b in zip(top, bottom)) + (255,))
    mask = Image.new("L", (n, n))
    ImageDraw.Draw(mask).rounded_rectangle((0, 0, n - 1, n - 1), radius=n * 0.22, fill=255)
    tile = Image.new("RGBA", (n, n))
    tile.paste(grad.resize((n, n)), mask=mask)
    tile = tile.resize((size, size), Image.LANCZOS)
    tile.alpha_composite(lyre(size, "white", 1.2 if size <= 24 else 1.0, 0.76))
    return tile


def save_ico(name, render):
    images = [render(s) for s in SIZES]
    images[-1].save(HERE / name, sizes=[(s, s) for s in SIZES], append_images=images[:-1])


def svg():
    def cubic(points):
        return "C" + " ".join(f"{x:g} {y:g}" for x, y in points)

    def segment(a, b):
        return f"M{a[0]:g} {a[1]:g}L{b[0]:g} {b[1]:g}"

    frame = ""
    for mirror in (False, True):
        arm = [[(16 - x if mirror else x, y) for x, y in seg] for seg in ARM]
        frame += "M{:g} {:g}".format(*arm[0][0]) + "".join(cubic(seg[1:]) for seg in arm)
    frame += segment(*YOKE) + segment(*BRIDGE)
    chords = "".join(segment(*s) for s in strings(128))
    # Glifo de bandeja para Linux: el panel suele ser oscuro y GNOME recolorea los "symbolic".
    (HERE / "apolo-symbolic.svg").write_text(
        '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" width="16" height="16" fill="none" '
        'stroke="#dedede" stroke-linecap="round">\n'
        f'  <path d="{frame}" stroke-width="1"/>\n'
        f'  <path d="{"".join(segment(*s) for s in strings(16))}" stroke-width=".8"/>\n'
        '</svg>\n', encoding="utf-8")
    (HERE / "logo.svg").write_text(
        '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" width="128" height="128">\n'
        '  <linearGradient id="g" x2="0" y2="1"><stop stop-color="#60cdff"/>'
        '<stop offset="1" stop-color="#005fb8"/></linearGradient>\n'
        '  <rect width="16" height="16" rx="3.5" fill="url(#g)"/>\n'
        '  <g transform="translate(1.92 1.92) scale(.76)" fill="none" stroke="#fff" stroke-linecap="round">\n'
        f'    <path d="{frame}" stroke-width="1"/>\n'
        f'    <path d="{chords}" stroke-width=".8"/>\n'
        '  </g>\n'
        '</svg>\n', encoding="utf-8")


if __name__ == "__main__":
    stroke = lambda s: 1.0  # 1 px a 16 px, como los iconos del sistema
    save_ico("apolo.ico", app_icon)
    save_ico("tray-dark.ico", lambda s: lyre(s, (255, 255, 255, 255), stroke(s)))  # barra oscura
    save_ico("tray-light.ico", lambda s: lyre(s, (26, 26, 26, 255), stroke(s)))    # barra clara
    svg()
