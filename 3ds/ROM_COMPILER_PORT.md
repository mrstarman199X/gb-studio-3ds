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

## Required compiler milestones

1. **Native project/resource loader.** Parse `.gbsproj` and `.gbsres` files, resolve resource IDs/references, and load scenes, settings, scripts, and assets without Node.
2. **Compiler data port.** Port the deterministic parts of GB Studio's resource/script compilation, keeping output compatible with the original GBVM engine. Start with small, testable units such as WAV conversion, sprite/tile data, and scene tilemaps.
3. **GBDK/GBVM toolchain port.** Build or port the required GBDK compiler, assembler, linker, hUGE driver, and GBVM engine build for the ARM11 target. This is a separate engineering task from compiling the 3DS application itself.
4. **ROM link and validation.** Generate a standard `.gb` ROM, validate its header/size and run it in a Game Boy emulator as an automated test.
5. **Editor integration.** Connect the native project/resource model and compiler to the two-screen editor. Add richer sprite states, directional animations, backgrounds, scenes, event editing, and project settings.

## Current status

The native 3DS application, project creation, project inspection, four-frame sprite authoring, and project-integrated microphone sound authoring are implemented and cross-compiled by CI. The complete GB Studio editor and the original ROM compiler are **not yet ported**. No `.gb` ROM build is claimed by this branch at this stage.

All game art and music must remain human-created or manually imported. Exported ROMs must contain no AI models, inference, or AI-generated code.
