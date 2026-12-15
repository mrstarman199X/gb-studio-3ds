# GB Studio on Nintendo 3DS

This directory contains the first native Nintendo 3DS application target for the Old/Original 3DS family. It is a separate platform layer; it does not replace the GB Studio project format, editor logic, compiler, or GBVM.

## Build

Install devkitPro with the `3ds-dev` package, then run:

```sh
cd 3ds
make
```

The output is `gb-studio-3ds.3dsx`.

The GitHub Actions workflow at `.github/workflows/3ds.yml` builds this target on pushes to `3ds-port` and on manual dispatch.

## Current status

The native shell initializes both 3DS screens, accepts D-pad/button input and touchscreen selection, and provides distinct entry points for projects, sprite editing, sound editing, ROM building, and settings.

Those editor/compiler sections are intentionally marked as not yet connected. This is a platform bring-up milestone, not a claim that the full GB Studio editor or ROM compiler already runs on 3DS.

## Porting rules

- Preserve and adapt original GB Studio code and data formats wherever technically practical.
- Target the original/Old 3DS, not only New 3DS.
- Export standard Game Boy ROMs for supported project features.
- No AI-generated art or music, and no AI models, inference, or generated code in artwork, audio, or exported ROMs. Deterministic conversion and compression are permitted.
