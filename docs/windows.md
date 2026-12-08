# Windows on the Symbol MK500

Both ports load from factory CE 5.0 into RAM. Resetting returns to the factory OS. Use a spare FAT-formatted SD card and stable power; the guest may write to the card.

| Latest image | Local kit | SHA-256 of `NK.BIN` |
| --- | --- | --- |
| Windows CE 6.0 B4 | `MK500_RUN` | `9adf47185124e657d3bc384aadd53e45147c72024764ca0e1f5cb80c5e1de921` |
| Windows Mobile 5.0 A5 | `WM5_RUN_A5` | `3d7375b377d447b0aa596d158628020731664841819fed6a4f8b8e0bb095927c` |

## Windows Embedded CE 6.0 B4

B4 uses Explorer with a Luna-style taskbar. The owner confirmed boot, touch, sound, and body buttons on November 5, 2026. Repeat-boot counts and a B4 device log were not collected. The B3 storage and IP results do not count as new B4 measurements.

For an existing B4 kit, copy `MK500_RUN` to SD. Run `CECHECK.EXE` before `CEBOOT.EXE`. Do not continue if the check fails. Rebuilding requires separately licensed ARMV4I Platform Builder 6.0 files; [`ce6/board`](../ce6/board) contains project-specific sources, not the complete BSP.

## Windows Mobile 5.0 A5

A5 combines a CE 5.0-derived ARM kernel with Windows Mobile 5.0 components. The owner confirmed the latest hardware results on November 7, 2026. SD, Xplorer, and calibration were exercised in prior tests. Working audio on hardware does not imply playback in the lab emulator.

For an existing A5 kit, run `WM5CHECK.EXE` before `WM5BOOT.EXE`. The checker, loader, and `NK.BIN` must be from the same revision. See [`wm5/loader`](../wm5/loader) and [`wm5/tools`](../wm5/tools) for the project loader and integration tooling. The donor ROM, factory drivers, and Microsoft build system are not distributed here.
