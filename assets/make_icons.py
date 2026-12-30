"""Genera los iconos de Apolo (monograma A) en assets/. Requiere Pillow."""
from pathlib import Path

from PIL import Image, ImageDraw

HERE = Path(__file__).parent
SIZES = (16, 20, 24, 32, 40, 48, 64, 256)
SS = 8  # supermuestreo para suavizar bordes

# El monograma, calcado sobre el original (lienzo de 1536x1024).
BODY = [(800, 103), (1038, 555), (920, 556), (876, 607), (806, 380), (632, 759),
        (722, 719), (800, 503), (861, 676), (923, 605), (1268, 521), (308, 956)]
LEG = [(898, 693), (1069, 613), (1223, 905), (1012, 905)]
LEFT, TOP, RIGHT, BOTTOM = 308, 103, 1268, 956
PLATINUM, SHADE = "#d8d8da", "#b7b6bb"


def place(points, side, fill):
    """Centra el monograma en un cuadrado de lado `side`, ocupando la fracción `fill`."""
    k = side * fill / (RIGHT - LEFT)
    dx = (side - (RIGHT - LEFT) * k) / 2 - LEFT * k
    dy = (side - (BOTTOM - TOP) * k) / 2 - TOP * k
    return [(x * k + dx, y * k + dy) for x, y in points]


def mark(size, body, leg, fill):
    n = size * SS
    img = Image.new("RGBA", (n, n))
    d = ImageDraw.Draw(img)
    d.polygon(place(BODY, n, fill), fill=body)
    d.polygon(place(LEG, n, fill), fill=leg)
    return img.resize((size, size), Image.LANCZOS)


def app_icon(size):
    """Icono del programa: el monograma en platino sobre una ficha grafito."""
    n = size * SS
    tile = Image.new("RGBA", (n, n))
    ImageDraw.Draw(tile).rounded_rectangle((0, 0, n - 1, n - 1), radius=n * 0.22, fill="#1f1f24")
    tile = tile.resize((size, size), Image.LANCZOS)
    tile.alpha_composite(mark(size, PLATINUM, SHADE, 0.8))
    return tile


def save_ico(name, render):
    images = [render(s) for s in SIZES]
    images[-1].save(HERE / name, sizes=[(s, s) for s in SIZES], append_images=images[:-1])


def svg(name, fill, body, leg, tile=""):
    def polygon(points, color):
        coords = " ".join(f"{x:.2f},{y:.2f}" for x, y in place(points, 16, fill))
        return f'  <polygon points="{coords}" fill="{color}"/>\n'

    (HERE / name).write_text(
        '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 16 16" width="128" height="128">\n'
        + tile + polygon(BODY, body) + polygon(LEG, leg) + "</svg>\n", encoding="utf-8")


if __name__ == "__main__":
    save_ico("apolo.ico", app_icon)
    # Bandeja: monocromo como los iconos de sistema; la pata en sombra conserva el relieve.
    save_ico("tray-dark.ico", lambda s: mark(s, (255, 255, 255, 255), (255, 255, 255, 190), 1.0))
    save_ico("tray-light.ico", lambda s: mark(s, (26, 26, 26, 255), (26, 26, 26, 190), 1.0))
    svg("logo.svg", 0.8, PLATINUM, SHADE, '  <rect width="16" height="16" rx="3.5" fill="#1f1f24"/>\n')
    # Linux: el panel suele ser oscuro y GNOME recolorea los "symbolic".
    svg("apolo-symbolic.svg", 1.0, "#dedede", "#b0b0b0")
