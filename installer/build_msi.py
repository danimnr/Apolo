"""Genera Apolo-<versión>.msi en la raíz del repositorio. Antes hay que compilar con build.bat.

Usa WiX 3 (binarios portátiles del repositorio oficial), que se descarga en installer/.wix la primera vez.
"""
import hashlib
import io
import re
import subprocess
import urllib.request
import zipfile
from pathlib import Path

HERE = Path(__file__).parent
ROOT = HERE.parent
WIX = HERE / ".wix"
WIX_URL = "https://github.com/wixtoolset/wix3/releases/download/wix3141rtm/wix314-binaries.zip"
WIX_SHA256 = "6ac824e1642d6f7277d0ed7ea09411a508f6116ba6fae0aa5f2c7daa2ff43d31"


def wix():
    if (WIX / "candle.exe").exists():
        return
    data = urllib.request.urlopen(WIX_URL).read()
    digest = hashlib.sha256(data).hexdigest()
    if digest != WIX_SHA256:
        raise SystemExit(f"La descarga de WiX no coincide: {digest}")
    zipfile.ZipFile(io.BytesIO(data)).extractall(WIX)


def license_rtf():
    text = (ROOT / "LICENSE").read_text(encoding="utf-8")
    paragraphs = (" ".join(p.split()) for p in text.split("\n\n"))
    body = "\\par\\par\n".join(p for p in paragraphs if p)
    (HERE / "license.rtf").write_text("{\\rtf1\\ansi{\\fonttbl{\\f0 Segoe UI;}}\\f0\\fs18\n" + body + "}", "ascii")


def main():
    wix()
    license_rtf()
    version = re.search(r'"ProductVersion", "([\d.]+)"', (ROOT / "apolo.rc").read_text(encoding="utf-8"))[1]
    msi = ROOT / f"Apolo-{version}.msi"
    ext = ["-ext", "WixUtilExtension", "-ext", "WixUIExtension"]
    run = lambda *args: subprocess.run(args, cwd=HERE, check=True)
    run(str(WIX / "candle.exe"), "-nologo", "-arch", "x64", f"-dVersion={version}", *ext, "apolo.wxs")
    # ICE91: aviso de archivos en el perfil del usuario, que es justo lo que se busca.
    run(str(WIX / "light.exe"), "-nologo", "-spdb", "-sice:ICE91", "-cultures:es-es", *ext, "-o", str(msi), "apolo.wixobj")
    (HERE / "apolo.wixobj").unlink()
    (HERE / "license.rtf").unlink()
    print(msi)


if __name__ == "__main__":
    main()
