# QATENtion

A C++17 / Qt 6 Widgets port of [ATENtion](https://github.com/librarian/ATENtion).
Windows x64, Linux x64, and macOS Intel/Apple Silicon cross-builds run on Linux.

## Desktop features

The original application's menu structure is retained: Power, Keys, Mouse, View,
Connection, Logging, Storage and Help. Controls use the platform's default Qt
Widgets style and palette; no custom theme is forced.

- Multiple reorderable console tabs, saved tab restoration, background streaming control.
- Saved profiles, automatic fresh-token reconnect, debug log panel and file.
- Power on/off/reset/ACPI shutdown; keyboard/mouse hotplug.
- Key combinations, custom USB HID combinations, paced clipboard typing.
- Absolute mouse, physical layout-dependent key positions on Windows/Linux,
  Windows lock-key markers, input release on focus loss and tab changes.
- Fullscreen (Ctrl+Alt+Enter), actual size, fit, smooth scaling, PNG screenshots, quality/chroma,
  full-frame cadence and FPS limits.
- User list, host-power status, session information.
- Read-only ISO mounting, drag-and-drop, slot occupancy and unmounting.
  Media has an independent connection and survives a video reconnect.
- Hermon raw tiles, palette and RLE bit-plane video; ASPEED AJPG.
- Separate screenshot/ISO diagnostic CLI.

See [docs/PARITY.md](docs/PARITY.md) for the reference baseline and remaining
differences. Automated checks use synthetic BMC transcripts; real hardware booting
from a mounted ISO is not established by those checks.

With the console focused, F11 goes to the remote host for BIOS boot menus.

**View → Display preference → Server default** leaves the ATEN controller's
current format and quality untouched. New installations use this setting.
Existing installations keep their saved preference. If high-resolution video
is slow or corrupted, select Server default and reconnect, or try 4:2:2 at
quality 6. The controller may retain its last setting across connections.

## Supermicro X11 and X14 consoles

Use automatic HTTPS login with the BMC web credentials. These two paths
have been tested with vendor firmware in QEMU.

* **X11SSL-F 1.82** supports video, keyboard, mouse and power. If the
  controller rejects both bundled Java identities, QATENtion requests
  the HTML5 viewer over the existing HTTPS session. This fallback requires
  automatic client certificate selection, no console pin and no forced
  switch to Java. For virtual media, configure the network ISO on the
  BMC's **Virtual Media → CD-ROM Image** page. In QATENtion, choose
  **Storage → Mount BMC share**. Use **Eject BMC share** when finished.
  The controller owns the mount and can keep it after disconnect. QATENtion
  leaves the share settings unchanged. The HTML5 fallback cannot stream a
  local ISO file.
* **X14SAE-F 01.03.11.01** uses Supermicro OpenBMC. QATENtion opens its
  authenticated HTML5 console, decodes raw and JPEG video, sends power
  commands through Redfish and serves a read-only ISO over NBD. Linux in
  the emulated host verified USB keyboard and absolute mouse events.

See [X11 and X14 firmware tests](docs/HARDWARE_TESTS.md#supermicro-x11-and-x14)
for the verified configurations and limitations.

## Supermicro X12 and X13 consoles

Use automatic connection with the BMC's HTTPS address, web credentials and
HTML5 iKVM enabled. If legacy login returns HTTP 400, QATENtion checks
the public Redfish service root for Supermicro session support. It then
requests a viewer ticket and connects over a secure WebSocket on the same
host and port. Closing the console deletes the Redfish session.

This path supports video, USB keyboard and mouse, power controls, storage
slot queries and read-only ISO redirection. It needs no Java viewer or
ATEN client certificate. Profiles pinned to a different console endpoint
require review before switching. Interactive two-factor login is unsupported.

Tested under QEMU with X12STH-F 1.06.18 and X13SAE-F 1.04.23. See
[firmware tests](docs/HARDWARE_TESTS.md#supermicro-x12-and-x13).

## ASUS MegaRAC consoles

With automatic connection enabled, QATENtion tries the AMI MegaRAC HTTPS login
when the Supermicro login endpoint returns HTTP 404. Use the BMC hostname, HTTPS
port and web credentials. The console uses the same HTTPS origin for its secure
WebSocket and requires a certificate trusted by the client.

MegaRAC supports video, keyboard, mouse, screenshots, and reconnect. The
controlling session can read the host power state and use the Power menu for
power on, immediate off, hard reset, and orderly shutdown. Use **Storage >
Mount ISO…** to stream a local ISO as a read-only virtual CD-ROM over the same
trusted HTTPS origin. The BMC must offer a virtual CD drive. The existing
`qatention-cli --mount-iso` command also supports this path.

## Build

Install Qt 6.8.3 (Core, Gui, Network, Concurrent, WebSockets, Widgets and Test),
CMake 3.24+, Ninja, and a C/C++ compiler. CI rebuilds Qt WebSockets 6.8.3 using
the upstream security fixes described in [THIRD_PARTY.md](THIRD_PARTY.md).

```sh
python3 scripts/setup_vcpkg.py
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH=/path/to/Qt/6.8.3/gcc_64 \
  -DCMAKE_TOOLCHAIN_FILE="$PWD/third_party/vcpkg/scripts/buildsystems/vcpkg.cmake" \
  -DVCPKG_TARGET_TRIPLET=x64-linux-qatention
cmake --build build
ctest --test-dir build --output-on-failure
cmake --install build --prefix "$PWD/dist"
```

Use the Qt `macos` directory on macOS, or `msvc2022_64` on Windows. On Windows run
from an x64 Visual Studio developer shell with LLVM available, and configure with
`-DCMAKE_CXX_COMPILER=clang-cl`. The application and ASPEED decoder are C++17.

Linux build prerequisites on Ubuntu/Debian:

```sh
sudo apt install autoconf autoconf-archive automake libtool pkg-config python3-venv zip build-essential cmake ninja-build libgl1-mesa-dev libegl1-mesa-dev libxkbcommon-dev libfontconfig1-dev
```

Run `build/qatention` (`build/qatention.app/Contents/MacOS/qatention` on macOS),
or the equivalent installed path. `--smoke-test` opens the UI briefly and checks
that TLS and the bundled client certificate can be loaded; it makes no network
connections. CI runs it both before and after packaging.

## Single-file downloads

On Windows, open `qatention-windows-x64.exe`. The build is unsigned.
On Linux, run `chmod +x qatention-linux-x64` once, then `./qatention-linux-x64`.
The Linux build targets the CI distribution's ABI and needs system graphics
and input libraries including libxkbcommon, X11/XCB, OpenGL/EGL and fontconfig.
It also requires OpenSSL 3 for TLS.

Both executables contain the desktop app, qatention-cli, Qt runtime and plugins,
OCR models, helper programs and licenses. The launcher extracts them into
a fresh temporary directory for each session and removes it on normal exit.
On Linux, set `TMPDIR` to an executable filesystem if /tmp is mounted noexec.
An optional `client.pfx` still goes beside the downloaded file.

Pass `--capture` first for the CLI. Use `--extract NEW_DIRECTORY` to keep
an unpacked copy, inspect licenses or replace shared libraries. Run the
extracted programs directly from `NEW_DIRECTORY/bin` to use your changes.
The launcher preserves the working directory for relative paths.

To build a single file from a complete deployment, use Go 1.20 or newer
and run `bash scripts/build_portable.sh dist linux-x64` or use the Windows
instructions below. macOS ships as a ZIP containing the app bundle, and
Android as an APK.

See [Console checks on hardware and QEMU](docs/HARDWARE_TESTS.md) to run
the offscreen checker against a real ATEN, Supermicro or MegaRAC controller, or boot
a disposable guest with a simulated IPMI BMC and verify its screen changes.
Linux CI also runs [Supermicro X10–X14 and ASUS W880 firmware in QEMU](docs/HARDWARE_TESTS.md#vendor-firmware-in-qemu)
to test iKVM video, USB input, virtual media and host power control.

### Managed native dependencies

`third_party/vcpkg` is an upstream Git submodule pinned to the same commit as
`builtin-baseline` in `vcpkg.json`. `scripts/setup_vcpkg.py` initializes it,
checks that both pins match and the checkout is clean, and bootstraps vcpkg.
It never follows upstream's moving branch automatically.

Setup generates `.vcpkg-overlays/nss` from that checkout's NSS recipe, then
applies the small recipe patch in `cmake/patches/nss/`. The generated recipe is
not committed. For Linux-hosted MinGW builds it selects NSS's existing Make
build, with source patches that skip MSVC's `-GT` flag and allow selecting the
shipped tools separately from NSS's test programs. Other targets retain the
upstream GYP build, with a patch selecting its macOS generator when building
macOS binaries on Linux. Both build paths enable libpkix.

To update dependencies, check out the chosen upstream commit in the submodule,
set `builtin-baseline` to that same commit, and stage the submodule pointer.
Run setup again, then the platform builds and tests. Setup stops on recipe patch
drift; source patch failures and compiler/linker errors fail the dependency
build. CI's binary cache includes the manifest, patches and triplets.

Project triplets under `cmake/triplets/` enable NSS's `--enable-libpkix` through
`VCPKG_MAKE_CONFIGURE_OPTIONS` for the GYP build; the MinGW Make build explicitly
keeps `NSS_DISABLE_LIBPKIX` unset. Select `x64-linux-qatention`,
`x64-mingw-qatention`, `x64-windows-qatention` (MSVC), `x64-osx-qatention`,
`arm64-osx-qatention`, or `arm64-android-qatention` for the target.
Linux-hosted macOS builds additionally set `OSXCROSS_ROOT`; Android builds set
`ANDROID_NDK_HOME`. The Linux-hosted Windows CI uses Ubuntu 24.04's GCC 13;
NSPR 4.36 has additional type errors with GCC 14 that this overlay does not fix.

NSS builds and validates missing-intermediate chains, checks the hostname and
TLS-server usage, and receives explicit trust anchors from Qt. Downloaded
certificates never become trust anchors. Qt remains the TLS transport; NSS uses
a bounded Qt HTTP adapter for issuer downloads, with cancellation, no redirects
or cookies, a 64 KiB response limit, and a 15-second overall deadline. Issuer
fetching runs on at most two worker threads. Tests exercise the actual NSS
integration, including the login retry after a failed incomplete-chain handshake.

spdlog owns file writing and rotation. The Qt adapter keeps the opt-in controls,
bounded UI history, and separate packet dumps. One rotated file is retained,
using spdlog's filename convention (`debug.1.log` for `debug.log`). Files remain
owner-readable/writable. The `qatention.session` Qt logging category can also
be enabled with `QT_LOGGING_RULES=qatention.session.debug=true`.

NSS/NSPR shared libraries, dynamically loaded crypto modules, and dependency
licenses are included in application packages. spdlog and fmt are linked
statically. No Rust or Cargo toolchain is required.

### GitHub build matrix

[Desktop builds](https://github.com/librarian/qatention/actions/workflows/build.yml)
runs on pushes and pull requests. It builds and tests Linux x64 and Windows x64
using Linux runners for both targets: Linux builds natively; Windows cross-compiles
with MinGW and uses Wine for the protocol tests and installed UI/TLS smoke test.
Wine validation does not replace interactive Windows hardware testing.
The Windows package bundles OpenSSL built with MinGW, requiring no MSVC runtime.
macOS cross-builds run in a separate Linux-hosted workflow.
The workflow is also runnable manually from GitHub Actions.

## Connect and saved credentials

Use **Connection > Connect / Change server**. Connecting saves the named profile
and credentials. Saved profiles appear in the dialog; manual tokens are saved too
but may expire. Windows protects passwords with current-user DPAPI, like ATENtion.
Existing plaintext Windows profiles migrate when saved. Linux stores credentials
in an atomically written, owner-readable JSON file. If a save would exceed
the 1 MiB profile file limit, the previous file remains intact.

Profiles are in Qt's application configuration directory:
%LOCALAPPDATA%/qatention/QATENtion/profiles.json on Windows, or
~/.config/qatention/QATENtion/profiles.json on Linux (respecting XDG_CONFIG_HOME).
Windows-protected passwords must be re-entered when moving profiles to another
account or platform.

New connections default to **Allow unverified BMC certificates**, matching
ATENtion. Clear it to require validation for HTTPS, console and virtual media.
Existing profiles retain their explicit choice. These endpoints may serve
different certificates: a valid web certificate does not imply the KVM certificate
is valid. The bundled vendor client identity authenticates the client, not the
server.

Choose **Client certificate** in a desktop connection profile. The ATEN console
and virtual media share the selected identity. This setting does not affect
HTTPS login, MegaRAC or server certificate verification.

- **Automatic** uses an unencrypted `client.pfx` beside the executable if present.
  Otherwise it offers the current Supermicro identity and retries once with the
  legacy identity only on a peer `unknown_ca` alert. If the TLS backend does not
  report that alert, choose the legacy identity explicitly.
- **Supermicro 2026–2041** or **Supermicro 2016–2026** forces one identity.
- **Custom file** accepts PFX/P12 on backends with PKCS#12 import support, or PEM
  with the client certificate first and a combined or separate private key.
  Enter the passphrase if needed and use **Inspect certificate** to review its
  subject, issuer and validity. Profiles store file paths only for this identity.
  Re-enter the passphrase after reopening the profile. Explicit choices and
  adjacent PFX files never fall back to another certificate.

The legacy identity expired on 2026-05-17. If the BMC rejects it as expired,
update the firmware. Temporary workarounds include disabling BMC time sync and
setting the BMC clock within the validity period (for example, 2025, which
makes event timestamps inaccurate), or disabling KVM SSL on an isolated
management network (console traffic will be unencrypted). Restore normal time
and TLS settings after updating. A separately expired server certificate can
still prevent strict verification.

With verification enabled, HTTPS login can recover a missing intermediate chain
using the certificate's AIA `caIssuers` URLs (HTTP or HTTPS). Downloads use a separate
client without BMC cookies or credentials, reject redirects, and are bounded to
64 KiB per response, six downloads, and 15 seconds total. DER certificates and PEM
chains are supported. The completed chain must validate against existing trusted
roots and the hostname; only missing-issuer handshake errors can be recovered.
Validated intermediates are cached in memory for up to 32 leaf certificates and
revalidated on reuse. They are never installed as trusted roots or imported into
Keychain. Debug logging reports retrieval and validation. This does not accept
self-signed console/media certificates or change the unverified setting.

When strict verification encounters an untrusted console certificate, the GUI
shows its endpoint and SHA-256 fingerprint. **Trust and save** stores that exact
fingerprint and endpoint in the selected profile and reconnects. Cancel leaves
the connection blocked. Saved pins are checked even when ordinary TLS validation
succeeds or the broad compatibility checkbox is enabled; changed certificates,
changed endpoints, and plaintext downgrades are rejected. A pin permits the
expected self-signed/hostname trust errors, not expiry or invalid signatures.
Use **Forget trusted console certificate** in the profile editor and Connect to
explicitly clear an old pin before reviewing a replacement. Virtual media reuses
the authenticated console's explicitly trusted certificate on the same BMC host,
including its separate media ports. Each media TLS connection must present that
exact certificate; a different certificate or plaintext downgrade is rejected,
even with the compatibility checkbox enabled. Expiry and invalid signatures remain
errors. HTTPS trust is unaffected. The command-line client does not
interactively grant trust.

Web login acquires fresh console tokens. Java-interface switching is opt-in.
Automatic reconnect allows 30 attempts: five seconds between the first five,
then thirty seconds. Receiving a console message resets the budget. Authentication
rejection, invalid protocol and TLS validation failures stop retries. Manual-token
connections do not automatically retry. An attached ISO keeps its original
web session alive across reconnects. Later console sessions log out as they
disconnect. Explicit disconnect unmounts media.

**Logging** enables diagnostics, opens the log panel/file, and clears the log.
Debug logging starts disabled on every launch on desktop and Android. Enabling it
applies only to the current app session.
Credentials and typed keys are excluded. Files rotate at 10 MiB; the panel holds
64K characters. An unsupported video packet may be captured beside the log and
contains console pixels. Logs live in the application's local data directory.
**Clear log** removes the current log, its rotated copy and the unsupported
frame dump. Video traces saved in a folder you selected remain there.

## Copy console text (desktop)

Choose **Keys → Select text on screen** to freeze the current frame locally.
Recognized words are underlined. Click a word or drag across words and lines,
then use **Copy selection** or the usual copy shortcut. Select All works too.
Press Esc or **Resume live view** to return to the latest frame. Selection
gestures and copy shortcuts stay local while the BMC session remains open.

Choose **Keys → Copy screen text…** for a plain text preview instead.
Select part of the preview and copy it, or use **Copy all**. The preview
stays on the same frame while the host screen changes. Check the result
before using it, especially punctuation, identifiers and commands.

Choose **Keys → Paste keyboard layout** to match the remote keyboard and
**Keys → OCR language** for the preview and overlay. The desktop remembers
these choices independently. Physical key forwarding is unchanged.

Desktop packages include Tesseract and nine
[tessdata_fast](https://github.com/tesseract-ocr/tessdata_fast) models
(about 29 MiB total). Recognition runs locally on the CPU, on demand. The application
pipes the image to Tesseract in memory. OCR output can contain sensitive data.

For a local Linux build with the same helper, run these commands before
building the desktop targets. The script downloads and verifies the sources
and model, then builds a static Leptonica library and Tesseract executable.

```sh
bash scripts/build_ocr.sh "$PWD/build-ocr" linux-x64
cmake -S . -B build -DQATENTION_OCR_BUNDLE="$PWD/build-ocr/bundle"
```

Without a bundled helper, development builds look for `tesseract` on PATH
with English data installed. On Debian or Ubuntu use `tesseract-ocr` and
`tesseract-ocr-eng`. Windows and macOS cross-builds use the matching target
argument from the desktop workflows.

## Desktop launch options

The desktop viewer (`qatention`) accepts optional command-line arguments and
environment variables to select a saved profile, pre-fill the connection dialog,
or connect immediately:

    qatention --profile "Lab BMC" --connect
    printf '%s\n' "$PASSWORD" | qatention --host 192.168.1.10 --user admin --password-stdin --connect
    qatention --host 192.168.1.10 --direct --port 5900 --user admin --password-stdin --connect

Without `--connect`, the connection dialog opens with the supplied values
pre-filled. With `--connect`, the viewer connects right away and keeps the
window open with the values available if the connection fails. Launches from
command-line arguments or environment variables do not modify `profiles.json`
until you click **Connect** in the dialog.

Precedence is: defaults, saved profile (`--profile` / `QATENTION_PROFILE`),
environment variables, then command-line arguments. Pass `--password-stdin`
instead of `--password` or `QATENTION_PASSWORD` whenever possible so secrets
do not appear in process lists or shell history.

| Option | Environment variable | Purpose |
| --- | --- | --- |
| `--profile <name>` | `QATENTION_PROFILE` | Load a saved profile by name |
| `--name <label>` | `QATENTION_NAME` | Session tab label |
| `--host <host>` | `QATENTION_HOST` | BMC hostname or IP address |
| `--user <user>` | `QATENTION_USER` | Username or token |
| `--password <pw>` | `QATENTION_PASSWORD` | Password or token |
| `--password-stdin` | — | Read one password line from stdin |
| `--web-port <port>` | `QATENTION_WEB_PORT` | BMC web interface port (default 443, or 80 with `--http`) |
| `--port <port>` | `QATENTION_PORT` | Direct KVM console port (default 5900; used with `--direct`) |
| `--web-login` / `--direct` | `QATENTION_WEB_LOGIN` | Toggle BMC web login (`true` / `false`) |
| `--http` / `--https` | `QATENTION_HTTP` | Use HTTP instead of HTTPS for BMC web login |
| `--tls` / `--no-tls` | `QATENTION_TLS` | Toggle TLS for direct console and media |
| `--verify-cert` / `--allow-untrusted` | `QATENTION_VERIFY_CERT` | Require verified BMC TLS certificates |
| `--switch-java` / `--no-switch-java` | `QATENTION_SWITCH_JAVA` | Switch BMC console interface to Java |
| `--client-mode <mode>` | `QATENTION_CLIENT_MODE` | `auto`, `current`, `legacy` or `custom` |
| `--client-pfx <path>` | `QATENTION_CLIENT_PFX` | Custom client certificate/PFX path (implies `custom`) |
| `--client-key <path>` | `QATENTION_CLIENT_KEY` | Separate PEM private key path |
| `--connect` | `QATENTION_CONNECT` | Connect immediately instead of pre-filling the dialog |

Boolean environment variables accept `1`/`0`, `true`/`false`, `yes`/`no` or
`on`/`off`. Run `qatention --help` for the full list.

## Diagnostic CLI

Download the standalone CLI for your platform. It includes the OCR engine,
language models and runtime libraries. No separate viewer install is needed.

| Platform | Download |
| --- | --- |
| Windows x64 | `qatention-cli-windows-x64.exe` |
| Linux x64 | `qatention-cli-linux-x64` |
| macOS Apple Silicon | `qatention-cli-macos-arm64` |
| macOS Intel | `qatention-cli-macos-x86_64` |

On Linux and macOS, make the file executable with `chmod +x`. Rename it to
`qatention-cli` (Windows: `qatention-cli.exe`) on your PATH or use the downloaded
filename in the examples. The Windows and Linux viewers also retain `--capture`.

Passwords are prompted without terminal echo.

    qatention-cli --host bmc.example --user ADMIN --output console.bmp
    qatention-cli --host bmc.example --user ADMIN --ocr
    qatention-cli --host bmc.example --user ADMIN --mount-iso installer.iso --timeout 600
    qatention-cli --check-native-decoder
    qatention-cli --help

Use `--ocr-language rus` or `--ocr-language eng+rus` with `--ocr` on either CLI.
With `--ocr`, stdout contains only recognized UTF-8 text. An empty line
means no text was detected. OCR errors go to stderr with exit status 1.
Add `--output console.bmp` to also save the same frame. For JSON output see
[hardware checks](docs/HARDWARE_TESTS.md).

Options include existing --jnlp, --raw-output, --web-port, --http,
--client-pfx, media endpoint overrides, and --verify-cert. ISO capture mode
detaches on timeout or Ctrl+C. The --raw-output option requires an ATEN
ASPEED (0x57) packet. If the captured frame has none, the screenshot is saved
and the command exits with an error. Existing screenshot/raw files are not overwritten.

On Supermicro X14, the CLI waits up to three seconds after the first raw
startup frame for live JPEG video. If only raw frames arrive, it saves the
latest one when that wait or `--timeout` expires, whichever comes first.

### Persistent agent session

Start one child process per console with stdin and stdout pipes. For example,

    qatention-cli --agent --host bmc.example --user ADMIN --verify-cert

Write the password followed by a newline to stdin (omit it with `--jnlp`).
Read the first JSON line from stdout and wait for `"event":"ready"` before
sending requests. Keep the process and both pipes open between requests.
The process runs in the foreground and owns one KVM session. It opens no
listening port. `key` and `type` send keyboard input. `mouse` sends pointer input.

Send one UTF-8 JSON object per line, flush, and read one line in response.
Requests are handled in order. An optional `id` is echoed. For example,

```json
{"id":1,"op":"status"}
{"id":2,"op":"ocr"}
{"id":3,"op":"refresh"}
{"id":4,"op":"screenshot"}
{"id":5,"op":"key","key":"F11"}
{"id":6,"op":"key","key":"Ctrl+Alt+F2"}
{"id":7,"op":"type","text":"hostname"}
{"id":8,"op":"key","key":"Enter"}
{"id":9,"op":"quit"}
```

- `status` returns the latest frame number, width, height and `provisional`
  flag. A provisional image may be a standby screen. Check `canSendInput`
  before sending keys. View-only sessions reject keyboard requests.
- `key` presses and releases one key or chord using Qt portable shortcut
  names, including `Esc`, `Tab`, `Up`, `Down`, `F1`–`F12` and `Ctrl+C`.
- `type` sends 1–4096 characters at 20 ms intervals, including
  Tab and newline (Enter). It validates the whole string before typing.
  The reply reports `typed`, including partial progress if control is lost.
  Success means input was sent. Check the screen for the host's response.
- `ocr` returns `screenText`. `screenshot` returns a base64 PNG in
  `pngBase64`. Both report the frame used, even if video advances during
  processing. No screenshot file is written.
- `refresh` requests a full update and waits for the next decoded frame.
  Use it before `ocr` to wait for new video. A timeout returns an error
  and leaves the session open.
- `mouse` moves, clicks, drags or scrolls using the screenshot's pixel
  coordinates. Check `canSendInput` before sending mouse or keyboard requests.
- `quit` acknowledges the request and starts logout. Closing stdin also
  ends the session. Wait for process exit to let logout finish.

#### Virtual media, display and power

Use the same agent connection for installation and power management.
Check `status` for `canMountIso`, `canSetDisplay`, `canPower` and `powerState`.
A console can become ready with no video when the BMC reports no signal,
or at the startup timeout if connected without a frame. A width and height
of zero mean that screenshots and OCR have no frame yet.

```json
{"op":"mount-iso","path":"installer.iso"}
{"op":"display","quality":9,"mode":444,"fps":10,"fullSeconds":5}
{"op":"power","action":"status"}
{"op":"power","action":"on"}
```

- `mount-iso` serves a local file read-only. Relative paths use the CLI's
  working directory. Wait for `mounted: true` and keep the agent running while
  the guest needs the disk. Use `{"op":"unmount-iso"}` before changing disks.
  Both `quit` and EOF detach media during shutdown. `status` reports `mounted`
  and `mediaStatus`. A failed mount leaves the session available for retry.
- `display` updates ATEN preferences. Quality ranges from 0 to 11 (best).
  Quality alone uses the selected mode or 444 for text. Mode 422 selects
  normal chroma, and 0 stops overriding the server format without undoing
  earlier changes. Omit quality with mode 0. Set `fps` to 0 for unlimited
  or 1–1000 for a frame request limit. `fullSeconds` accepts -1 for every
  frame, 0 for incremental only, or 1–60 for periodic full updates.
  Settings are requested values. OpenBMC and MegaRAC reject this operation.
- Power actions take effect **without a confirmation prompt**. Use `on` to
  start the host, `soft-off` to request ACPI shutdown, `off` to force power
  off, or `reset` for a hard reset. Forced off and reset can lose data.
  ATEN replies `sent`. OpenBMC and MegaRAC wait for the BMC to accept or
  reject the request. Poll `status` for the latest reported `powerState`
  (`on`, `off`, or `unknown`). Acknowledgement does not establish that the
  host has finished booting or shutting down.

#### OCR coordinates

Request word positions with `{"op":"ocr","words":true}`. The reply includes
`screenText` and a `words` array in reading order. Each entry has a one-based
line number and a rectangle in original screenshot pixels. For example,

```json
{"text":"System","line":1,"x":18,"y":18,"width":53,"height":13}
```

The center of this word is at pixel (44, 24). Check the response's frame
number when comparing OCR with a screenshot. The screen may change between
requests.

Use the original PNG dimensions, with (0, 0) at the top left. The agent
rejects out-of-frame coordinates. The button defaults to `left` and can
also be `middle` or `right`. Use `count: 2` for a double click. Wheel
steps are positive for up and negative for down, up to 20 per request.

```json
{"op":"mouse","action":"move","x":320,"y":240}
{"op":"mouse","action":"click","x":320,"y":240,"button":"left","count":2}
{"op":"mouse","action":"drag","x":320,"y":240,"toX":500,"toY":300}
{"op":"mouse","action":"scroll","x":320,"y":240,"steps":-3}
```

Each click and drag includes the button release. On BMCs in relative
mouse mode, the first point establishes a reference and the guest cursor
may differ from the requested position. Verify it with a screenshot.

Set defaults with `--layout us --ocr-language eng`. Override either for one
request without reconnecting. The `status` response includes the defaults
and supported codes in `layouts` and `languages`.

```json
{"op":"type","layout":"ru","text":"Привет"}
{"op":"ocr","language":"eng+rus"}
```

| Keyboard layout | Layout code | OCR language |
|---|---|---|
| US / UK | `us` / `gb` | `eng` |
| German | `de` | `deu` |
| French | `fr` | `fra` |
| Italian | `it` | `ita` |
| Dutch | `nl` | `nld` |
| Polish | `pl` | `pol` |
| Russian | `ru` | `rus` |
| Spanish | `es` | `spa` |
| Ukrainian | `ua` | `ukr` |

Match the layout already active on the remote OS. This option maps text
to physical keys and does not change the OS language or remap `key`
shortcuts. The mappings follow standard PC layouts with Shift and AltGr.
Dead-key sequences, IMEs and custom variants are unsupported.

Replies contain `ok` and, on failure, `error`. Read stderr separately for
connection diagnostics. Startup failures and dropped connections cause a
nonzero exit without automatic reconnect. `--timeout` limits startup and
each refresh, not session lifetime. Requests are limited to 64 KiB. Allow
large response lines for PNG data and keep screen contents out of logs.

## Cross-compile Windows on Linux

Install the native Linux build dependencies above plus
`g++-mingw-w64-x86-64-posix wine64 wine`. Install matching Qt 6.8.3 Linux host
and Windows MinGW SDKs (for example with `aqtinstall`). Then:

```sh
python3 scripts/setup_vcpkg.py
bash scripts/build_windows_openssl.sh "$PWD/openssl-windows" /tmp/openssl-build
bash scripts/build_ocr.sh "$PWD/build-ocr-windows" windows-x64
cmake -S . -B build-windows -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DQATENTION_OCR_BUNDLE="$PWD/build-ocr-windows/bundle" \
  -DCMAKE_TOOLCHAIN_FILE="$PWD/third_party/vcpkg/scripts/buildsystems/vcpkg.cmake" \
  -DVCPKG_TARGET_TRIPLET=x64-mingw-qatention \
  -DVCPKG_CHAINLOAD_TOOLCHAIN_FILE="$PWD/cmake/toolchains/mingw64.cmake" \
  -DCMAKE_PREFIX_PATH=/path/to/windows/6.8.3/mingw_64 \
  -DQT_HOST_PATH=/path/to/linux/6.8.3/gcc_64
cmake --build build-windows --parallel 3
cmake --install build-windows --prefix "$PWD/dist"
python scripts/package_windows.py --qt /path/to/windows/6.8.3/mingw_64 \
  --openssl openssl-windows --build build-windows --dest dist
bash scripts/build_portable.sh dist windows-x64
```

The packaging script uses Qt's `windeployqt` under Wine and runs both core tests
and the installed UI/TLS smoke test. CI caches the Windows SDK and OpenSSL build.

## Architecture

- src/core: asynchronous Qt Network sessions, video decoding, profiles and media.
- src/ui: native Qt Widgets menus, tabs, dialogs and console rendering/input.
- src/capture.cpp: command-line capture and media client.
- third_party/aspeed: MPL-2.0 C++ decoder, linked statically.
- tests: protocol vectors, mock BMC, SCSI/media, decoder, profile and UI checks.

The ASPEED decoder remains C with a C++ ownership wrapper. No .NET runtime or
separate decoder DLL is required. See [THIRD_PARTY.md](THIRD_PARTY.md).

## macOS cross-build previews

The macOS cross-build workflow uses pinned osxcross, LLVM, a checksum-verified
macOS 14.5 SDK snapshot, Qt 6.8.3 and rcodesign. Packages target macOS 12 or newer.
It builds separate arm64 (Apple Silicon) and x86_64 (Intel) ZIPs on Ubuntu.

Extract and open qatention.app. The bundles have ad-hoc code signatures, without
Developer ID signing or notarization. macOS may require Privacy & Security >
Open Anyway after the first launch attempt. The ZIP includes MACOS-TESTING.txt.
The CLI is inside qatention.app/Contents/MacOS/qatention-cli.

CI checks architectures, bundled library dependencies, signature code-page hashes and symlinks;
it cannot run the macOS application. Login, TLS, video, input and media need testing
on a Mac. macOS currently stores profile credentials in owner-readable JSON.

Mac packages use Qt's OpenSSL TLS backend with bundled OpenSSL 3.5.9. The vendor
client identity stays in process memory during authentication; SecureTransport is
excluded so it cannot import the private key into the login Keychain or prompt
for access. Existing Keychain entries from older builds are not modified.

### Investigating incremental video

Choose **Logging → Record video trace for 60 seconds…** and select a folder.
Reconnect both tabs after recording starts, reproduce the stale display, then
switch away and back. Keep the app open until the log reports that recording
has stopped. ZIP the new `qatention-trace-*` directory for analysis.

Each tab has a separate JSONL recording capped at 64 MiB, containing compressed
screen pixels, decoded-image hashes, timestamps and input counts. ATEN traces
also include frame requests. MegaRAC traces store reassembled ASPEED video
packets in the same format used by the replay tool.
These files contain screen content; use a non-sensitive console screen. They do
not record web authentication or key values. The duplicate-endpoint full-frame
workaround is disabled during recording and restored afterward; the selected
full-frame cadence is retained (use Every 5 seconds to investigate incrementals).

Replay a recording without connecting to a BMC:

```sh
qatention-cli --replay-video tab-1.jsonl --output last-frame.png
```

The report compares live and replayed image hashes. Matching hashes establish
repeatability, not decoder correctness: the captured stream must also be checked
against the reference decoder and full frames. Reconnect during recording to
provide a known decoder reset; a trace started mid-session may lack earlier state.

### Cached incremental video on ATEN/ASPEED firmware

On the tested ATEN/ASPEED BMC, incremental video requests can repeatedly return
an identical cached packet. Fresh screen content then arrives only after a
full-frame request. A five-second full-refresh interval can therefore produce
five-second visual updates even while input, packet reception, decoding, and
painting continue normally. Switching tabs triggers a full refresh and can make
the screen appear to catch up.

Packet recordings confirmed repeated identical responses between full requests;
all 835 recorded frames reproduced the live image hashes in both independent
and interleaved decoder replay. This matches the behavior documented by ATENtion
and is not specific to macOS rendering. It should not be assumed to affect every
BMC firmware version.

For affected servers choose **View → Full-frame requests → Continuous**, then use
**View → Frame rate limit** to control bandwidth and BMC load. QATENtion also
forces full requests while multiple tabs connect to the same endpoint, restoring
the configured cadence when only one connection remains. This compatibility
behavior requests fresh pictures; it does not repair the firmware's incremental
implementation.

### Opening a connection

Startup opens the profile/connection dialog. Select a saved profile or enter a
new server. The native **+ New tab** button creates another tab and opens the same
dialog. If you cancel, double-click the empty **New session** tab to choose a
profile later. Configured tabs retain their normal selection behavior.

Startup restores saved tabs disconnected and opens the profile selection dialog.
Connections start only after an explicit Connect or Reconnect action.

## Android preview

The Android ARM64 preview shares the desktop C++ protocol/decoder core and uses a
separate Qt Quick Material interface. It supports one connection, live video,
tap-to-click input and a persistent US ANSI keyboard whose main section fits the
screen width. **Fn** opens the navigation keys; **Num** opens the numpad. Tap the
same layer button again to return to the main keyboard. Ctrl/Alt/Shift/Win latch until tapped again; each
key sends immediately. Modifiers clear on disconnect or leaving the foreground.

Video initially fits both the width and height of its viewport, preserving its
aspect ratio. Pinch to zoom (up to 8x) and drag to pan/scroll, or use the +/− buttons.
**Fit** resets zoom and pan. **Actual size** maps each source pixel to one
display pixel at 1× zoom. Taps in the margins are ignored. Enable **Drag** when you need to drag the remote
mouse instead of panning the view. Android system-bar and cutout insets are reserved around the interface.
Logs can be viewed and copied from the Logs dialog.

Startup shows the connection form without connecting automatically. The preview
offers multiple saved profiles, selected by hostname and username, with **New**
and **Delete** controls. Connecting creates or updates the selected host/user
profile without affecting other profiles. It also remembers the last host and username. **Save password on this device** defaults on:
passwords are encrypted with AES-GCM using an app-specific Android Keystore key,
scoped to hostname and username. No authentication prompt is required; unchecking
the option and connecting removes that saved password. App backup is disabled.
It supports strict HTTPS verification with missing-intermediate recovery and
explicit console certificate trust, stored per host. Read-only ISO mounting is supported.
Keep the app in the foreground while serving media.
Desktop profiles and UI are unaffected.

The **Android preview** GitHub Actions workflow builds on Ubuntu and publishes
`qatention-android-arm64-preview.apk`, an installable APK for ARM64
Android 9/API 28 or newer. Download it on your phone and allow installation from
that download source. Main-branch builds use one persistent signing identity stored
in repository secrets (`ANDROID_SIGNING_KEY`, PKCS#8 DER base64, and
`ANDROID_SIGNING_CERT`, X.509 PEM base64). CI verifies that identity after signing;
version codes increase with the workflow run number. Keep a private backup of the
signing key: losing it prevents updates to existing installations. Pull-request
builds use disposable debug signing and are not update-compatible with main.

**One final uninstall is required when moving from the early debug-signed previews
to the persistent signature.** This removes old settings and console trust.
Subsequent main builds can update in place, retaining passwords and settings.

For the first device test: connect, confirm video changes, tap/drag on the video,
send text/Enter, and switch away from and back to the app. Use Logs → Copy when
reporting a problem. Actual device behavior is not established by a successful
cross-build; the workflow also runs the mobile UI/TLS smoke test on Linux.

Build locally with Qt 6.8.3 host + Android ARM64 packages, JDK 17, Android SDK 35,
and NDK 26.1.10909125, following `.github/workflows/android.yml`. OpenSSL 3.5.9 is
built from checksum-verified source with `scripts/build_android_openssl.sh` and
bundled under Android-specific library names. To test the interface on desktop:

```sh
cmake -S . -B build-mobile -DQATENTION_MOBILE=ON
cmake --build build-mobile
build-mobile/qatention
```

## Code style and analysis

Maintained C++ (`src/`, `tests/`, and `third_party/aspeed/`) follows the
[NBS clang-format style](https://github.com/ydb-platform/nbs/blob/main/.clang-format),
with Qt macros and local include groups. Use **clang-format 23.1.3** and **clang-tidy 23.1.4**;
other third-party sources and generated files are excluded. Existing Qt-style names
are retained. QML, JavaScript and Java are outside the C++ formatting check.

```sh
python -m pip install -r tools/requirements.txt
python scripts/check_cpp.py --fix  # apply formatting
python scripts/check_cpp.py        # check without modifying files
cmake -S . -B build -G Ninja -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build
python scripts/check_cpp.py --build build
```

Repeat configure/build/tidy with `-DQATENTION_MOBILE=ON` in a separate build
directory to cover the mobile interface. The Code quality workflow does both.
The NBS-inspired clang-tidy policy checks analyzer findings, bug-prone code,
performance, portability and selected modernization rules; findings fail CI.
The pragma-once portability check is excluded because all supported compilers
support the project's existing header convention.
CodeQL runs security-extended analysis on C++, Python and Actions on pushes,
pull requests and weekly. Native Windows/macOS/Android-only branches still need
their platform builds and runtime tests; Linux analysis is not full platform
coverage. Dependabot proposes weekly Actions and Python-tool updates. Qt,
OpenSSL and SDK versions remain explicit manual updates in the build workflows
and scripts.

## Releases

**Prepare draft release** is manual-only and is not triggered by pushes or tags.
Select **Run workflow** on `main` and enter a new tag such as `v0.4.0` or
`v0.4.0-rc.1`. No commit SHA is needed.

Preparation updates the shared `VERSION` file on `main`, commits it, and
explicitly dispatches Desktop builds, macOS cross-builds, Android preview and
Code quality for that exact commit. Normal main pushes do not cancel these
release builds. A failed or cancelled build stops preparation; nothing is
published. A concurrent main update can reject the version push safely; retry
preparation in that case. Repository rules must allow the workflow token to
push this version commit.

`VERSION` supplies the desktop/CLI application version, Android version name
and macOS numeric bundle version. Android's numeric version code still comes
from the Android workflow run counter and retains its persistent signing identity.
Prerelease suffixes are retained in application/Android versions; macOS bundle
metadata uses the numeric part. The version already inside a published binary
is never changed by editing a release tag.

Once all four workflows pass, preparation downloads their nine artifacts,
verifies their original SHA256 digests, and creates a **draft** with
`SHA256SUMS` and `release-source.json` recording provenance. Tags with a
suffix are marked prerelease; plain `vX.Y.Z` tags are not. Review and publish
the draft explicitly after device testing. Existing tags are rejected.
If preparation fails before a tag is created, rerunning with the same tag
reuses the version commit where possible and builds again.

The APK filename retains `preview` for compatibility; its embedded version
matches `VERSION`. macOS bundles remain ad-hoc signed, not notarized.

### Android session controls

Open **Menu** for:

- **View settings:** fit/actual size, smooth scaling, keyboard visibility, frame
  rate limit, full-frame refresh policy and display preference. Choose Server
  default or set a quality level with 4:4:4 or 4:2:2.
  These preferences are saved on the device.
- **Virtual media:** select an ISO with the system file picker, monitor its status
  and unmount it. Use a local, seekable file; download cloud-hosted images first.
  ISO data is read on demand, not copied into memory. Keep the app open while
  serving media; Android background execution is not guaranteed. Disconnecting
  asks for confirmation while media is attached and unmounts it.
- **Power:** power on/off, reset or ACPI soft off, with confirmation before sending
  the command. Current power state is shown when reported by the BMC.
- **Ctrl+Alt+Delete**, **USB hotplug** and **Debug log**.

Pinch and drag continue to zoom and scroll the console. **Fit** returns from
actual-size mode to fitting the available console area.

### Sanitizer checks and protocol code

Sanitizers are test builds, not release packaging options. On Linux with Clang
and the usual Qt development dependencies:

```sh
cmake -S . -B build-asan -G Ninja -DCMAKE_BUILD_TYPE=Debug \
  -DQATENTION_SANITIZER=address-undefined
cmake --build build-asan --parallel 3
ctest --test-dir build-asan --output-on-failure
```

Use `thread` in a separate build directory for TSan. `address` and `undefined`
are also available separately. Add `-DQATENTION_MOBILE=ON` to run the mobile
interface tests. The quality workflow runs ASan/UBSan for desktop and mobile.
TSan runs the native corpus and the concurrent decoder-context regression:
`ctest --test-dir build-tsan --output-on-failure -R '^(native_decoder|decoder_concurrency)$'`.
This exercises separate decoder sessions through the production Qt adapter. Full UI/network TSan runs currently report inside prebuilt Qt/glib;
those dependencies need an instrumented build before we can establish full
application race coverage. No race suppressions are applied. These builds
instrument our C/C++ code; the downloaded Qt SDK itself is not instrumented.

MSan requires instrumented dependencies. Running the ordinary application
against the prebuilt Qt SDK would give misleading results, so the supported
MSan target is the self-contained native decoder and its C++ test harness:

```sh
CC=clang CXX=clang++ cmake -S . -B build-msan -G Ninja \
  -DQATENTION_NATIVE_TESTS_ONLY=ON -DQATENTION_SANITIZER=memory
cmake --build build-msan --parallel 3
ctest --test-dir build-msan --output-on-failure
```

The native tests include malformed-packet and buffer-boundary regressions, a
reproducible 10,000-packet mutation corpus with an output fingerprint recorded
from the previous C implementation, and simultaneous independent sessions.
The codec has no Qt dependency or mutable process-wide decoding state. Each
`aspeed::Decoder` owns its buffers and tables; callers must serialize access to
the same instance, while separate instances can decode concurrently. Sanitizer reports fail the checks;
the tests do not ignore decoder errors. MSan does not cover Qt or UI code.
See the [Clang MSan dependency requirements](https://clang.llvm.org/docs/MemorySanitizer.html#handling-external-code)
for the requirements of a future fully instrumented application build.

Protocol code is divided by responsibility:

- `protocol.*`: console wire fields and messages.
- `mediaprotocol.*`: ATEN media envelopes, USB command/status wrappers and attachment records.
- `scsi.*`: read-only CD-ROM commands and responses.
- `media.*`: connection, TLS and mounting lifecycle.

Use descriptive names for packet buffers, offsets, lengths and command fields.
Parse into ordinary structs with explicit endian helpers rather than casting
wire bytes into packed structs. Document reserved fields, units and byte order.
Vendor compatibility constants may remain byte sequences, but must have a name
or surrounding comment explaining their purpose and which parts remain opaque.
Prefer straightforward code over compact expressions or speculative optimizations.
