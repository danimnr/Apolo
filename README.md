<p align="center">
  <img src="assets/logo.svg" width="112" alt="Logo de Apolo">
</p>

<h1 align="center">Apolo</h1>

<p align="center">
  <b>El mezclador de volumen que le falta a la bandeja de Windows 11.</b><br>
  Una barra por programa, a un clic. Nativo, diminuto y sin dependencias.
</p>

<p align="center">
  <img alt="Windows 11" src="https://img.shields.io/badge/Windows-11-0078D4">
  <img alt="C++17" src="https://img.shields.io/badge/C%2B%2B-17-00599C">
  <a href="https://github.com/danimnr/Apolo/releases/latest"><img alt="Descargar" src="https://img.shields.io/github/v/release/danimnr/Apolo?label=descargar"></a>
</p>

<p align="center">
  <img src="docs/panel.png" width="400" alt="Panel con el volumen de cada programa">
  &nbsp;
  <img src="docs/ajustes.png" width="400" alt="Panel de ajustes del fondo">
</p>

## Para qué sirve

Estás con un vídeo en el navegador y un juego a la vez, y uno tapa al otro. Abres Apolo, bajas el que sobra
y sigues a lo tuyo.

## Instalar

**[Descargar el instalador (.msi)](https://github.com/danimnr/Apolo/releases/latest)** y abrirlo. Se instala solo para
tu usuario, sin pedir permisos de administrador, y deja Apolo en el menú Inicio: pulsa `Win` y escribe «Apolo».
Para quitarlo: Configuración → Aplicaciones → Apolo → Desinstalar.

¿Prefieres no instalar nada? En la misma página está `Apolo.exe`, que funciona tal cual.

Apolo no arranca con Windows salvo que lo actives: clic derecho en su icono → **Iniciar con Windows**.

Los archivos no están firmados, así que SmartScreen puede avisar de «editor desconocido» la primera vez.
Si prefieres, compílalo tú.

## Uso

| Acción | Cómo |
|---|---|
| Abrir o cerrar | Clic en el icono o `Ctrl+Alt+V` |
| Cambiar un volumen | Arrastra su barra o usa la rueda encima |
| Silenciar | Clic en su icono |
| Sonidos del sistema y ajustes del fondo | Engranaje |
| Salir | Clic derecho en el icono |

## Ligero de verdad

| Estado | Memoria privada en RAM | CPU |
|---|---|---|
| En reposo | ~0,2 MB | 0 |
| Panel abierto | ~10–12 MB | casi 0 |

Medidas aproximadas en el equipo de desarrollo. Al cerrar el panel se destruyen la interfaz y los objetos de
audio; solo queda el icono. El dibujo es por software, sin cargar el controlador de la GPU.

## Diseño

- Cristal esmerilado: desenfoque ajustable de lo que había detrás al abrir, con grano fino y halos de color.
- Iconos al estilo macOS para el volumen general y los sonidos del sistema.
- Sin nada sonando, el panel se queda en una franja con el volumen general.
- El panel entra con una subida corta; los iconos crecen al pasar el ratón y el engranaje viaja hasta el título.
- El icono de bandeja es monocromo y cambia con el tema claro u oscuro.

## Privacidad y seguridad

Sin permisos de administrador, sin red, sin telemetría, sin controladores y sin inyección en otros procesos.
La foto del fondo solo existe en memoria mientras el panel está abierto.

Solo escribe en `HKCU`: `Software\Apolo` (ajustes), la clave `Run` (si activas el inicio con Windows) y, una vez,
`Control Panel\NotifyIconSettings` para mostrar su icono junto al reloj.

## Compilar

Con Visual Studio y las herramientas de C++:

```bat
build.bat
```

| Archivo | Contenido |
|---|---|
| `apolo.cpp` | Todo el programa: audio (WASAPI), dibujo (Direct2D) y bandeja |
| `apolo.rc` | Iconos e información de versión |
| `assets/make_icons.py` | Genera el logo y los iconos (requiere Pillow) |
| `installer/` | El `.msi`: tras `build.bat`, ejecutar `python installer/build_msi.py` |

## Linux

Hay un port en desarrollo, todavía sin publicar, en la rama
[`linux`](https://github.com/danimnr/Apolo/tree/linux/linux).

## Licencia

[MIT](LICENSE).
