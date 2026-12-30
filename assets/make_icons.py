"""Genera los iconos de Apolo (monograma A) en assets/. Requiere Pillow."""
import io
import math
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


def tile(size, top, bottom):
    """Ficha redondeada con degradado, al estilo de los iconos de macOS. Devuelve el lienzo ampliado."""
    n = size * SS
    grad = Image.new("RGBA", (1, n))
    for y in range(n):
        t = y / (n - 1)
        grad.putpixel((0, y), tuple(round(a + (b - a) * t) for a, b in zip(top, bottom)) + (255,))
    mask = Image.new("L", (n, n))
    ImageDraw.Draw(mask).rounded_rectangle((0, 0, n - 1, n - 1), radius=n * 0.23, fill=255)
    img = Image.new("RGBA", (n, n))
    img.paste(grad.resize((n, n)), mask=mask)
    d = ImageDraw.Draw(img)
    box = lambda x0, y0, x1, y1: (x0 * n / 100, y0 * n / 100, x1 * n / 100, y1 * n / 100)
    return img, d, box, n


def system_icon(size):
    """Sonidos del sistema: campana blanca sobre rosa."""
    img, d, box, n = tile(size, (255, 105, 130), (229, 35, 90))
    d.ellipse(box(45, 15, 55, 25), fill="white")                     # asa
    d.pieslice(box(29, 21, 71, 63), 180, 360, fill="white")          # cúpula
    d.rectangle(box(29, 42, 71, 62), fill="white")
    d.polygon([(x * n / 100, y * n / 100) for x, y in ((29, 58), (71, 58), (80, 70), (20, 70))], fill="white")
    d.rounded_rectangle(box(19, 67, 81, 73), radius=n * 0.03, fill="white")  # borde
    d.pieslice(box(41, 68, 59, 86), 0, 180, fill="white")            # badajo
    return img.resize((size, size), Image.LANCZOS)


def master_icon(size):
    """Volumen general: altavoz blanco con dos ondas sobre azul."""
    img, d, box, n = tile(size, (64, 169, 255), (0, 99, 224))
    d.polygon([(x * n / 100, y * n / 100) for x, y in
               ((17, 39), (30, 39), (48, 22), (48, 78), (30, 61), (17, 61))], fill="white")
    w = round(n * 0.065)
    for r in (15, 29):
        d.arc(box(49 - r, 50 - r, 49 + r, 50 + r), -48, 48, fill="white", width=w)
        for y in (-1, 1):  # extremos redondeados
            a = math.radians(48 * y)
            cx, cy = (49 + (r - 3.25) * math.cos(a)) * n / 100, (50 + (r - 3.25) * math.sin(a)) * n / 100
            d.ellipse((cx - w / 2, cy - w / 2, cx + w / 2, cy + w / 2), fill="white")
    return img.resize((size, size), Image.LANCZOS)


def png(image):
    out = io.BytesIO()
    image.save(out, "PNG")
    return out.getvalue()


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
    save_ico("system.ico", system_icon)
    save_ico("master.ico", master_icon)
    # Bandeja: monocromo como los iconos de sistema; la pata en sombra conserva el relieve.
    save_ico("tray-dark.ico", lambda s: mark(s, (255, 255, 255, 255), (255, 255, 255, 190), 1.0))
    save_ico("tray-light.ico", lambda s: mark(s, (26, 26, 26, 255), (26, 26, 26, 190), 1.0))
    svg("logo.svg", 0.8, PLATINUM, SHADE, '  <rect width="16" height="16" rx="3.5" fill="#1f1f24"/>\n')
    # Linux: glifo de bandeja (el panel suele ser oscuro y GNOME recolorea los "symbolic") e
    # iconos incrustados en el binario, para que funcione sin instalar nada más.
    svg("apolo-symbolic.svg", 1.0, "#dedede", "#b0b0b0")
    header = "// Generado por assets/make_icons.py. No editar.\n"
    for name, data in (("kTraySvg", (HERE / "apolo-symbolic.svg").read_bytes()),
                       ("kMasterPng", png(master_icon(64))), ("kSystemPng", png(system_icon(64)))):
        rows = (",".join(map(str, data[i:i + 24])) for i in range(0, len(data), 24))
        header += f"static const unsigned char {name}[] = {{\n" + ",\n".join(rows) + "};\n"
    (HERE.parent / "linux" / "icons.h").write_text(header, encoding="utf-8", newline="\n")
