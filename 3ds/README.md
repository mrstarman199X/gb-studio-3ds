# GB Studio on Nintendo 3DS

This directory contains the first native Nintendo 3DS application target for the Old/Original 3DS family. It is a separate platform layer; it does not replace the GB Studio project format, editor logic, compiler, or GBVM.

## Build

Install devkitPro with the `3ds-dev` package, then run:

```sh
cd 3ds
make
```

The output is `gb-studio-3ds.3dsx`. The GitHub Actions workflow at `.github/workflows/3ds.yml` builds this target on pushes to `3ds-port`.

## Working now

- Native application startup and separate top/bottom screen UI, using the original GB Studio 48×48 icon.
- D-pad, buttons, and touchscreen menu navigation.
- SD-card project browser that finds standard GB Studio project folders, reads their `.gbsproj` metadata, and counts common resource/asset files.
- Blank-project creation from the original GB Studio blank template embedded in the homebrew RomFS; it writes a normal named `.gbsproj` project folder to the SD card.
- A native 16×16, four-color sprite pixel editor with D-pad/touch input and PNG and matching `.gbsres` metadata export directly into a selected project's `assets/sprites` folder, so the new sprite is recognized by GB Studio.
- A 3DS microphone recorder using libctru's MIC service, with adjustable start/end trimming and preview.
- Captured audio preview through CSND.
- WAV export directly into a selected project's `assets/sounds/` folder as sequentially named 8-bit mono PCM at 8,000 Hz. The recorder resamples and quantizes captured 16-bit microphone audio into the format accepted by GB Studio's WAV sound compiler. A standalone recordings folder is used only when no project is supplied.

## Not connected yet

Animation/frame management, the complete GB Studio renderer/editor, the original ROM build pipeline, and the on-device build workflow still need to be ported. The project browser currently inspects metadata and resource counts and can create a blank project; it does not yet load a project into an editor.

## Porting rules

- Preserve and adapt original GB Studio code and data formats wherever technically practical.
- Target the original/Old 3DS, not only New 3DS.
- Export standard Game Boy ROMs for supported project features.
- Game art and music must be human-created or manually imported; do not use AI-generated content.
- Exported ROMs must contain no AI models, inference, or AI-generated code. Deterministic conversion, palette reduction, and compression are permitted.
