#!/usr/bin/env bash
# Prueba de extremo a extremo en una pantalla y un servidor de audio virtuales.
# Uso: dbus-run-session -- xvfb-run -a -s "-screen 0 1280x800x24" ./smoke.sh
set -euo pipefail
cd "$(dirname "$0")"
out=${OUT:-/tmp/apolo-smoke}
mkdir -p "$out"
export XDG_CONFIG_HOME="$out/config" XDG_RUNTIME_DIR="$out/run"
mkdir -p "$XDG_CONFIG_HOME" "$XDG_RUNTIME_DIR" && chmod 700 "$XDG_RUNTIME_DIR"
unset WAYLAND_DISPLAY
if [ -n "${BIN:-}" ]; then
  install -Dm755 "$BIN" "$HOME/.local/bin/apolo"  # binario ya compilado
else
  make -s clean
  make -s install PREFIX="$HOME/.local"
fi
export PATH="$HOME/.local/bin:$PATH"

if [ "${AUDIO:-pulseaudio}" = pipewire ]; then
  pipewire >"$out/pipewire.log" 2>&1 &
  sleep 1
  wireplumber >"$out/wireplumber.log" 2>&1 &
  pipewire-pulse >"$out/pipewire-pulse.log" 2>&1 &
  for _ in $(seq 50); do pactl info >/dev/null 2>&1 && break; sleep 0.2; done
  pactl load-module module-null-sink sink_name=virtual >/dev/null
else
  pulseaudio -n --daemonize=yes --exit-idle-time=-1 \
    --load="module-null-sink sink_name=virtual" --load=module-native-protocol-unix
fi
for _ in $(seq 50); do pactl list short sinks 2>/dev/null | grep -q virtual && break; sleep 0.2; done
# El gestor de sesión de PipeWire puede tardar en estar listo.
for _ in $(seq 50); do pactl set-default-sink virtual 2>/dev/null && break; sleep 0.2; done
pactl set-default-sink virtual || { tail -n 30 "$out"/*.log; exit 1; }
pactl info | grep -E '^(Server Name|Default Sink)' || true

openbox >/dev/null 2>&1 &
xsetroot -solid '#2a5db0'
command -v tint2 >/dev/null && tint2 >/dev/null 2>&1 &
sleep 1

python3 - "$out/tone.wav" <<'PY'
import math, struct, sys, wave
with wave.open(sys.argv[1], 'wb') as w:
    w.setnchannels(2); w.setsampwidth(2); w.setframerate(44100)
    frame = lambda i: struct.pack('<h', int(9000 * math.sin(i * 2 * math.pi * 440 / 44100))) * 2
    w.writeframes(b''.join(frame(i) for i in range(44100 * 120)))
PY
paplay --client-name="Google Chrome" --property=application.icon_name=web-browser "$out/tone.wav" &
paplay --client-name="Terraria" --property=application.icon_name=applications-games "$out/tone.wav" &
paplay --client-name="Avisos" --property=media.role=event "$out/tone.wav" &
sleep 1

# Volumen (en %) de la entrada de una aplicación.
volume() {
  pactl list sink-inputs | awk -v app="application.name = \"$1\"" '
    /^Sink Input/ { v = "" }
    /^[[:space:]]*Volume:/ && v == "" { match($0, /[0-9]+%/); v = substr($0, RSTART, RLENGTH - 1) }
    index($0, app) { print v }'
}
expect() { # descripción, valor, mínimo, máximo
  echo "$1: $2"
  [ "$2" -ge "$3" ] && [ "$2" -le "$4" ] || { echo "FALLO: $1 fuera de [$3, $4]"; exit 1; }
}
# El icono de bandeja también se llama "Apolo": el panel es la ventana de 400 px de ancho.
window() {
  local id
  for id in $(xdotool search --onlyvisible --name '^Apolo$' 2>/dev/null); do
    if xdotool getwindowgeometry "$id" 2>/dev/null | grep -q 'Geometry: 400x'; then echo "$id"; return; fi
  done
}
open_panel() {
  apolo
  for _ in $(seq 40); do [ -n "$(window)" ] && break; sleep 0.1; done
  [ -n "$(window)" ] || { echo "FALLO: el panel no se abre"; exit 1; }
  sleep 1.5  # termina la animación de entrada
  eval "$(xdotool getwindowgeometry --shell "$(window)")"
}
click() { xdotool mousemove $((X + $1)) $((Y + $2)) mousedown 1 sleep 0.15 mouseup 1; sleep 0.6; }

apolo --hidden &
pid=$!
sleep 3
private_kb() { awk '/^Private_(Clean|Dirty):/ { s += $2 } END { print s }' /proc/$pid/smaps_rollup; }
ticks() { awk '{ print $14 + $15 }' /proc/$pid/stat; }
t0=$(ticks); sleep 5
echo "reposo: privada $(private_kb) kB, CPU $(($(ticks) - t0)) ticks en 5 s"
import -window root "$out/tray.png"

open_panel
import -window root "$out/panel.png"
expect "alto compacto (dos apps)" "$HEIGHT" 226 226
# Filas: general en y=48; aplicaciones en orden alfabético a partir de y=104, barra a +38.
# La barra va de x=68 a x=344.
expect "Chrome antes" "$(volume 'Google Chrome')" 99 101
click 206 142
expect "Chrome al medio" "$(volume 'Google Chrome')" 47 53
expect "Terraria sin tocar" "$(volume Terraria)" 99 101
click 137 198
expect "Terraria a un cuarto" "$(volume Terraria)" 22 28
click 34 132
pactl list sink-inputs | grep -q 'Mute: yes' || { echo "FALLO: silenciar"; exit 1; }
echo "silenciar: bien"
import -window root "$out/mixed.png"
echo "abierto: privada $(private_kb) kB"

click 374 24
eval "$(xdotool getwindowgeometry --shell "$(window)")"  # el panel ha crecido hacia arriba
import -window root "$out/settings.png"
expect "alto de ajustes" "$HEIGHT" 292 292
click 200 262
expect "Sonidos del sistema al medio" "$(volume Avisos)" 47 53
click 340 178
grep -q '^tint=100' "$XDG_CONFIG_HOME/apolo.ini" || { echo "FALLO: ajustes"; cat "$XDG_CONFIG_HOME/apolo.ini"; exit 1; }
echo "ajustes: guardados"

xdotool key Escape; sleep 0.4; [ -n "$(window)" ] || { echo "FALLO: Esc en ajustes cierra"; exit 1; }
xdotool key Escape; sleep 0.6; [ -z "$(window)" ] || { echo "FALLO: Esc no cierra"; exit 1; }
xdotool key ctrl+alt+v; sleep 1; [ -n "$(window)" ] || { echo "FALLO: el atajo no abre"; exit 1; }
xdotool key ctrl+alt+v; sleep 1; [ -z "$(window)" ] || { echo "FALLO: el atajo no cierra"; exit 1; }
echo "teclado: bien"
for _ in $(seq 25); do xdotool key ctrl+alt+v; sleep 0.25; xdotool key ctrl+alt+v; sleep 0.45; done
kill -0 $pid || { echo "FALLO: el proceso murió"; exit 1; }
sleep 2
t0=$(ticks); sleep 5
echo "tras 25 ciclos: privada $(private_kb) kB, CPU $(($(ticks) - t0)) ticks en 5 s"
kill $pid
echo "TODO BIEN"
