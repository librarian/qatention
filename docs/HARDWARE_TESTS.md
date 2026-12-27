# Console checks on hardware and QEMU

## Check a physical controller

Build the native desktop configuration described in the [README](../README.md)
with `BUILD_TESTING=ON` (the default). The checker runs a desktop window offscreen.
It uses a real console login and can take up a console slot. Use a host with an
active video signal and a free session.

```sh
cmake --build build --target qatention-hardware-check
build/qatention-hardware-check --help
```

Pipe one line of JSON with string fields `username` and `password` to standard
input. For example, with the Bitwarden CLI already unlocked and an item ID
in `BMC_ITEM_ID`, run the following from the build's source directory.

```sh
bw get item "$BMC_ITEM_ID" | jq -ce '.login | {username,password}' |
  build/qatention-hardware-check --host bmc.example.org \
    --expect-protocol aten --expect-size 1920x1080 --probe-media
```

Use `--expect-protocol megarac` for MegaRAC and omit `--probe-media`.
Leave out `--expect-size` when the host may legitimately change display modes.
Use `--web-port` for nonstandard HTTPS ports. Each live wait defaults to 30
seconds and can be set with `--timeout` (1–120 seconds).

HTTPS uses system trust. To add trusted PEM certificates for the process,
use `--ca-file path/to/chain.pem`. For an ATEN console with a separately
trusted certificate, pass `--console-sha256` with its independently verified
64-character hex fingerprint and, if needed, `--console-port` (default 5900).
The pin applies only to that console endpoint. HTTPS verification stays enabled.

The checker requests a refresh after receiving video, checks the desktop
console's frame dimensions and protocol-specific menu state, then compares
each recorded frame hash during offline replay. The ATEN slot probe checks
that mounting remains available while reading slot status. Shutdown checks
include the HTTP logout response (2xx), pending requests and cleared users.
A successful logout response does not independently prove server-side expiry.

The tool sends no keystrokes, pointer events, power changes or media attachments.
It uses temporary profiles and a temporary video trace, which can contain screen
content. Normal exit removes the temporary directory. Add `--frame-hashes`
only when comparing known images. A static desktop may legitimately return
two identical images. Replay checks consistency, while the VM test below
compares against independently known pixels.

Each run prints one JSON result with a `passed` boolean, a `failures` list
and measurements such as `frames`, `packets`, `mismatches` and `logoutHttp`.
Exit status 0 means success, 1 means a failed check, and 2 means invalid
options, credentials input or local setup. Run once per controller. Ordinary
CTest and CI never read operator credentials or contact a physical controller.

## Exercise a VM locally

The default `hardware_fixture` test runs the checker against a local HTTPS
and TLS console server. It covers successful refresh, stalled video, incorrect
expectations, invalid input and a rejected logout.

On Linux, install `qemu-system-x86` and `nasm` and enable the VM test in the
same desktop build directory. The Linux desktop CI job enables it automatically.

```sh
cmake -S . -B build -DQATENTION_QEMU_TEST=ON
cmake --build build --target qatention-hardware-check
ctest --test-dir build -R '^(hardware_fixture|qemu_console)$' --output-on-failure
```

The test assembles a 512-byte boot sector, boots a disposable x86 guest using
TCG with no network adapter, and attaches QEMU's
[IPMI BMC simulator](https://www.qemu.org/docs/master/system/invocation.html)
over ISA KCS. The screen turns green after the guest validates a Get Device ID
reply. On the client's refresh request, the fixture sends Space through
[QMP](https://www.qemu.org/docs/master/interop/qemu-qmp-ref.html) and reads
the new blue screen. A loopback server encodes the two VGA captures as ATEN
Hermon RGB555 frames. The test checks both decoded image hashes independently.

QEMU supplies the guest, VGA and IPMI device. The test server supplies the
vendor login and video protocol. Real controllers are still needed to check
vendor firmware, MegaRAC streaming and physical input delivery.
