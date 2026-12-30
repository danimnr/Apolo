#!/usr/bin/env bash
# Instala las dependencias de tu distribución, compila Apolo y lo instala en ~/.local.
# Con --deps solo instala las dependencias.
set -euo pipefail
cd "$(dirname "$0")"
SUDO=""
[ "$(id -u)" -eq 0 ] || SUDO=sudo

if command -v pacman >/dev/null; then      # Arch, CachyOS, EndeavourOS, Manjaro
  $SUDO pacman -S --needed --noconfirm gcc make pkgconf gtk3 libayatana-appindicator libpulse libx11 librsvg gsettings-desktop-schemas
elif command -v apt-get >/dev/null; then   # Debian, Ubuntu, Mint, Pop!_OS
  $SUDO apt-get update
  $SUDO apt-get install -y g++ make pkg-config libgtk-3-dev libayatana-appindicator3-dev libpulse-dev libx11-dev librsvg2-common gsettings-desktop-schemas
elif command -v dnf >/dev/null; then       # Fedora, Nobara
  $SUDO dnf install -y gcc-c++ make pkgconf-pkg-config gtk3-devel libayatana-appindicator-gtk3-devel \
    pulseaudio-libs-devel libX11-devel librsvg2 gsettings-desktop-schemas
elif command -v zypper >/dev/null; then    # openSUSE
  $SUDO zypper --non-interactive install gcc-c++ make pkg-config gtk3-devel libayatana-appindicator3-devel \
    libpulse-devel libX11-devel gdk-pixbuf-loader-rsvg gsettings-desktop-schemas
else
  echo "Distribución no reconocida: instala GTK 3, libayatana-appindicator, libpulse y libX11 (con cabeceras)." >&2
fi

[ "${1:-}" = "--deps" ] && exit 0
make
make install
echo "Instalado. Ejecuta: ~/.local/bin/apolo"
