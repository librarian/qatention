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

Add `--ocr` to include the last decoded frame's text in the JSON field
`screenText`. Recognition runs after disconnect using the same
[Tesseract setup](../README.md#copy-console-text-desktop) as the desktop.
An empty string means no text was detected. A missing engine, missing frame
or recognition failure adds `ocrError` and fails the check. For example,
to check for a login prompt, pipe the result to
`jq -e '.passed and (.screenText | contains("login:"))'`. Treat console
text as untrusted input and keep sensitive output out of CI logs.

Each run prints one JSON result with a `passed` boolean, a `failures` list
and measurements such as `frames`, `packets`, `mismatches` and `logoutHttp`.
Exit status 0 means success, 1 means a failed check, and 2 means invalid
options, credentials input or local setup. Run once per controller. Ordinary
CTest and CI never read operator credentials or contact a physical controller.

## Exercise a VM locally

The default `hardware_fixture` test runs the checker against a local HTTPS
and TLS console server. It covers successful refresh, stalled video, incorrect
expectations, invalid input and a rejected logout.

On Linux, install `qemu-system-x86` and `nasm`. Use a desktop build with
[bundled OCR](../README.md#copy-console-text-desktop) or install Tesseract
with English data. Linux desktop CI uses the bundled engine and model.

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
A second Space switches the guest to BIOS text mode. A new checker session
reads the actual VGA pixels with `--ocr` and must return the two lines
`System ready` and `Console login:` exactly.

The test then connects `qatention-cli --agent` to the loopback console.
It requests word boxes, types `ok`, sends Enter and clicks the center of
`System`. The fixture translates the client's ATEN keyboard and pointer
packets into QMP input events. The boot sector checks the BIOS keystrokes
and PS/2 mouse motion, left press within the expected character cells and
button release. It signals success through QEMU's debug port. This tests
the agent and guest input path without vendor firmware.

QEMU supplies the guest, VGA and IPMI device. The test server supplies the
vendor login and video protocol. The tests below run vendor firmware with
emulated peripherals. Physical controllers are still needed to validate
board-specific behavior.

## Vendor firmware in QEMU

The Desktop builds workflow runs a separate Ubuntu job on pull requests,
main pushes, manual builds and release preparation. It checks out a pinned
revision of [the ASPEED fork](https://github.com/librarian/aspeed-qemu),
builds the ARM and x86 emulators on a cache miss, and always compiles the
clients against the QATENtion revision under test. Change `QEMU_REV` in
[`build.yml`](../.github/workflows/build.yml) to update the emulator.
The cache contains only the emulator kit. Vendor packages are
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
cmake --build build-x10 --target qatention-cli usb-key power-client
bash scripts/test_aspeed.sh "$KIT" build-x10 "$IMAGE" \
  "/boot/vmlinuz-$(uname -r)" /bin/busybox
```

Use a readable kernel image. To use a different installed kernel, supply
its module release as the sixth argument.

### ASUS Pro WS W880-ACE SE

The ASUS step runs even if a Supermicro test fails. It uses two disposable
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

### Supermicro X11 and X14

CI boots each board in a separate step. The emulator kit requires libjpeg
for AST2600 capture. Run the protocol fixtures with
`build/core_tests supermicroCgiFallback supermicroOpenBmc`.

Use the same kit, kernel and static BusyBox as X10, plus Python 3.11 or
newer. For X11, put `smbd`, `unshare` and `ip` on PATH and enable unprivileged
user and network namespaces. The launcher creates a private loopback network.
The X11 CIFS client requires SMB1, so the temporary read-only server must
stay isolated. The script downloads and verifies each package. To use a local
ZIP, append its path as the last argument.

```bash
RELEASE=$(uname -r)
KERNEL="/boot/vmlinuz-$RELEASE"
cmake -S "$KIT/qatention/usb-key" -B build-smci -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DQATENTION_SOURCE="$PWD"
cmake --build build-smci --target asus-client
for board in X11 X14; do
  bash scripts/test_supermicro.sh "$board" "$KIT" build-smci \
    "$KERNEL" /bin/busybox "$RELEASE"
done
```

| Firmware | Raw image SHA-256 |
| --- | --- |
| [X11SSL-F 1.82](https://www.supermicro.com/en/support/resources/downloadcenter/firmware/MBD-X11SSL-F/BMC) | `56cdbe35b1c149b17a10d9a649eed9f9b80b5862ceb3f604efb481e0f38d524b` |
| [X14SAE-F 01.03.11.01](https://www.supermicro.com/en/support/resources/downloadcenter/firmware/MBD-X14SAE-F/BMC) | `9114f3a10e40f645608d333bdbfeb81a3c4e918a3c7ef8888b943148a614ce9b` |

Both tests require a green Linux console, a blue frame after Space release,
absolute mouse motion and button events, a matching SHA-256 digest for the
random file on the virtual CD, CD removal, reset of the same VM, ACPI
shutdown, forced off, cold boots and logout.

* X11 mounts a share configured on the disposable BMC. QATENtion uses the
  authenticated CGI commands and checks the reported mount state. The
  firmware serves an RFB console on `/vm`, so this test does not exercise
  local ISO streaming.
* X14 checks the standby frame, sends input through RFB and streams the
  ISO over NBD. USB port 6 carries the composite keyboard and mouse, port
  2 carries the CD and port 1 stays disconnected to isolate the guest.

### Supermicro X12 and X13

The core suite exercises the Redfish login, viewer link validation, binary
WebSocket handshake, fragmented video, keyboard, media slot query, ISO
read, detach and logout against a loopback fixture. Run
`build/core_tests supermicroRedfish acceptedCertificateDoesNotMaskHttpError`.

CI boots each board in a separate step, even if an earlier board fails.
The pinned launcher verifies the original ZIP and the extracted 64 MiB image.

| Firmware | Raw image SHA-256 |
| --- | --- |
| [X12STH-F 1.06.18](https://www.supermicro.com/en/support/resources/downloadcenter/firmware/MBD-X12STH-F/BMC) | `93409d14be6131182f56a5c55fa3ecad8e19caf5da834c1215117b6a10774125` |
| [X13SAE-F 1.04.23](https://www.supermicro.com/en/support/resources/downloadcenter/firmware/MBD-X13SAE-F/BMC) | `38ad946ff2c12cc59f3976923f2e8693c991f73ef4497d831feb77065bf44b2e` |

Both boards use an unmodified flash snapshot on `ast2600-evb` with 1 GiB RAM.
The firmware runs with restricted networking. QATENtion accepts the factory
certificate only for the test client on loopback. The launcher connects
virtual hub ports 1 (composite keyboard and mouse) and 3 (virtual CD) to
a diskless Linux guest. GPIO H2 and H3 drive power and reset. E2 reports
whether the emulated PC is running.

The test logs in while the host is off and verifies both standby status
and the 800×600 iKVM screen. Continuous polling during the first power
transition can disconnect the emulated viewer. The test client pauses
frame requests after the standby image, sends power-on and resumes video
when the BMC reports that the host is on. Reconnect is disabled, so a
dropped session fails the test.

The test checks the green Linux console, sends Space and waits for the
blue console through iKVM. It checks input events over the guest serial
port, verifies a random 256 KiB payload from the virtual CD by SHA-256,
and waits for removal. It also checks reset in the same VM, ACPI shutdown,
forced power-off, subsequent boots and Redfish logout.

Use the same kit, kernel and static BusyBox as X10, plus Python 3.11 or
newer. The shared AST2600 I/O client is built from the kit against this
checkout. Each invocation downloads its package unless you append a local
ZIP path as the last argument. X12 needs the complete X12STH-F system
bundle, including its nested BMC ZIP. X13 uses the standalone BMC ZIP.

```bash
RELEASE=$(uname -r)
KERNEL="/boot/vmlinuz-$RELEASE"
cmake -S "$KIT/qatention/usb-key" -B build-smci -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DQATENTION_SOURCE="$PWD"
cmake --build build-smci --target asus-client
for board in X12 X13; do
  bash scripts/test_supermicro.sh "$board" "$KIT" build-smci \
    "$KERNEL" /bin/busybox "$RELEASE"
done
```

### Agent OCR and USB input on X12, X13 and X14

The firmware job sets `QATENTION_TEST_AGENT=1` to boot a fresh snapshot
from the same verified ZIP after each board's power and media checks.
For a local run, build `qatention-cli` alongside `asus-client` and
install Tesseract with English data or use a build with bundled OCR.

```bash
cmake --build build-smci --target qatention-cli asus-client
QATENTION_TEST_AGENT=1 bash scripts/test_supermicro.sh X12 "$KIT" build-smci \
  "$KERNEL" /bin/busybox "$RELEASE"
```

The agent keeps one iKVM connection open. It requests
`{"op":"ocr","words":true}`, finds **System** on the live 640×480 Linux
console, checks its position, types `ok`, sends Enter and clicks the center
of the word. The test reads the vendor USB devices through Linux evdev
over a separate serial connection. It checks ordered key presses and
releases, both absolute axes within one pixel and a left-button press and
release. The same agent mounts an ISO, checks its payload digest through
the Linux guest, ejects the disk and requests a reset. The test samples the
BMC reset GPIO independently. X12 and X13 also receive a display preference
update. QMP supplies video and GPIO access. Input travels through the firmware.
