# ROM compiler port: source analysis and next milestones

This document records the actual GB Studio 4.3.3 build path inspected in the upstream source. It is deliberately explicit about what is and is not running on the 3DS.

## Existing GB Studio build path

The original ROM build is not a single compiler call. The source pipeline is:

1. `buildProject.ts` calls `buildRunner`.
2. `buildRunner.ts` starts `buildWorker.ts` using Node's `worker_threads`.
3. `buildWorker.ts` loads script-event handlers and calls `compileData`.
4. `compileData.ts` compiles project resources: backgrounds, tilemaps, scenes, sprites, scripts, music, sounds, palettes, and generated GBVM data.
5. `ejectBuild.ts` copies the default GBVM engine, applies project engine settings/plugins, and writes generated source/header files.
6. `validateEjectedBuild.ts` validates the generated build tree.
7. `buildManifest.ts` discovers the engine and generated C/assembly sources.
8. `makeBuild.ts` and `buildMakeScript.ts` invoke GBDK's `lcc` toolchain and link the final Game Boy ROM.

The 3DS port must preserve these project formats and generated GBVM/runtime semantics. A replacement emulator or a web-only export is not an equivalent ROM compiler.

## Confirmed platform blockers

- The desktop build runner depends on Node.js, Node filesystem APIs, `worker_threads`, and child-process execution. Those APIs are not available as-is in a native libctru application.
- `ensureBuildTools.ts` selects a prebuilt tool directory using `process.platform` and `process.arch`. The desktop build path expects host executables, not ARM11 3DS executables.
- `buildMakeScript.ts` invokes `lcc` from the GBDK toolchain and passes SDCC/assembler/linker options. Copying the desktop binaries into a `.3dsx` would not make them executable on the 3DS.
- `compileData.ts` is a large TypeScript pipeline with image/audio processing, filesystem writes, event/script traversal, and many project resource types. It cannot be treated as a small UI-only dependency.

## Reuse already established by the native app

- New projects are copied from GB Studio's original blank template in RomFS.
- The project browser recognizes the original folder + matching `.gbsproj` naming convention and reads the real project metadata.
- The sprite editor writes PNG sprite sheets and matching `.gbsres` data using GB Studio's sprite resource schema.
- The microphone recorder writes trimmed 8-bit mono 8 kHz WAV assets directly into `assets/sounds`, a format handled by GB Studio's existing WAV sound loader/compiler.

These are real project assets, not a parallel project format.

## Original GBVM runtime and linker

The source of truth for the Game Boy runtime is the repository's existing pinned `appData/engine/gbvm` submodule (GBVM commit `90e590ab103c626e6de871b7c5700bce5d57c732`). Its original VM, actor, trigger, collision, scene-state, input, camera, UI, palette, music, save/load, RTC, SGB, and mapper/banking code is retained. The 3DS port does not replace that runtime with a different engine.

A ROM link-stage wrapper now exists at `3ds/gb/Makefile`. It compiles the pinned GBVM C/assembly sources together with generated `src/data` files and links a Game Boy ROM with GBDK and the GBVM hUGE driver. It requires `GBDK_HOME` and a generated build tree. This is a link-stage integration only; it does not yet create the generated data tree.

## Native WAV sound-data pass

The native sound compiler now reads GB Studio `sound` resources of type `wav` and emits the same GBVM sample-stream structure as the desktop `compileWav` path: 32-sample blocks, 4-bit packed samples, the `0b00000110` block marker, and the `0b00000111` terminator. It writes the `sounds/<symbol>.c` and `<symbol>.h` generated files expected by the GB Studio linker. The first pass accepts uncompressed PCM WAV (8/16-bit, 1-8 channels), converts to mono 8-bit sample values, and resamples rates outside 8,000-8,192 Hz to 8 kHz. VGM and FXHammer are explicitly rejected rather than silently omitted. The microphone recorder now registers recordings as normal `sound` resources in `project/sounds`, in addition to placing their WAV data in `assets/sounds`.

## Native font-data pass

The native font compiler now reads GB Studio font PNG sheets and companion `.json` table overrides. It applies the desktop font pixel-index thresholds, slices the 8x8 glyph grid, trims transparent columns, deduplicates glyphs by trimmed width and pixel data, builds the character lookup table, and emits the GBVM `font_desc_t` C source/header pair. The first native importer bounds the input to 8 MiB and decoded dimensions to 1024x1024 for Old 3DS memory safety. It preserves the desktop compiler's bit-depth and variable-width flag rules.

## Native avatar and emote data pass

The native asset compiler now converts project avatar and emote PNG sheets into the original GBVM 2bpp tile-array resources. It applies GB Studio's separate grayscale tile palette and sprite transparency palette, preserves the desktop row/column tile ordering differences, emits emote C/header pairs, and groups avatars into 16-entry avatar font resources with the same index table/font descriptor layout as the desktop compiler. It validates resource dimensions and limits per-image decode memory on the Old 3DS.

## Native sprite-data pass

A native sprite pass now reads GB Studio sprite resources and their PNG sheets. It uses the editor's transparent-key and green-channel pixel indexes, applies per-frame occlusion masks, deduplicates visible tiles with horizontal/vertical flip matching, converts tiles to Game Boy 2bpp, splits CGB-only sprite tiles across the two object VRAM banks, and emits GBVM `spritesheet_t` data with the original eight-direction animation mapping and frame-order tables. The importer supports the standard animation types and 8x8/8x16 sprite modes. Empty sprite collections are accepted, while malformed sprite metadata, duplicate C symbols, missing PNGs, and hardware-limit overflows fail explicitly.

This pass currently compiles all indexed sprite resources in deterministic symbol order. It is not yet connected to the complete scene/actor dependency graph or ROM export orchestration. CGB-only allocation currently uses project-level `colorMode`, rather than GB Studio's per-referenced-sprite mode resolution. The full event-to-GBVM script compiler, resource reachability, music formats, and the final GBDK toolchain path remain separate work.

## Unified native asset pass

The resource converters can now be run through `gbs_compile_project_native_assets`. It checks the project index once up front, then runs background/tileset, scene tilemap/collision, palette, WAV sound, font, avatar, emote, and sprite passes in dependency-aware order while preserving per-pass report counters. It rejects incomplete project indexes and stops on the first unsupported or malformed asset rather than silently generating partial output. The existing background pass is explicitly still monochrome-only, so projects with backgrounds in mixed/CGB mode are rejected until that converter is extended.

## Project resource validation

Before running its native conversion passes, the pipeline now validates that every indexed resource has valid JSON, a nonempty GB Studio resource type and ID, and a globally unique resource ID. Truncated indexes and malformed resource files stop compilation with a diagnostic instead of allowing ambiguous ID lookups to select an arbitrary resource.

## Native linear-event GBVM compiler pass

The native script pass emits original-engine `.s` and header outputs for the linear GB Studio event subset `EVENT_WAIT`, `EVENT_FADE_IN`, `EVENT_FADE_OUT`, and `EVENT_MUSIC_STOP`, plus comment/end markers. It uses original GBVM VM instructions, the engine `wait_frames` banked call, the desktop fade-speed lookup, and the scene/actor/trigger symbol suffixes used by GB Studio. Literal wait durations are converted from seconds to 60 Hz frames or kept in frames. Nested branches, loops, custom-event calls, actor start/hit/update scripts, scene hit branches, and trigger enter/leave combinations are rejected rather than flattened or omitted. This is an initial executable script-generation slice, not full event compatibility.

## Required compiler milestones

1. **Native project/resource loader.** Parse `.gbsproj` and `.gbsres` files, resolve resource IDs/references, and load scenes, settings, scripts, and assets without Node. The native JSON/resource model includes bounded nested JSON Pointer access, cached document traversal, recursive script-event walking, and schema-preserving field writers. The native PNG compiler emits monochrome background data, raw-order GBVM tileset_t resources, and flattened monochrome scene tilemap backgrounds. CGB scene attributes, palette extraction, autotile resolution, full cross-reference validation, and the rest of compileData remain outstanding.
2. **Compiler data port.** Port the deterministic parts of GB Studio's resource/script compilation, keeping output compatible with the original GBVM engine. Start with small, testable units such as WAV conversion, sprite/tile data, and scene tilemaps.
3. **GBDK/GBVM toolchain port.** Build or port the required GBDK compiler, assembler, linker, hUGE driver, and GBVM engine build for the ARM11 target. This is a separate engineering task from compiling the 3DS application itself.
4. **ROM link and validation.** Feed generated data into the original GBVM/GBDK link stage in `3ds/gb/Makefile` and generate a standard `.gb` ROM. This still needs the complete compiler-generated data and an ARM11-capable toolchain strategy.
5. **Editor integration.** Connect the native project/resource model and compiler to the two-screen editor. Add richer sprite states, directional animations, backgrounds, scenes, event editing, and project settings.

## Native scene, actor, and trigger records

The native scene-data pass emits GBVM `scene_t`, `actor_t`, and `trigger_t` records from GB Studio scene resources. It reads the embedded actor/trigger arrays in their original order, resolves each actor's sprite and sprite bounds, converts tile or pixel actor coordinates, retains fractional move speeds, and maps direction, animation speed, persistence, pinning, and collision groups/flags. It connects scene backgrounds, collision tables, player sprites, palette aliases, actor/trigger arrays, and the currently supported initialization/interaction scripts to their generated symbols.

The pass intentionally stops on unsupported event forms (such as actor start/update scripts, collision-condition branches, and scene hit scripts), nonempty parallax, or custom scroll bounds. These are not silently discarded. Trigger enter/leave scripts share one current GBVM symbol and therefore both being nonempty is rejected. Full script semantics, trigger flags beyond the default mode, parallax data, exclusive sprite/tile reservation, and complete project dependency ordering remain unfinished.

## Extended variable and flag events

The `EVENT_VARIABLE_MATH` random operand now supports direct assignment when valid integer `minValue`/`maxValue` bounds are provided. Random arithmetic remains rejected because it requires a reserved temporary local; this keeps the emitted script layout from colliding with wait locals.

The native linear GBVM script compiler now supports GB Studio `EVENT_VARIABLE_MATH` for set/add/subtract/multiply/divide/modulo operations with variable, boolean, and integer operands, including the standard 0–255 clamp option. It also supports `EVENT_ADD_FLAGS` and `EVENT_CLEAR_FLAGS` by reading the 16 individual flag toggles and emitting GBVM bitwise RPN operations. Random operands remain unsupported until temporary-local allocation can be matched safely; comparison branches, random ranges, loops, dialogue, actor movement, and many other event families remain unported.

## Current status

The native 3DS application, project creation, project inspection, four-frame sprite authoring, and project-integrated microphone sound authoring are implemented and cross-compiled by CI. The complete GB Studio editor and the original ROM compiler are **not yet ported**. No `.gb` ROM build is claimed by this branch at this stage.

All game art and music must remain human-created or manually imported. Exported ROMs must contain no AI models, inference, or AI-generated code.
