#!/usr/bin/env bash
# Package the tested install tree without changing the Qt deployment.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
target=${2:?linux-x64 or windows-x64}
flags='-s -w'
case "$target" in
    linux-x64) output=qatention-linux-x64 ;;
    windows-x64) output=qatention-windows-x64.exe; flags+=' -H windowsgui' ;;
    *) echo "Unsupported portable target: $target" >&2; exit 1 ;;
esac
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cp "$root/scripts/portable/main.go" "$work/"
mkdir -p "$1/licenses"
cp "$root/scripts/portable/Go.txt" "$1/licenses/Go.txt"
python3 "$root/scripts/archive.py" "$1" "$work/payload.zip"
GOOS=${target%-x64} GOARCH=amd64 CGO_ENABLED=0 go build -trimpath -ldflags "$flags" -o "$output" "$work/main.go"
