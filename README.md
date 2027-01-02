<p align="center">
  <img src="musescorere-banner.png" alt="MuseScoreRE" width="100%">
</p>

<p align="center">
  <a href="https://www.gnu.org/licenses/gpl-3.0.en.html"><img src="https://img.shields.io/badge/License-GPL%20v3-blue.svg" alt="License: GPL v3"></a>
  <a href="https://github.com/AsierLegend/MuseScoreRE/releases"><img src="https://img.shields.io/badge/Platform-Windows%20x64-0078D4.svg" alt="Windows x64"></a>
  <a href="https://github.com/AsierLegend/MuseScoreRE/releases"><img src="https://img.shields.io/github/v/release/AsierLegend/MuseScoreRE?include_prereleases&label=Release" alt="Latest Release"></a>
</p>

<p align="center">
  Fork experimental de <strong>MuseScore Studio 4.7.2</strong> con etiquetas redondeadas (Solfeo e Inglés), análisis armónico automático con funciones tonales, iluminación sincronizada, Piano Roll en cascada nativo y exportador de vídeo.
</p>

<p align="center">
  <a href="#español">Español</a> ·
  <a href="#english">English</a> ·
  <a href="https://github.com/AsierLegend/MuseScoreRE/releases">Descargas / Releases</a>
</p>

---

## Español

### 🎵 Etiquetas redondeadas

![Demo Etiquetas redondeadas](etiquetas-redondeadas-demo.gif)

- **Solfeo fijo** (`do, re, mi, fa, sol, la, si`) y **Notación inglesa** (`A–G`) con tipografía **Poppins Bold**.
- Tamaño uniforme, anchura adaptativa y alineación corregida de alteraciones, plicas y líneas adicionales.
- Mantiene compatibilidad total con el esquema `solfege-fixed-full-rounded-square`.

### 🎹 Acordes automáticos y funciones tonales

![Demo Funciones tonales](funciones-tonales-demo.gif)

- **Acordes (`Poppins Bold`)** y **funciones tonales coloreadas (`Edwin`)** centradas encima de cada acorde.
- Motor global **Viterbi** (17 plantillas armónicas) que detecta la tonalidad real, modulaciones confirmadas (píldoras en `c. 1` y `→`), dominantes secundarios (`V7/x`), sustitutos tritonales (`subV7/x`), sextas aumentadas (`It+6`/`Fr+6`/`Ger+6`), notación `(6)` sin colisiones, `dim7`/`aug` y extensiones de registro superior (`9ª/11ª/13ª/♭9/♯11/♯9/♭13`).
- Absorción de arpegios/díadas, persistencia de séptima con la misma fundamental (`Fa`/`Fa7`, `Do`/`Do7`) y sin repeticiones redundantes cuando no cambia el acorde.
- Espaciado mejorado en vista continua y sin duplicados de tonalidad al volver a predecir.
- Ignora introducciones sin acompañamiento, escalas al unísono y caminatas de octavas.
- Silencioso en reproducción (`Undo/Redo` en un solo paso).

### ✨ Iluminación sincronizada en partitura

![Demo Iluminación de notas](iluminacion-notas-demo.gif)

- Overlay GPU independiente sincronizado con la reproducción y el Piano Roll, adaptado a **cualquier frecuencia de refresco** de tu monitor.
- Activación desde **Herramientas → Iluminar notas activas** (con persistencia global y por partitura) y **colores sincronizados** con los elegidos para cada mano en el Piano Roll.
- Pulso suave en **notas y notas de adorno** y **transición progresiva en ligaduras** (`tie`/`slur`).
- Barra de barrido azul acotada al doble pentagrama y pausa automática del renderizado en segundo plano cuando hay otra ventana maximizada delante.

### 🎶 Piano Roll en cascada

![Demo Piano Roll](piano-roll-v2-demo.gif)

- Panel nativo acoplable adaptado al tema **claro y oscuro**, con fluidez adaptada a la **frecuencia de refresco** de tu monitor.
- Controles compactos: **`Izq.` | `Der.`** con **selector de color personalizable por mano** (sincronizado con la partitura y el exportador de vídeo), etiquetas (**`Ocultar`** / `Auto` / `Solfeo` / `Inglés`), rango **`Auto` / `88 teclas`** (sin cortar teclas negras en los bordes), **`Teclas`** (enarmónicos apilados respetando la tonalidad), **7 efectos de partículas** (incluido **`Estallido`**), **selector de instrumento** en partituras con varios sistemas (por defecto el primero, sin solapes), **`Anticipación`** y **zoom/scroll horizontal** (sin interferir con la partitura).
- Alineación cuidada de `♭`/`♯` en notas cortas, desvanecimiento suave de partículas al pausar y sincronización con repeticiones, ligaduras y cambios de tempo; guarda las preferencias **por proyecto (`.mscz`)**.

### 🎬 Exportador de vídeo (Partitura + Piano Roll)

![Demo Exportador de vídeo](exportar-video-demo.gif)

![Ventana de exportación de vídeo](exportar-video-dialog.jpg)

- Ventana nativa y redimensionable para exportar la partitura sincronizada con el Piano Roll y audio en **MP4** o **MKV** (`H.264`, `H.265/HEVC` y `AV1` con aceleración **GPU / CPU**).
- **6 relaciones de aspecto** (`16:9`, `9:16`, `4:5`, `1:1`, `4:3`, `21:9`) en **720p, 1080p, 1440p y 4K** (`30`, `60` o `120 fps`), con escalado por lado corto y etiquetas adaptativas que no desaparecen en formatos estrechos.
- **Salto limpio por bloques** alineado por compás con auto-zoom vertical por sistema, márgenes consistentes y **selector de instrumento** (con opción **Solo audio del instrumento**).
- Efectos de partículas (incluido **`Estallido`**), **colores de mano sincronizados** con el Piano Roll y la iluminación de la partitura, desactivación temporal automática del metrónomo y persistencia de todas las preferencias.
- Renderizado multihilo optimizado con caché de bloque y conversión paralela `rgb24→nv12` en GPU (**>2× más rápido** en 1440p QHD).

### 🚀 Descarga y uso rápido

1. Descarga el `.zip` de Windows x64 desde **[Releases](https://github.com/AsierLegend/MuseScoreRE/releases)**.
2. Extrae la carpeta y ejecuta **`Abrir_MuseScore.bat`**.

| Función | Dónde está en el menú |
|---|---|
| Etiquetas redondeadas | **Herramientas → Etiquetas redondeadas** *(Solfeo / Inglés / Normales)* |
| Acordes y funciones | **Herramientas → Acordes automáticos** *(Ambos / Solo acordes / Solo funciones / Incluir inversiones / Borrar)* |
| Iluminación de notas | **Herramientas → Iluminar notas activas** *(sincronizada con los colores del Piano Roll)* |
| Piano Roll en cascada | **Ver → Piano Roll (cascada)** *(`F9`/`F7`/`F8` ocultan las barras laterales)* |
| Disposiciones de pantalla | Desplegable bajo el tempo (**`♩ = 200`**) *(5 distribuciones preconfiguradas)* |
| Exportar vídeo | **Herramientas → Exportar vídeo (Partitura + Piano Roll)...** |
| Exportar para móvil | **Herramientas → Exportar paquete móvil (.msre)...** |

> **Aviso:** Compilación experimental no oficial (sin firma digital). Windows SmartScreen puede mostrar una advertencia. Haz copia de seguridad de tus partituras.

---

## English

Experimental fork of **MuseScore Studio 4.7.2** featuring:

- **Rounded notehead labels** — Fixed-do Solfège and English (`A–G`) in **Poppins Bold**, with uniform sizing, adaptive width, and clean accidental/ledger-line alignment.
- **Automatic chord predictor & tonal functions** — Global **Viterbi** harmonic analysis (17 templates) with **Poppins Bold** chords, pixel-centered color-coded **Edwin** Roman numerals (15-color palette), key/modulation pills, secondary dominants, tritone subs, augmented sixths, `(6)` notation without collisions, `dim7`/`aug` disambiguation, upper-register extensions, arpeggio/dyad absorption, 7th persistence, redundant-repeat suppression, and silent playback.
- **Synchronized score highlighting** — GPU overlay adapted to **any display refresh rate**, toggled from **Tools → Iluminar notas activas**, pulse glow synced with your custom Piano Roll hand colors, progressive tie/slur sweeps, and automatic pause when occluded by a maximized window.
- **Native Falling-Notes Piano Roll** — Theme-aware dock panel adapted to your display's refresh rate, with `Izq.`/`Der.` toggles and **per-hand color pickers**, **instrument selector** on multi-part scores (defaulting to the first part), optional `♯`/`♭` note labels, edge-safe `Auto`/`88 keys` range, stacked enharmonic black-key labels (`Teclas`), 7 particle effects including **`Estallido`** with smooth pause fade-out, horizontal zoom/scroll isolated from the score, and per-project `.mscz` preference persistence.
- **Native Video Exporter (Score + Piano Roll)** — Resizable dialog exporting **MP4** or **MKV** (`H.264`, `H.265/HEVC`, `AV1`, GPU/CPU) across 6 aspect ratios (`16:9`, `9:16`, `4:5`, `1:1`, `4:3`, `21:9`) in `720p`/`1080p`/`1440p`/`4K` (`30`/`60`/`120 fps`), clean measure-aligned block paging with per-block auto-zoom, instrument selector (with optional solo audio), automatic metronome muting, synced hand colors & `Estallido` bursts, adaptive narrow-aspect labels, and multithreaded NV12 rendering (**>2× faster** at 1440p QHD).
- **Screen layout presets & mobile export** — 5 quick layout presets below `♩ = 200` and **Tools → Exportar paquete móvil (.msre)...**.

### Quick Start

1. Download the Windows x64 `.zip` from **[Releases](https://github.com/AsierLegend/MuseScoreRE/releases)**, extract it, and run **`Abrir_MuseScore.bat`**.
2. Use **Tools → Etiquetas redondeadas**, **Tools → Acordes automáticos**, **Tools → Iluminar notas activas**, **Tools → Exportar vídeo (Partitura + Piano Roll)...**, **Tools → Exportar paquete móvil (.msre)...**, and **View → Piano Roll (cascada)**.

---

<details>
<summary><strong>🛠️ Detalles técnicos, compilación y herramientas de desarrollo</strong></summary>

- **Repositorio:** `git clone https://github.com/AsierLegend/MuseScoreRE.git`
- **Compilación:** sigue la [wiki oficial de MuseScore](https://github.com/musescore/MuseScore/wiki/Set-up-developer-environment) (Qt 6.10.2, CMake, Ninja, MSVC en Windows).
- **Hot-reload de parámetros armónicos:** edita `chord_params.json` junto a `MuseScore4.exe` (se genera automáticamente si no existe) para ajustar `HarmonicModelParams` sin recompilar.
- **Diagnóstico CLI:**
  ```powershell
  MuseScore4.exe --dump-chords "partitura.mscz" -o salida.txt
  ```

</details>

### Créditos y licencia

Basado en **MuseScore Studio 4.7.2** y en el fork de **[JohannJEG/MuseScore](https://github.com/JohannJEG/MuseScore)** (`9a216d41`), con estética visual inspirada en los cursos de **[Musihacks](https://www.musihacks.com/aprende-a-tocar-el-piano)** de **Jaime Altozano**.  
Proyecto independiente sin afiliación oficial con Musihacks ni con MuseScore. Licencia **GNU GPL v3.0** ([LICENSE.txt](LICENSE.txt)).
