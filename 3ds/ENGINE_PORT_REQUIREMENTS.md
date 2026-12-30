# Full GB Studio engine port requirements

This is the engine-readiness checklist for the native Nintendo 3DS port. The 3DS is the editor/build host; exported games remain ordinary Game Boy ROMs. A native UI that can save PNGs is not, by itself, a GB Studio engine port.

## 1. Project model and compatibility
- Parse and write .gbsproj and every .gbsres type using the actual GB Studio schema, including defaults, optional fields, version/release metadata, IDs, indexes, symbols, and nested structures.
- Resolve references between scenes, actors, triggers, sprite sheets, palettes, backgrounds, tilesets, fonts, music, sounds, emotes, avatars, and engine fields. Detect missing, duplicate, stale, and cyclic references.
- Preserve unknown fields and resource data when editing so a 3DS save does not silently discard desktop-only metadata.
- Handle supported GB Studio versions and migrations. Never hardcode project versions when copying the upstream template.
- Support project settings, variables, engine field values, plugins, custom engine source, and project-local assets.
- Implement atomic saves, backups/recovery, path normalization, file-size limits, and clear malformed-resource errors.

## 2. Complete editor model
- Scene editor: scene list, dimensions, tilemaps, background/tileset selection, collision layers, parallax, color mode, scene bounds, and transitions.
- Actor editor: placement, coordinate modes, sprite sheet, state/direction, movement and animation speeds, collision groups/flags, persistence, pinning, and actor scripts.
- Trigger editor: placement, size, enter/leave scripts, and prefab behavior.
- Sprite editor: full canvas size/origin, metasprite tile placement, 8x8 and 8x16 modes, multiple states, directional animations, frame timing, flip flags, object palettes, priority, and tile limits. The current 16x16 four-frame tool is only a starter.
- Background and tileset editors: tile/pixel editing, tile attributes, autotiles, collision data, tilemaps, palettes, and conversion previews.
- Script/event editor: nested events, command arguments, branches, loops, child script sections, event ordering, and validation using the same command registry as the compiler.
- UI/font editor: dialogue frames, text boxes, variable text, font metrics, glyph mapping, UI elements, avatars, emotes, and text rendering.
- Music and sound editors: UGE/MOD import, patterns/instruments/effects, sound effects, recording, trim, conversion, and previews.
- Global settings: Game Boy model/color mode, cartridge mapper, save/battery settings, Super Game Boy options, engine fields, and compiler options.

## 3. Event language, scripting, and GBVM
- Load original built-in script-event definitions and argument schemas, including deprecated commands and version-specific behavior.
- Load project plugins and custom event handlers safely and deterministically. Do not execute arbitrary Node/Electron plugin code on the 3DS.
- Preserve nested event structure and compile every supported event into the same GBVM operations and data layout as desktop GB Studio.
- Port script building, expression/value conversion, symbol resolution, variable/switch handling, text encoding, labels, branch targets, and event validation.
- Port or reuse a GBVM assembler/compiler path that generates the bytecode and headers expected by the engine.
- Maintain an explicit compatibility table. Unsupported commands must produce precise errors, never be silently omitted.

## 4. Game Boy runtime and engine systems
- Main loop, frame timing, VBlank synchronization, input polling, and deterministic script scheduling.
- Scene loading/unloading, transitions, spawn points, camera movement, scrolling, and scene boundaries.
- Background tilemaps, tile attributes, palettes, animation, parallax, and VRAM transfers.
- Actor rendering, metasprite animation, directional states, movement, collision, triggers, and actor lifecycle.
- Collision maps, solid/platform flags, movement resolution, and interaction/hit handling.
- Script VM execution, wait/yield behavior, parallel/child scripts, actor/scene/global contexts, and cancellation/cleanup.
- Dialogue and text rendering, font glyphs, variable substitution, choices, menus, portraits/avatars, and emotes.
- Global variables, flags/switches, timers, random values, persistent actors, and scene state.
- Music playback and sound effects, channel arbitration, pause/resume, tempo, and effects.
- Save data, SRAM layout, mapper support, batteryless configuration, save versioning, and corruption-safe behavior.
- Game Boy hardware initialization, DMG/CGB/SGB feature paths, interrupts, bank switching, and memory layout.

## 5. Asset conversion and hardware limits
- Reproduce desktop image indexing, transparency, palette conversion, tile slicing, tile deduplication, flips, metasprite optimization, and VRAM bank allocation.
- Enforce Game Boy tile, metasprite, background, palette, map, ROM-bank, RAM, and VRAM constraints before linking.
- Convert and validate WAV/VGM/UGE/MOD data using the same supported formats and driver behavior as the original pipeline.
- Preserve DMG/CGB behavior and selected color mode; do not flatten all projects into a single four-color mode.
- Preserve asset references and deterministic generated output ordering.
- Provide previews reflecting actual Game Boy output, not just the 3DS display.

## 6. Build toolchain and pipeline
The original sequence is project load -> event/plugin registry -> used-asset analysis -> resource/script compilation -> GBVM data generation -> engine/plugin ejection -> ejected-build validation -> build manifest -> C/assembly compilation -> ROM link -> ROM validation.

Required equivalents:
- Project/resource loading and schema validation; used-asset analysis and dependency resolution.
- Sprite, background, tileset, palette, font, avatar, emote, sound, music, scene, and script compilers.
- Engine schema and engine-field application; plugin attribution, custom engine code, source/header generation.
- Generated GBVM data and compiler validation.
- GBDK lcc, SDCC, assembler, linker, hUGE driver, and support libraries.
- Link options for mapper, ROM/RAM banking, DMG/CGB/SGB flags, batteryless settings, debug symbols, and supported target.
- Build cancellation, progress, warnings, logs, temporary cleanup, and reproducible output.
- Final ROM header/checksum/size validation and expected sidecar/debug exports.

The desktop Node worker cannot simply run on the 3DS. A native compiler front end, embedded toolchain, or split build architecture is needed. The choice must be proven against Old 3DS RAM, CPU, storage, and executable constraints. Do not assume host GBDK binaries run on ARM11.

## 7. 3DS-specific reliability
- Touchscreen coordinate mapping, stylus edge cases, button navigation, keyboard entry, and focus management.
- Top/bottom layout, redraw discipline, frame pacing, input repeat, and suspend/resume.
- SD removal/full/read-only handling, long paths, Unicode filenames, directory limits, and robust scanning.
- Memory budgets for decoded images, undo history, audio capture, build data, and compiler buffers; avoid loading all assets into RAM.
- Streaming/chunked asset processing, compression/decompression, cache eviction, and cleanup after cancelled operations.
- Microphone service lifecycle, audio buffer alignment, playback resource ownership, and safe recorder shutdown.
- Crash recovery, build logs, diagnostic export, resource/event-specific errors, and no data loss on failed saves.
- CI tests for schema, deterministic conversions, compiler output, ROM structure, and emulator execution. Physical hardware testing is useful but not the sole correctness gate.

## 8. Built-in Game Boy test emulator (mandatory)
- Integrate a real DMG and CGB emulator directly into the 3DS app; a desktop-only test runner or static preview does not satisfy this requirement.
- Launch freshly built project ROMs from inside the editor without requiring a separate homebrew application.
- Support the cartridge mappers and save/RTC behavior used by the compiler's supported project targets.
- Map 3DS buttons and touchscreen controls, provide pause/reset/exit, and preserve cartridge save data.
- Integrate audio/APU playback and keep emulation frame pacing synchronized with the 3DS display/audio services.
- Provide test hooks for scripted button input, frame stepping, emulator error reporting, frame capture, and save-state or deterministic reset where practical.
- Run the same emulator core in host CI so generated ROMs can be tested automatically before being copied to hardware.
- Validate CPU instructions/timing, PPU output, mapper banking, interrupts, timers, DMA, SRAM, RTC, and DMG/CGB compatibility with established test ROM suites. Document any unsupported tests or known inaccuracies rather than silently skipping them.

## 9. Automated acceptance gates
1. Open, edit, save, close, and reopen real GB Studio projects without losing unknown fields or references.
2. Import/edit representative sprite, background, tileset, font, music, and sound assets and compare deterministic output with desktop GB Studio.
3. Compile every built-in event command and representative nested scripts.
4. Build fixtures covering scenes, actors, triggers, collisions, dialogue, variables, menus, music, sounds, save data, and DMG/CGB modes.
5. Compare generated intermediate data against the original desktop compiler.
6. Link valid .gb files and validate header, mapper, banks, checksums, and output size.
7. Run ROMs automatically in the same Game Boy emulator core integrated into the 3DS app; inject scripted controls and verify gameplay milestones, audio, transitions, and save/load.
8. Run CPU/PPU/timing/mapper test ROM suites and compare deterministic frame captures for representative DMG and CGB projects.
9. Stress-test large projects, memory pressure, malformed assets, cancelled builds, and interrupted saves.
10. Confirm unsupported events/resources never silently disappear from exported games.

## 10. AI-content restriction
All art, sprites, backgrounds, animation frames, music, and sound must be human-created or manually imported. No AI generation or inference for art, music, or ROM code. Deterministic conversion, compression, palette reduction, and format conversion are allowed. Exported ROMs must not contain AI models, inference engines, or AI-generated code.

## Current implementation gap
The native target has a project browser, blank-project creation, a basic sprite tool, and microphone WAV recording. It does not yet have the full project/resource model, complete editor, script/event compiler, GBVM pipeline, default engine integration, GBDK/SDCC toolchain, or ROM-level automated tests. These are independent milestones and must be implemented, not represented as already working.