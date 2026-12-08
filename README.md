# Symbol MK500 OS ports

Three ports for the Symbol MK500 micro kiosk (PXA270, 64 MiB RAM). They start from the factory Windows CE environment and boot the guest in RAM without replacing the factory firmware.

| Port | Latest local revision | Verification |
| --- | --- | --- |
| Windows Embedded CE 6.0 | B4 | The device owner confirmed boot, touchscreen, audio, and body buttons. |
| Windows Mobile 5.0 | A5 | The device owner confirmed boot, sound, wired internet, and body buttons. |
| Android 1.6 Donut | A5.3 | The project author reports testing A5.3; the test environment and coverage were not specified. A5.2 controls and Enter were previously verified on the MK500. |

| Windows Mobile 5.0 A5 (emulator) | Android 1.6 A5.3 (QEMU bring-up) |
| --- | --- |
| ![Windows Mobile 5.0 A5](screenshots/wm5-a5.png) | ![Android Donut Launcher](screenshots/android-a53.png) |

- [Android 1.6 source and build inputs](docs/android.md)
- [Windows CE 6.0 and Windows Mobile 5.0](docs/windows.md)
- [Windows CE on Dreamcast](https://github.com/Katamaran21/dreamcast-wince)

This is a porting source archive, not a firmware mirror. Microsoft platform files, factory flash and SD dumps, and third-party APKs are not included. If you report a test, include the revision and whether it ran on physical hardware or in an emulator. Remove personal data from logs and screenshots.
