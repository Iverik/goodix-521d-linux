#!/usr/bin/env bash
# Run a libfprint example program (enroll / verify / identify / manage-prints)
# against the system libfprint with ONLY this driver's TOD module loaded from
# the build dir. Nothing is installed; fprintd/PAM are untouched. Prints are
# stored in build/fprun/test-storage.variant. Stop fprintd first
# (sudo systemctl stop fprintd) so it does not hold the sensor.
#
#   scripts/fp-example.sh enroll
#   scripts/fp-example.sh verify
#
# Env: G521D_CALIBRATION, G521D_PSK  (default: the installed files under
#      /var/lib/fprint/goodix521d, which need root; point these at readable
#      copies to run unprivileged)
#      G521D_DUMP_DIR  write each press's raw frame there (biometric data!)
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
repo=$(dirname "$here")
build="$repo/build"
ex_src="$repo/_upstream/libfprint-ubuntu/examples"
ex_bin="$build/fpex"
name=${1:?usage: fp-example.sh enroll|verify|identify|manage-prints}

if [[ ! -x "$ex_bin/$name" ]]; then
  [[ -d "$ex_src" ]] || {
    echo "missing $ex_src: clone it with:" >&2
    echo "  git clone --depth 1 -b ubuntu/devel https://git.launchpad.net/ubuntu/+source/libfprint $repo/_upstream/libfprint-ubuntu" >&2
    exit 1; }
  mkdir -p "$ex_bin/inc/libfprint"
  echo '#include <fprint.h>' > "$ex_bin/inc/libfprint/fprint.h"
  echo '#include "/usr/include/libfprint-2/tod-1/fpi-compat.h"' > "$ex_bin/inc/libfprint/fpi-compat.h"
  # shellcheck disable=SC2046
  gcc -O1 -o "$ex_bin/$name" "$ex_src/$name.c" "$ex_src/storage.c" "$ex_src/utilities.c" \
    -I"$ex_src" -I"$ex_bin/inc" $(pkg-config --cflags --libs libfprint-2)
fi

mkdir -p "$build/fprun"
cd "$build/fprun"
export FP_TOD_DRIVERS_DIR="$build"
export G_MESSAGES_DEBUG="${G_MESSAGES_DEBUG:-libfprint-goodix521d}"
[[ -n ${G521D_DUMP_DIR:-} ]] && mkdir -p "$G521D_DUMP_DIR"
exec "$ex_bin/$name"
