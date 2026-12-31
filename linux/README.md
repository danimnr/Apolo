# Apolo para Linux (en desarrollo)

**No está publicado.** Port en C++ con GTK 3 y la API de PulseAudio (sirve también con PipeWire).

## Probarlo

```bash
git clone https://github.com/danimnr/Apolo.git
cd Apolo
git checkout linux
bash linux/install.sh      # instala dependencias, compila y copia a ~/.local
~/.local/bin/apolo
```

Volver a ejecutar `apolo` abre o cierra el panel. `apolo --hidden` arranca solo en la bandeja.

## Estado

Última prueba completa en GitHub Actions (commit `7d693d0`):

| Distro | Resultado |
|---|---|
| openSUSE Tumbleweed | pasa |
| Ubuntu 24.04, Debian 12, Arch | compila y arranca; falló la prueba, que medía el icono de bandeja en vez del panel |
| CachyOS | falló: la imagen de contenedor venía sin esquemas ni iconos de GTK |
| Fedora | falló al configurar el audio virtual de PipeWire |

El commit `f16fda5` intenta corregir los tres fallos y **está sin comprobar** (la ejecución se canceló).

## Pendiente

1. Relanzar el flujo `linux` (`gh workflow run linux.yml --ref linux` o con un push) y dejarlo en verde.
2. Probar en un escritorio real: bandeja, audio, Wayland y animaciones.
3. Reducir el consumo en reposo: unos 31–35 MB de memoria privada en las pruebas, frente a menos de 1 MB en Windows.
   Idea: separar un proceso de bandeja sin GTK de la ventana, que se lanzaría solo al abrir.
4. README principal, fusión en `main` y binario en la release.

## Limitaciones conocidas

- GNOME necesita la extensión AppIndicator para mostrar el icono.
- En Wayland no hay desenfoque del fondo ni atajo global: asigna `apolo` a un atajo en los ajustes del escritorio.
