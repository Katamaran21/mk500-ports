# Android 1.6 Donut on the MK500

A5.3 is the latest experimental revision. From factory CE 5.0, the ARM loader boots Linux 2.6.29 on the PXA270. The kernel does not register the internal flash. Android mounts `/system` read-only and uses a separate writable `/data` filesystem on SD. Use a spare card; never publish or overwrite an existing `/data` image without checking it.

## Sources

- [`android16/kernel-overlay`](../android16/kernel-overlay) and [`android16/product`](../android16/product): board support, framebuffer, touchscreen, and configuration.
- [`android16/loader`](../android16/loader): CE ARM loader and pinned-page handoff.
- [`android16/stage2`](../android16/stage2): navigation app, physical Enter support, and GUI configuration.
- [`android16/tools`](../android16/tools): build, packaging, and validation scripts.
- [AOSP Donut build source](https://android.googlesource.com/platform/build/+/android-1.6_r2/) and [the Donut init source](https://android.googlesource.com/platform/system/core/+/android-1.6_r2/init/): upstream Android 1.6 reference. The full AOSP tree is not duplicated here.
- [Linux baseline](https://android.googlesource.com/kernel/goldfish/+/4bb8fa001050e579d1f0aedd2de8723a23426fe8): see Releases for the modified MK500 Linux source tree and configuration.

## Local Build and Boot

For a quicker route, download the A5.3 build kit from [Releases](https://github.com/Katamaran21/mk500-ports/releases/latest). It reconstructs the original kernel and builds both filesystem images offline from a separately supplied SDK ZIP. No legacy compiler is needed. See [the assembly instructions](../android16/ASSEMBLY.md).

The historical userspace input was `android-1.6_r03-linux.zip`. Verify it against [`source-lock.json`](../android16/source-lock.json); the Android SDK ZIP and SDK-derived filesystem are not provided here. The source reference tag is not a promise that a new AOSP build will be byte-identical to the SDK image.

The original build used Linux/WSL, Python 3.11+, GNU Make, e2fsprogs, the ARM EABI 4.4.0 toolchain, and the Android API 4 SDK; building the loader needs a separate CE ARM SDK. The tools reflect the historical build layout. Prepare a clean data seed instead of importing a used SD image. See `android16/tools/prepare_android_images.py`, `build_init_stage.py`, `build_gui_stage.py`, and `package_android_gui.py` for the stages and prerequisites.

For an already assembled `ANDROID16_GUI_RUN` kit, boot from a FAT SD card using `ANDCHECK.EXE` first, then `ANDROID.EXE` only if the check passes. A5.3 adds an Enter long-press return path and reduces background SD I/O.

## Test Status

The project author reports testing A5.3. The environment and features exercised were not specified. Separately, the archived A5.3 QEMU run reached Launcher but did not complete the full GUI regression. The native and ARMv5 Enter checks and the native Browser preference tests passed. The earlier A5.2 reports confirm the floating controls and Enter on a physical MK500.
