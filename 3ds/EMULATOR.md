# Built-in Game Boy test emulator

The 3DS app now vendors Walnut-CGB, a C99 DMG/Game Boy Color emulator core derived from Peanut-GB. The core's upstream MIT copyright and license notices are retained in `include/walnut_cgb.h`.

The initial frontend is being connected to the 3DS UI. It is intended to load standard `.gb`/`.gbc` ROMs, display the emulated screen, map 3DS controls, and preserve cartridge RAM in a sibling `.sav` file. The upstream core supports common MBC1/MBC2/MBC3/MBC30/MBC5 cartridge families.

This is not yet a claim of full emulator accuracy: the upstream core documents LCD timing inaccuracies and unsupported mapper families. Audio/APU integration, an on-screen ROM browser, host-side automated gameplay tests, and connecting the emulator to the GB Studio build pipeline remain required. The emulator must become the test target for generated ROMs, not just a standalone ROM launcher.
