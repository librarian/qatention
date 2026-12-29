# Sources and licensing

The application is MIT-licensed. Protocol and Hermon decoding logic are derived
from Thomas Jones's ATENtion, with its copyright/license retained in `LICENSE`.

Reference sources inspected for this initial port:

- `librarian/ATENtion`, commit `e7acb90c1c8cab22a2a82ff22a0ef755f91816dd`.
- Existing ATENtion checkout, commit `a99e97f500c8d7ca98dfb4bb836fc1dc3b86483d`,
  including the later per-session ASPEED context/block-map API and protocol fixes.

MegaRAC console support was checked against the ASUS BMC's H5Viewer traffic
and the protocol notes and implementations in
[asus-ipmi-mcp](https://github.com/onprem-ai/asus-ipmi-mcp) at
`e5ab28f6c63e28b4109fddd7ca193106f603c30d` and
[megarac-kvm-rs](https://github.com/stevenjoezhang/megarac-kvm-rs) at
`815fda1da9835f1a05ef6cc1aeebbd502468cf90`. The client uses QATENtion's native
ASPEED decoder.

`third_party/aspeed/{decoder.cpp,decoder.h,tables.h}` derive from ASPEED
Technology's reference decoder via the latter ATENtion checkout. They retain
its MPL-2.0 attribution and license in `third_party/aspeed/LICENSE`.

Local changes include bounds and arithmetic fixes, valid-reference tracking,
and a Qt-independent C++ decoder with owned per-instance state. The C global
state/context-swapping API was removed. Quantization loading was consolidated;
bitstream parsing, block output and buffer validation now have explicit types.
The native regression corpus records output compatibility with the fixed C
implementation at qatention commit `67bbd4a`. This is a maintained derivative,
not an unchanged copy of the reference decoder.

The complete derived source and license are installed alongside the application.
The decoder is statically linked; it does not require a separate shared library.

`resources/client.pfx` is the **public vendor-distributed** generic Supermicro iKVM
client identity already embedded by ATENtion, from X10 AST2400 firmware 04.07.
It is not a user's BMC credential. It does not pin or verify the server certificate.
A client.pfx beside the executable overrides this identity.
`resources/client-cert.pem` and `resources/client-key.pem` contain the same public
vendor identity, extracted from that PFX for TLS backends without a PKCS#12
importer (including Qt SecureTransport). Custom PFX overrides still require a
backend with PKCS#12 import support.
`resources/client-2016-cert.pem` and `resources/client-2016-key.pem` are the previous
public vendor identity (valid 2016-05-19 to 2026-05-17), as embedded by ATENtion
before 1.1.1. It can be selected explicitly or used for one automatic retry
when a BMC rejects the current identity as an unknown CA.

Qt is dynamically linked. This port uses Qt Core, Gui, Network, Concurrent, WebSockets and Widgets, plus Qt Test for tests. Qt and its bundled dependencies retain
their own licenses; see https://doc.qt.io/qt-6.8/licensing.html . Development
packages include Qt's LGPL/GPL license texts. Exact Qt source releases are at
https://download.qt.io/archive/qt/6.8/6.8.3/single/ . Do not treat the application's
MIT license as replacing Qt's or ASPEED's license.

Release builds rebuild Qt WebSockets 6.8.3 with Qt's fixes for CVE-2026-114366 and
CVE-2026-114369. The [original Qt WebSockets source](https://download.qt.io/archive/qt/6.8/6.8.3/submodules/qtwebsockets-everywhere-src-6.8.3.tar.xz),
[backported patch](cmake/patches/qtwebsockets/qt-6.8.3-security.patch), and
[build script](scripts/build_qtwebsockets.sh) describe the exact module in the
packages. The deployed Qt module retains Qt's LGPL/GPL terms.

NSS and NSPR (MPL-2.0), spdlog (MIT), fmt (MIT), SQLite (public domain), and
zlib (Zlib license) are managed by the pinned vcpkg manifest. NSS and NSPR are
dynamically linked; spdlog and fmt are statically linked. Their notices are
installed under `licenses/<package>/copyright` (embedded as resources on
Android). NSS is built with its upstream libpkix option enabled, using the
registry's checksum-verified source and patches.
Linux-hosted MinGW builds additionally apply `cmake/patches/nss/mingw-source.patch`
and use NSS's Make build. The additional recipe and source patches are included
in Windows packages under `share/qatention/source/nss-patches`.
Linux-hosted macOS builds apply `cmake/patches/nss/macos-generator.patch` to
select GYP's Mach-O generator. Patches are included in the macOS bundle under
`Contents/Resources/source/nss-patches`.
Source projects: https://github.com/nss-dev/nss, https://hg.mozilla.org/projects/nspr,
https://github.com/gabime/spdlog, https://github.com/fmtlib/fmt,
https://sqlite.org/src/, and https://github.com/madler/zlib.

Windows and macOS cross-build packages include OpenSSL 3.5.9 (Apache-2.0), built from the
checksum-verified upstream source using MinGW. Its license is included under
`licenses/OpenSSL.txt`. Source: https://github.com/openssl/openssl/tree/openssl-3.5.9 .
MinGW GCC runtime libraries use the GCC Runtime Library Exception; their copyright
and exception text, the MinGW-w64 notices, and GPLv3 are included under `licenses/`.

macOS cross-build tooling uses osxcross commit
27d21e4977c9751d01199c7a226a6faf494c3dd9 and the macOS 14.5 SDK snapshot from
https://github.com/joseluisq/macosx-sdks/releases/tag/14.5 (SHA256 pinned in the
setup script). Apple SDKs retain Apple's license; the SDK is a build input and
is not included in application ZIPs. rcodesign 0.29.0 creates ad-hoc signatures
on Linux; it is also a build tool and is not included in application ZIPs.

Android preview APKs also bundle OpenSSL 3.5.9 under Apache-2.0; the build script retains its LICENSE.txt as OpenSSL.txt in the library output. Qt Quick/Controls use the same Qt licensing terms described above.

## Community contributions

[@darkfritz2](https://github.com/darkfritz2) contributed Supermicro compatibility
patches and regression tests.

- [6e88bc0](https://github.com/librarian/qatention/commit/6e88bc07aef47384461c0b00d826d80e5ad15c18)
  uses the X10DRT-PS JNLP layout and numeric-host test case documented in
  [#14](https://github.com/librarian/qatention/issues/14). The parser was
  rewritten to prefer the standard layout. The same commit adapts the F11
  forwarding patch and tests from [#15](https://github.com/librarian/qatention/issues/15)
  and the display defaults and initial frame request changes from
  [#16](https://github.com/librarian/qatention/issues/16).
- [b3b5659](https://github.com/librarian/qatention/commit/b3b56599cc964d486f53c7e7109a31e6290f2a4b)
  adapts the legacy iKVM client certificate fallback, virtual media identity
  selection and TLS test fixture from [#17](https://github.com/librarian/qatention/issues/17).

## Desktop OCR

- [Tesseract 5.5.3](https://github.com/tesseract-ocr/tesseract/tree/5.5.3)
  and the [fast language models](https://github.com/tesseract-ocr/tessdata_fast/tree/87416418657359cb625c412a48b6e1d6d41c29bd)
  are distributed under Apache-2.0. The MinGW cross-build adjusts the case
  of the Winsock import library name in the build configuration.
- [Leptonica 1.87.0](https://github.com/DanBloomberg/leptonica/tree/1.87.0)
  is statically linked into the helper. Its BSD-style license and the two
  Apache licenses are included in the desktop package's `licenses` directory.

The Windows and Linux launchers use the Go standard library. The Go license
is included as `licenses/Go.txt`. Run the download with `--extract NEW_DIRECTORY`
to access the licenses, decoder source and replaceable Qt shared libraries.
