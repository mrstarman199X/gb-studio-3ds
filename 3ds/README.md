# GB Studio on Nintendo 3DS

This directory contains the first native Nintendo 3DS application target for the Old/Original 3DS family. It is a separate platform layer; it does not replace the GB Studio project format, editor logic, compiler, or GBVM.

## Build

Install devkitPro with the `3ds-dev` package, then run:

```sh
cd 3ds
make
```

The output is `gb-studio-3ds.3dsx`. The GitHub Actions workflow at `.github/workflows/3ds.yml` builds this target on pushes to `3ds-port`.


## Device workflow

Copy `gb-studio-3ds.3dsx` to the SD card's `3ds` homebrew directory and launch it with the Homebrew Launcher. The app stores projects at:

`sdmc:/3ds/gb-studio/projects/`

An existing project is recognized when it is in its own folder and contains a matching `<folder-name>.gbsproj` file.

### Controls

- Projects: D-pad to select, **A** to inspect, **X** to create a blank project, **Y** to refresh.
- Sprite editor and sound recorder menu entries: choose a project with **A** or touch; the selected tool opens directly.
- Project details: **X** opens the sprite editor; **Y** opens the microphone recorder.
- Sprite editor: D-pad or touch to draw, **A** to place a pixel, **L/R** to change shade, **SELECT** to add/select frames, **START** to preview the loop, **X** to clear the current frame, **Y** to save PNG plus `.gbsres`.
- Sound recorder: hold **A** to record and release to stop; **L/R** adjust trim start, **Up/Down** adjust trim end, **SELECT** resets the trim, **X** previews, **Y** exports the WAV.

## Working now

- Native application startup and separate top/bottom screen UI, using the original GB Studio 48×48 icon.
- D-pad, buttons, and touchscreen menu navigation.
- SD-card project browser that finds standard GB Studio project folders and loads a bounded native JSON index of `.gbsres` resources, including scene, actor, trigger, script, sprite, background, palette, music, font, and tileset resources.
- Blank-project creation from the original GB Studio blank template embedded in the homebrew RomFS; it writes a normal named `.gbsproj` project folder to the SD card.
- A native 16×16, four-color sprite authoring tool with D-pad/touch input, up to four animation frames, loop preview, and PNG plus matching `.gbsres` metadata export directly into a selected project's `assets/sprites` folder.
- Native scene, actor, and trigger resource editors, plus a project settings editor. They update the original GB Studio JSON resources and preserve unmodified fields.
- A built-in Game Boy/Game Boy Color ROM tester using the vendored Walnut-CGB emulation core; it accepts a ROM path, renders the emulated display on the top screen, maps 3DS controls, and preserves cartridge RAM in a sibling `.sav` file. This first integration is still awaiting CI compilation and accuracy testing.
- A 3DS microphone recorder using libctru's MIC service, with adjustable start/end trimming and preview.
- Captured audio preview through CSND.
- WAV export directly into a selected project's `assets/sounds/` folder as sequentially named 8-bit mono PCM at 8,000 Hz. The recorder resamples and quantizes captured 16-bit microphone audio into the format accepted by GB Studio's WAV sound compiler. A standalone recordings folder is used only when no project is supplied.

See [ROM_COMPILER_PORT.md](ROM_COMPILER_PORT.md) for the original build pipeline, [ENGINE_PORT_REQUIREMENTS.md](ENGINE_PORT_REQUIREMENTS.md) for the complete editor, engine, runtime, asset, build-toolchain, emulator, and validation requirements, and [EMULATOR.md](EMULATOR.md) for the integrated Game Boy test emulator.

## Verification and remaining work

The workflow is configured to cross-compile the `.3dsx`, `.elf`, and `.smdh` artifacts with the devkitPro 3DS toolchain. A successful run for the current source revision is required before treating those artifacts as verified; physical Old 3DS runtime testing is also still required.

## Not connected yet

Multi-state/directional animation editing, importing and editing existing sprite images, the complete GB Studio renderer/editor, the original `compileData` pipeline, complete event/script editing and compilation, background/tileset editing, on-device GBDK execution, emulator audio, and a browsable ROM picker still need to be completed. The project browser now indexes original resources and opens initial native editors for scenes, actors, triggers, and project settings, but it does not yet load a project into the complete GB Studio editor.

## Porting rules

- Preserve and adapt original GB Studio code and data formats wherever technically practical.
- Target the original/Old 3DS, not only New 3DS.
- Export standard Game Boy ROMs for supported project features.
- Game art and music must be human-created or manually imported; do not use AI-generated content.
- Exported ROMs must contain no AI models, inference, or AI-generated code. Deterministic conversion, palette reduction, and compression are permitted.
