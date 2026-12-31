<p align="center">
  <img src="musescorere-banner.png" alt="MuseScoreRE" width="100%">
</p>

<p align="center">
  <a href="https://www.gnu.org/licenses/gpl-3.0.en.html"><img src="https://img.shields.io/badge/License-GPL%20v3-blue.svg" alt="License: GPL v3"></a>
  <a href="https://github.com/AsierLegend/MuseScoreRE/releases"><img src="https://img.shields.io/badge/Platform-Windows%20x64-0078D4.svg" alt="Windows x64"></a>
  <a href="https://github.com/AsierLegend/MuseScoreRE/releases"><img src="https://img.shields.io/github/v/release/AsierLegend/MuseScoreRE?include_prereleases&label=Release" alt="Latest Release"></a>
</p>

<p align="center">
  Fork experimental de <strong>MuseScore Studio 4.7.2</strong> con etiquetas redondeadas (Solfeo e Inglés), análisis armónico automático con funciones tonales, iluminación sincronizada y Piano Roll en cascada nativo.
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
- Motor global **Viterbi** que detecta la tonalidad real, modulaciones confirmadas (píldoras en `c. 1` y `→`), dominantes secundarios (`V7/x`), sustitutos tritonales (`subV7/x`), sextas aumentadas (`It+6`/`Fr+6`/`Ger+6`), `dim7`/`aug` y extensiones (`9ª/11ª/13ª/♭9`).
- Espaciado mejorado en vista continua y sin duplicados de tonalidad al volver a predecir.
- Ignora introducciones sin acompañamiento, escalas al unísono y caminatas de octavas.
- Silencioso en reproducción (`Undo/Redo` en un solo paso).

### ✨ Iluminación sincronizada en partitura

![Demo Iluminación de notas](iluminacion-notas-demo.gif)

- Overlay GPU independiente sincronizado con la reproducción y el Piano Roll, adaptado a **cualquier frecuencia de refresco** de tu monitor.
- Pulso suave en **notas y notas de adorno** (coral mano derecha / turquesa mano izquierda) y **transición progresiva en ligaduras** (`tie`/`slur`).
- Barra de barrido azul acotada al doble pentagrama y pausa automática del renderizado en segundo plano cuando hay otra ventana maximizada delante.

### 🎶 Piano Roll en cascada

![Demo Piano Roll](piano-roll-demo.gif)

- Panel nativo acoplable adaptado al tema **claro y oscuro**, con fluidez adaptada a la **frecuencia de refresco** de tu monitor.
- Controles compactos: **`Izq.` | `Der.`**, etiquetas (**`Ocultar`** / `Auto` / `Solfeo` / `Inglés`), rango **`Auto` / `88 teclas`**, **`Teclas`** (enarmónicos apilados en teclas negras respetando la tonalidad), **`Iluminar`**, **6 efectos de partículas** (`Sin efectos`, `Chispas`, `Brillo`, `Humo`, `Ondas`, `Brasas`), **`Anticipación`** y **zoom/scroll horizontal** (sin interferir con la partitura).
- Desvanecimiento suave de partículas al pausar; sincronizado con repeticiones, ligaduras y cambios de tempo; guarda las preferencias **por proyecto (`.mscz`)**.

### 🚀 Descarga y uso rápido

1. Descarga el `.zip` de Windows x64 desde **[Releases](https://github.com/AsierLegend/MuseScoreRE/releases)**.
2. Extrae la carpeta y ejecuta **`Abrir_MuseScore.bat`**.

| Función | Dónde está en el menú |
|---|---|
| Etiquetas redondeadas | **Herramientas → Etiquetas redondeadas** *(Solfeo / Inglés / Normales)* |
| Acordes y funciones | **Herramientas → Acordes automáticos** *(Ambos / Solo acordes / Solo funciones / Incluir inversiones / Borrar)* |
| Piano Roll e iluminación | **Ver → Piano Roll (cascada)** *(`F9`/`F7`/`F8` ocultan las barras laterales)* |
| Disposiciones de pantalla | Desplegable bajo el tempo (**`♩ = 200`**) *(5 distribuciones preconfiguradas)* |
| Exportar para móvil | **Herramientas → Exportar paquete móvil (.msre)...** |

> **Aviso:** Compilación experimental no oficial (sin firma digital). Windows SmartScreen puede mostrar una advertencia. Haz copia de seguridad de tus partituras.

---

## English

Experimental fork of **MuseScore Studio 4.7.2** featuring:

- **Rounded notehead labels** — Fixed-do Solfège and English (`A–G`) in **Poppins Bold**, with uniform sizing, adaptive width, and clean accidental/ledger-line alignment.
- **Automatic chord predictor & tonal functions** — Global **Viterbi** harmonic analysis with **Poppins Bold** chords, pixel-centered color-coded **Edwin** Roman numerals (15-color palette), key/modulation pills, secondary dominants, tritone subs, augmented sixths, `dim7`/`aug` disambiguation, improved continuous-view spacing, and silent playback.
- **Synchronized score highlighting** — GPU overlay adapted to **any display refresh rate**, pulse glow on notes/grace notes, progressive tie/slur sweeps, and automatic pause when occluded by a maximized window.
- **Native Falling-Notes Piano Roll** — Theme-aware dock panel adapted to your display's refresh rate, with `Izq.`/`Der.` toggles, optional `♯`/`♭` note labels, `Auto`/`88 keys` range, stacked enharmonic black-key labels (`Teclas`), `Iluminar`, 6 particle effects with smooth pause fade-out, horizontal zoom/scroll isolated from the score, and per-project `.mscz` preference persistence.
- **Screen layout presets & mobile export** — 5 quick layout presets below `♩ = 200` and **Tools → Exportar paquete móvil (.msre)...**.

### Quick Start

1. Download the Windows x64 `.zip` from **[Releases](https://github.com/AsierLegend/MuseScoreRE/releases)**, extract it, and run **`Abrir_MuseScore.bat`**.
2. Use **Tools → Etiquetas redondeadas**, **Tools → Acordes automáticos**, **Tools → Exportar paquete móvil (.msre)...**, and **View → Piano Roll (cascada)**.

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
