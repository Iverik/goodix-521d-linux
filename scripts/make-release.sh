#!/usr/bin/env bash
# Build the binary release archive from a clean release build.
#
#   scripts/make-release.sh [OUTDIR]      (default: dist/)
#
# Produces OUTDIR/goodix521d-ubuntu26.04-amd64.tar.gz and SHA256SUMS. The
# version comes from meson.build. CI runs this for tagged releases; the
# archive layout (lib/, bin/, scripts/) is what scripts/install.sh expects.
set -euo pipefail

root=$(cd "$(dirname "$0")/.." && pwd)
out=$(realpath -m "${1:-$root/dist}")
version=$(sed -n "s/^  version: '\(.*\)',$/\1/p" "$root/meson.build")
[[ -n $version ]] || { echo "cannot read version from meson.build" >&2; exit 1; }
name=goodix521d-$version
archive=goodix521d-ubuntu26.04-amd64.tar.gz

build=$(mktemp -d)
stage=$(mktemp -d)
trap 'rm -rf "$build" "$stage"' EXIT

meson setup "$build" "$root" --buildtype=release >/dev/null
meson compile -C "$build" >/dev/null
meson test -C "$build" --print-errorlogs

d=$stage/$name
install -d "$d/lib" "$d/bin" "$d/scripts" "$d/docs"
install -m 0644 "$build/libfprint-goodix521d.so" "$d/lib/"
install -m 0755 "$build/g521d-pair" "$build/g521d-calibrate" "$build/g521d-capture" "$d/bin/"
strip --strip-unneeded "$d/lib/"*.so "$d/bin/"*
install -m 0755 "$root/scripts/install.sh" "$root/scripts/fetch-firmware.sh" \
  "$root/scripts/kde-lockscreen.sh" "$d/scripts/"
install -m 0644 "$root/README.md" "$root/LICENSE" "$root/CHANGELOG.md" "$d/"
install -m 0644 "$root/docs/security.md" "$d/docs/"

mkdir -p "$out"
tar -C "$stage" -czf "$out/$archive" --owner=0 --group=0 --sort=name "$name"
(cd "$out" && sha256sum "$archive" > SHA256SUMS)
echo "$out/$archive ($version)"
