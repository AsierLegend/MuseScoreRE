# Contribuir a MuseScoreRE / Contributing to MuseScoreRE

## Español

No es necesario compartir datos personales para colaborar: toda la comunicación se gestiona directamente en GitHub.

- **Reportar errores o sugerir ideas:** abre un [Issue](https://github.com/AsierLegend/MuseScoreRE/issues) indicando el caso musical, la versión (`beta.x`) y, si ayuda, una captura.
- **Enviar cambios:** haz un fork, trabaja en una rama nueva y abre un *Pull Request* contra `main`.
- **Compilación y pruebas rápidas:**
  - Sigue la [wiki oficial de MuseScore](https://github.com/musescore/MuseScore/wiki/Set-up-developer-environment) (Qt 6.10.2, CMake, Ninja, MSVC).
  - Para ajustar el motor armónico sin recompilar, edita `chord_params.json` junto a `MuseScore4.exe`.
  - Para validar resultados rápidamente por consola: `MuseScore4.exe --dump-chords "partitura.mscz" -o salida.txt`.

## English

All collaboration happens directly on GitHub—no personal contact info needed.

- **Bugs & feature ideas:** open an [Issue](https://github.com/AsierLegend/MuseScoreRE/issues) with the musical example, release version, and a screenshot if helpful.
- **Pull requests:** fork the repo, branch off `main`, and open a PR against `main`.
- **Building & testing:** follow the [MuseScore Developer Environment Wiki](https://github.com/musescore/MuseScore/wiki/Set-up-developer-environment). You can hot-reload harmonic weights via `chord_params.json` next to `MuseScore4.exe` and dump predictions with `MuseScore4.exe --dump-chords "score.mscz" -o output.txt`.
