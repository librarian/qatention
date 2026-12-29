#!/usr/bin/env bash
# Build the CPU-only OCR helper independently of Qt and the host's image codecs.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "$1"
work=$(cd "$1" && pwd)
cd "$work"
toolchain=()
suffix=
case "${2:-linux-x64}" in
  linux-x64) ;;
  windows-x64)
    suffix=.exe
    toolchain+=("-DCMAKE_TOOLCHAIN_FILE=$root/cmake/toolchains/mingw64.cmake") ;;
  arm64|x86_64)
    # Pass the target architecture into Tesseract's nested IPO probe.
    toolchain+=(-DCMAKE_POLICY_DEFAULT_CMP0137=NEW)
    toolchain+=("-DCMAKE_TOOLCHAIN_FILE=$root/cmake/toolchains/osxcross.cmake"
                "-DCMAKE_OSX_ARCHITECTURES=$2" "-DCMAKE_EXE_LINKER_FLAGS=-Wl,-headerpad,0x1000") ;;
  *) echo "Unsupported OCR target: $2" >&2; exit 1 ;;
esac

fetch() {
  if [[ ! -f $2 ]]; then
    curl -fsSL --retry 4 "$1" -o "$2.part"
    mv "$2.part" "$2"
  fi
  echo "$3  $2" | sha256sum --check
}

fetch https://codeload.github.com/DanBloomberg/leptonica/tar.gz/refs/tags/1.87.0 1.87.0.tar.gz \
  fa2b40c5caea96d1bb93a97486262aed8731b69ce25a84a6bf5d25323e33f631
fetch https://codeload.github.com/tesseract-ocr/tesseract/tar.gz/refs/tags/5.5.3 5.5.3.tar.gz \
  9218e62793116d42a9f6d14cd9348518b27f382096eea3d0f2d1a24616bb5884
mkdir -p bundle/{tessdata,licenses}
data=https://raw.githubusercontent.com/tesseract-ocr/tessdata_fast/87416418657359cb625c412a48b6e1d6d41c29bd
fetch "$data/eng.traineddata" bundle/tessdata/eng.traineddata \
  7d4322bd2a7749724879683fc3912cb542f19906c83bcc1a52132556427170b2
fetch "$data/deu.traineddata" bundle/tessdata/deu.traineddata \
  19d219bbb6672c869d20a9636c6816a81eb9a71796cb93ebe0cb1530e2cdb22d
fetch "$data/fra.traineddata" bundle/tessdata/fra.traineddata \
  ced037562e8c80c13122dece28dd477d399af80911a28791a66a63ac1e3445ca
fetch "$data/ita.traineddata" bundle/tessdata/ita.traineddata \
  b8f89e1e785118dac4d51ae042c029a64edb5c3ee42ef73027a6d412748d8827
fetch "$data/nld.traineddata" bundle/tessdata/nld.traineddata \
  ced0e5e046a84c908a6aa7accbef9a232c4a5d9a8276691b81c6ee64d02963f6
fetch "$data/pol.traineddata" bundle/tessdata/pol.traineddata \
  c4476cdbc0e33d898d32345122b7be1cbf85ace15f920f06c7714756e1ef79b2
fetch "$data/rus.traineddata" bundle/tessdata/rus.traineddata \
  e16e5e036cce1d9ec2b00063cf8b54472625b9e14d893a169e2b0dedeb4df225
fetch "$data/spa.traineddata" bundle/tessdata/spa.traineddata \
  6f2e04d02774a18f01bed44b1111f2cd7f3ba7ac9dc4373cd3f898a40ea6b464
fetch "$data/ukr.traineddata" bundle/tessdata/ukr.traineddata \
  d59e53e2bded32f4445f124b4b00240fcac7e8044c003ab822ccb94f0b3db59b
fetch "$data/LICENSE" bundle/licenses/tessdata_fast.txt \
  cfc7749b96f63bd31c3c42b5c471bf756814053e847c10f3eb003417bc523d30
tar xf 1.87.0.tar.gz
tar xf 5.5.3.tar.gz
if [[ $suffix == .exe ]]; then
  # The cross linker searches for the import library on a case-sensitive host.
  sed -i "s/set(LIB_Ws2_32 Ws2_32)/set(LIB_Ws2_32 ws2_32)/" tesseract-5.5.3/CMakeLists.txt
fi
cp leptonica-1.87.0/leptonica-license.txt bundle/licenses/Leptonica.txt
cp tesseract-5.5.3/LICENSE bundle/licenses/Tesseract.txt

common=(-G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_INSTALL_PREFIX=$work/prefix"
        -DBUILD_SHARED_LIBS=OFF "${toolchain[@]}")
cmake -S leptonica-1.87.0 -B bl "${common[@]}" -DSW_BUILD=OFF \
  -DENABLE_ZLIB=OFF -DENABLE_PNG=OFF -DENABLE_GIF=OFF -DENABLE_JPEG=OFF \
  -DENABLE_TIFF=OFF -DENABLE_WEBP=OFF -DENABLE_OPENJPEG=OFF
cmake --build bl --target install --parallel 3
# Tesseract otherwise loads a TIFF font for debug PDFs at every startup.
cmake -S tesseract-5.5.3 -B bt "${common[@]}" "-DCMAKE_PREFIX_PATH=$work/prefix" \
  -DCMAKE_CXX_FLAGS=-DTESSERACT_DISABLE_DEBUG_FONTS \
  -DGRAPHICS_DISABLED=ON -DDISABLED_LEGACY_ENGINE=ON -DBUILD_TRAINING_TOOLS=OFF \
  -DDISABLE_TIFF=ON -DDISABLE_ARCHIVE=ON -DDISABLE_CURL=ON -DENABLE_NATIVE=OFF \
  -DLEPT_TIFF_RESULT=1 -DENABLE_NINJA_POOL=OFF
cmake --build bt --target tesseract --parallel 3
cp "bt/bin/tesseract$suffix" bundle/
