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

Use `--expect-protocol supermicro` for Supermicro Redfish/HTML5 iKVM.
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
vendor login and video protocol. The tests below run vendor firmware with
emulated peripherals. Physical controllers are still needed to validate
board-specific behavior.

## Supermicro X10 and ASUS W880 firmware in QEMU

The Desktop builds workflow runs a separate Ubuntu job on pull requests,
main pushes, manual builds and release preparation. It checks out a pinned
revision of [the ASPEED fork](https://github.com/librarian/aspeed-qemu),
builds the ARM and x86 emulators on a cache miss, and always compiles the
clients against the QATENtion revision under test. Change `QEMU_REV` in
[`build.yml`](../.github/workflows/build.yml) to update the emulator.
The cache contains only the emulator kit. Both vendor packages are
downloaded at runtime into temporary directories and removed on exit.
A download or checksum failure fails the job.

### Supermicro X10

The job downloads the
[Supermicro X10SDV 4.07 firmware](https://www.supermicro.com/en/support/resources/downloadcenter/firmware/MBD-X10SDV-6C%2B-TLN4F/BMC)
and verifies the SHA-256 of both the bundle and the raw image.

The tests run under software emulation (TCG), with no dependence on KVM,
physical devices, GitHub secrets or a production BMC password. After the
firmware-free checks, four fresh BMC snapshots use the same local ports
in sequence (TCP 38443, 5900 and 38623).

- Verify green and blue iKVM frames with a key sent via QMP.
- Send Space through QATENtion and the firmware USB keyboard instead.
- Read a random file through a virtual CD, compare its checksum, and
  verify the guest sees the drive disappear when the client detaches.
- Boot Linux, reset it, shut it down via ACPI, force power off and boot
  again. Compare QATENtion's reported state with the guest and VM process.

To reproduce on Linux x86-64, extract the matching fork workflow kit
and set `KIT` to its absolute directory, containing `bin`, `share` and
`qatention`. Set `IMAGE` to the raw 4.07 file. Use the Qt, NSS and spdlog
development dependencies plus NASM, static BusyBox, kmod, cpio, xorriso
and the module decompressor. See the kit README for kernel requirements.

```sh
cmake -S "$KIT/qatention/usb-key" -B build-x10 -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DQATENTION_SOURCE="$PWD"
cmake --build build-x10 --target qatention-capture usb-key power-client
bash scripts/test_aspeed.sh "$KIT" build-x10 "$IMAGE" \
  "/boot/vmlinuz-$(uname -r)" /bin/busybox
```

Use a readable kernel image. To use a different installed kernel, supply
its module release as the sixth argument.

### ASUS Pro WS W880-ACE SE

The ASUS step runs even if the X10 tests fail. It uses two disposable
AST2600 snapshots of [ASUS BMC 2.2.7](https://www.asus.com/motherboards-components/motherboards/workstation/pro-ws-w880-ace-se/helpdesk_bios?model2Name=Pro-WS-W880-ACE-SE).
Both launchers verify the ZIP against the SHA-256 pinned in the kit.
Each sets up a temporary password and trusts the guest certificate only
for that run. Network namespaces keep the BMC address on local loopback.

- Check HTTPS and Redfish, then verify MegaRAC login, video refresh,
  trace replay and logout on green and blue x86 guest screens.
- Send Space and mouse events through QATENtion and check Linux input
  events. Read and checksum a random file on a redirected ISO and verify
  removal. Check power on, reset, ACPI shutdown, forced off and restart
  against the guest boot count and reported power state.

Use the same kit and build dependencies as X10, plus Python 3.13 or newer,
iproute2 and Linux with unprivileged user and network namespaces enabled.
Set `ASUS` to the original `Z890-W880-ASUS-2.2.7.zip`. Enable testing to
build the desktop hardware checker alongside the ASUS I/O client.

```sh
cmake -S "$KIT/qatention/usb-key" -B build-asus -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON -DQATENTION_SOURCE="$PWD"
cmake --build build-asus --target qatention-hardware-check asus-client
bash scripts/test_asus.sh "$KIT" build-asus "$ASUS" \
  "/boot/vmlinuz-$(uname -r)" /bin/busybox
```

## Supermicro X12 and X13

The core suite exercises the Redfish login, viewer link validation, binary
WebSocket handshake, fragmented video, keyboard, media slot query, ISO
read, detach and logout against a loopback fixture. Run
`build/core_tests supermicroRedfish acceptedCertificateDoesNotMaskHttpError`.

The following firmware was tested locally using the ASPEED kit.

| Firmware | Raw image SHA-256 |
| --- | --- |
| [X12STH-F 1.06.18](https://www.supermicro.com/en/support/resources/downloadcenter/firmware/MBD-X12STH-F/BMC) | `93409d14be6131182f56a5c55fa3ecad8e19caf5da834c1215117b6a10774125` |
| [X13SAE-F 1.04.23](https://www.supermicro.com/en/support/resources/downloadcenter/firmware/MBD-X13SAE-F/BMC) | `38ad946ff2c12cc59f3976923f2e8693c991f73ef4497d831feb77065bf44b2e` |

Both boot from an unmodified 64 MiB image on `ast2600-evb` with 1 GiB RAM,
snapshot flash, a 640×480 RGB24 video source and restricted networking.
Forward the first NIC's HTTPS port to loopback. After boot, assert GPIO E2
for host power good. Connect virtual hub ports 1 (composite keyboard and
mouse) and 3 (virtual CD) to the Linux guest. Load `usbhid`, `hid_generic`,
`usb_storage`, `sr_mod` and `isofs`. The reset and power buttons signal on
H3 and H2 respectively. The tests observed those outputs directly. They
did not power-cycle a physical machine.
