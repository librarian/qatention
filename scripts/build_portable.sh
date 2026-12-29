#!/usr/bin/env bash
# Package the tested install tree without changing the Qt deployment.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
target=${2:?portable target}
arch=amd64
suffix=
case "$target" in
    linux-x64) os=linux ;;
    windows-x64) os=windows; suffix=.exe ;;
    macos-arm64) os=darwin; arch=arm64 ;;
    macos-x86_64) os=darwin ;;
    *) echo "Unsupported portable target: $target" >&2; exit 1 ;;
esac
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cp "$root/scripts/portable/main.go" "$work/"
mkdir -p "$1/licenses"
cp "$root/scripts/portable/Go.txt" "$1/licenses/Go.txt"
python3 "$root/scripts/archive.py" "$1" "$work/payload.zip"
export GOOS="$os" GOARCH="$arch" CGO_ENABLED=0
if [[ $os != darwin ]]; then
    flags='-s -w'
    if [[ $os == windows ]]; then flags+=' -H windowsgui'; fi
    go build -trimpath -ldflags "$flags" -o "qatention-$target$suffix" "$work/main.go"
fi
# Use the console subsystem on Windows, even when the file is renamed.
go build -trimpath -ldflags '-s -w -X main.entry=qatention-cli' \
    -o "qatention-cli-$target$suffix" "$work/main.go"
