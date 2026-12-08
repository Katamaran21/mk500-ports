#!/usr/bin/env bash
set -euo pipefail
project=/mnt/d/DownloadNEW/wincemk500/android16
kernel=/home/unix/mk500-android16/kernel
toolchain=/home/unix/mk500-android16/toolchains/arm-eabi-4.4.0/bin/arm-eabi-
build=/home/unix/mk500-android16/build
mkdir -p "$build"
python3 "$project/tools/prepare_kernel.py" --kernel "$kernel" --project "$project"
make -C "$kernel" ARCH=arm INSTALL_HDR_PATH=/home/unix/mk500-android16/headers headers_install > "$project/build/headers-build.log" 2>&1
cp "$project/bringup/init.c" "$project/bringup/calibration.c" "$project/bringup/calibration.h" \
    "$project/bringup/test_calibration.c" "$project/bringup/start.S" "$project/build/font8x8.h" "$build/"
cp -r "$project/bringup/include" "$build/"
"${toolchain}gcc" -mcpu=xscale -marm -mfloat-abi=soft -Os -fomit-frame-pointer -fno-builtin -ffreestanding -static -nostdlib \
    -Wall -Wextra -I"$build/include" -I/home/unix/mk500-android16/headers/include -I"$build" \
    "$build/init.c" "$build/calibration.c" "$build/test_calibration.c" "$build/start.S" \
    -Wl,-e,_start -Wl,--build-id=none -lgcc -o "$build/init"
qemu-arm -cpu arm926 "$build/init" --selftest > "$project/build/init-selftest.log"
cat > "$build/initramfs.list" <<EOF
dir /dev 0755 0 0
dir /dev/input 0755 0 0
dir /proc 0555 0 0
dir /sys 0555 0 0
dir /sd 0755 0 0
dir /system 0755 0 0
dir /data 0755 0 0
nod /dev/console 0600 0 0 c 5 1
nod /dev/tty0 0600 0 0 c 4 0
nod /dev/fb0 0600 0 0 c 29 0
nod /dev/input/event0 0600 0 0 c 13 64
nod /dev/input/event1 0600 0 0 c 13 65
nod /dev/input/event2 0600 0 0 c 13 66
nod /dev/input/event3 0600 0 0 c 13 67
nod /dev/mmcblk0 0600 0 0 b 179 0
nod /dev/mmcblk0p1 0600 0 0 b 179 1
nod /dev/loop0 0600 0 0 b 7 0
file /init $build/init 0755 0 0
EOF
cp "$project/product/mk500-bringup.config" "$build/mk500.config"
printf 'CONFIG_INITRAMFS_SOURCE="%s"\n' "$build/initramfs.list" >> "$build/mk500.config"
make -C "$kernel" ARCH=arm CROSS_COMPILE="$toolchain" KCONFIG_ALLCONFIG="$build/mk500.config" allnoconfig > "$project/build/config-build.log" 2>&1
make -C "$kernel" -j8 ARCH=arm CROSS_COMPILE="$toolchain" zImage > "$project/build/kernel-build.log" 2>&1
cp "$kernel/arch/arm/boot/zImage" "$project/build/kernel.zImage"
cp "$kernel/.config" "$project/build/kernel.config"
cp "$kernel/System.map" "$project/build/System.map"
cp "$build/init" "$project/build/linux-test-init"
python3 "$project/tools/bind_kernel.py"
python3 "$project/tools/test_input_registration.py" --build-dir "$build" --kernel-dir "$kernel"
python3 "$project/tools/record_calibration_validation.py" --build-dir "$build" --kernel-dir "$kernel"
