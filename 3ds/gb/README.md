# Original GBVM ROM build integration

The GB Studio repository already pins the original GBVM engine as the submodule at `appData/engine/gbvm` (commit `90e590ab103c626e6de871b7c5700bce5d57c732`). This is the actual Game Boy runtime: VM, state handlers, actor/trigger/collision systems, input, camera, palette, UI, audio, save/load, RTC, SGB, and mapper-aware banking. It is not replaced with a 3DS-side game runtime.

`Makefile` is the ROM-link stage for that original engine. It compiles the GBVM C/assembly source together with generated project files under `PROJECT_BUILD_ROOT/src/data`, uses the project's generated headers, and links a standard Game Boy ROM with the original hUGE driver and GBDK.

Required inputs:
- Initialized GB Studio repository submodules.
- A compatible GBDK toolchain selected through `GBDK_HOME`.
- A generated project build tree containing `src/data` and `include/data`, as produced by GB Studio's `ejectBuild` / `compileData` stages.

This completes neither the native project compiler nor the on-device GBDK port. The remaining central engine work is porting GB Studio's TypeScript resource/script compiler and asset pipeline into the 3DS application, and providing an ARM11-compatible way to execute the GBDK compile/link stages. The Makefile is a direct bridge to the authentic GBVM runtime once generated data exists; it is not a fake or simplified engine.
