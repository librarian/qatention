#!/usr/bin/env bash
# Extract only the pinned X10 4.07 image into the caller's temporary directory.
set -euo pipefail
umask 077
cd "${1:?temporary directory}"
curl -fsSL --retry 4 --max-time 150 -o bundle.zip \
    https://www.supermicro.com/Bios/softfiles/31954/X10SDV_2.6a_AS4.07_SUM2.14.0.zip
echo 'f6d515072ee1efafb84de6904a237a5a118d9f04789cbcf11c87f8d511977597  bundle.zip' | sha256sum -c -
unzip -p bundle.zip 'BMC_X10AST2400-C001MS_20260529_04.07_STD (1).zip' > BMC.zip
unzip -p BMC.zip BMC_X10AST2400-C001MS_20260529_04.07_STD.bin > bmc.bin
echo '759f44c57786a886111378ceae9f990900fae9529b49239466a44207297309da  bmc.bin' | sha256sum -c -
