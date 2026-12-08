# MK500 Android 1.6 A5.3 build kit

This download assembles the SD card files locally. It is not a prebuilt Android system image. Obtain the matching `android-1.6_r03-linux.zip` separately; the SDK, its `init` binary and its filesystem are not in this download.

On Linux or WSL, unpack this archive and run from its root:

```sh
python3 assemble_a53_kit.py --sdk /path/to/android-1.6_r03-linux.zip
```

Requires Python 3.11+, GNU gzip (tested with 1.14), e2fsprogs and an ext4 or other Linux temporary directory. `--output` selects an existing parent directory. The script creates a new `ANDROID16_GUI_RUN` folder and refuses to overwrite an existing kit. It does not modify the SDK or a physical device. The generated kernel is verified against the exact A5.3 SHA-256. The locally generated system uses the A5.3 Android files, but its ext2 filesystem metadata can differ. The included data seed is empty of user files and third-party apps.

Copy the folder to a spare FAT SD card, not to a card containing the only copy of your data. Supply your own MK500 `touch-calibration.txt` with `--calibration` if you have one. Under factory CE, run `ANDCHECK.EXE` first. Only boot `ANDROID.EXE` if the checks pass. The first boot may take several minutes to initialize the Dalvik cache. See the project documentation for the tested A5.3 configuration and limitations.

The template contains parts of the compiled Linux image, with the SDK executable removed. The builder reads that executable from your local SDK, reinserts it and verifies the assembled image. The exact modified Linux source and configuration are in the release's `linux-2.6.29-mk500-A5.3-source.tar.gz`. The resolved stage0 sources are under `stage0-source/`, and the loader and MK500Controls sources are in the repository's `android16/` tree. No Google or Microsoft SDK package, personal calibration file or used data image is included.
