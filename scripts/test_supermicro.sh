#!/usr/bin/env bash
# Run a pinned Supermicro BMC image with a disposable x86 Linux host.
set -euo pipefail
umask 077
board=${1:?X11, X12, X13 or X14}
kit=$(realpath "${2:?emulator kit}")
clients=$(realpath "${3:?client build directory}")
kernel=${4:?Linux kernel}
busybox=${5:?static BusyBox}
release=${6:?kernel release}
case "$board" in
    X11) package=33519/X11SSL-F_3.7_AS1.82_SUM2.15.0-p1.zip ;;
    X12) package=32914/X12STH-F-LN4F-SYS_2.6_AS01.06.18_SAA1.6.0-p7.zip ;;
    X13) package=32535/BMC_X13AST2600-F201MS_20260911_01.04.23_STDsph.zip ;;
    X14) package=30648/BMC_X14AST2600-C601MS_20260505_01.03.11.01_STDsph.zip ;;
    *) echo "Unsupported board: $board" >&2; exit 2 ;;
esac

lab=$(mktemp -d)
trap 'rm -rf "$lab"' EXIT
archive=${7:-}
if [[ -z $archive ]]; then
    archive="$lab/package.zip"
    curl -fsSL --retry 4 --max-time 360 --retry-max-time 420 -o "$archive" \
        "https://www.supermicro.com/Bios/softfiles/$package"
fi
# The pinned launcher checks both the archive and the extracted flash image.
timeout -s INT -k 15s 15m python3 -Bu "$kit/qatention/supermicro.py" \
    "$kit/bin" "$board" "$archive" --client "$clients/asus-client" \
    --kernel "$kernel" --busybox "$busybox" --release "$release" --accel tcg

if [[ $board != X11 && ${QATENTION_TEST_AGENT:-0} == 1 ]]; then
    PYTHONPATH="$kit/qatention" timeout -s INT -k 15s 12m python3 -Bu \
        "$(dirname "$0")/../tests/vendor_agent.py" "$kit/bin" "$board" "$archive" \
        --capture "$clients/qatention/qatention-capture" \
        --kernel "$kernel" --busybox "$busybox" --release "$release"
fi
