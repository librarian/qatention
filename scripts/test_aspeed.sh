#!/usr/bin/env bash
# Run the pinned emulator kit against clients built from this checkout.
set -euo pipefail
cd "$(dirname "$0")/.."
kit=$(realpath "${1:?emulator kit}")
clients=$(realpath "${2:?client build directory}")
image=$(realpath "${3:?raw X10 firmware}")
guest=(--kernel "${4:?Linux kernel}" --busybox "${5:?static BusyBox}")
if [[ -n ${6:-} ]]; then
    guest+=(--release "$6")
fi

tools="$kit/qatention"
capture="$clients/qatention/qatention-capture"
python3 -B "$tools/test.py" "$kit/bin"

# The tests share fixed loopback ports. Each boots a fresh BMC snapshot.
# This is the disposable guest's factory password, never a hardware credential.
run_guest() {
    local script=$1
    shift
    printf '%s\n' ADMIN | timeout -s INT -k 15s 8m python3 -Bu "$tools/$script" \
        "$kit/bin" "$image" "$@" --accel tcg
}

echo 'Testing iKVM video with QMP input'
run_guest live.py "$PWD" --capture "$capture"
echo 'Testing iKVM video with USB keyboard input'
run_guest live.py "$PWD" --usb-key "$clients/usb-key"
echo 'Testing virtual CD-ROM read and removal'
run_guest media.py "$capture" "${guest[@]}"
echo 'Testing host power, reset, ACPI shutdown and forced off'
run_guest power-test.py "$clients/power-client" "${guest[@]}"
