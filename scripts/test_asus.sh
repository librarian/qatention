#!/usr/bin/env bash
# Exercise two independent factory snapshots with clients from this checkout.
set -euo pipefail
cd "$(dirname "$0")/.."
kit=$(realpath "${1:?emulator kit}")
clients=$(realpath "${2:?client build directory}")
archive=$(realpath "${3:?ASUS 2.2.7 ZIP}")
guest=(--kernel "${4:?Linux kernel}" --busybox "${5:?static BusyBox}")
if [[ -n ${6:-} ]]; then
    guest+=(--release "$6")
fi

echo 'Testing ASUS MegaRAC login, video, refresh, replay and logout'
timeout -s INT -k 15s 12m python3 -Bu "$kit/qatention/asus.py" "$kit/bin" "$archive" \
    --hardware-check "$clients/qatention/qatention-hardware-check" \
    --guest "$PWD/tests/qemu_guest.asm"

echo 'Testing ASUS USB keyboard and mouse, virtual CD and power control'
timeout -s INT -k 15s 15m python3 -Bu "$kit/qatention/asus_io.py" "$kit/bin" "$archive" \
    --client "$clients/asus-client" "${guest[@]}" --accel tcg
