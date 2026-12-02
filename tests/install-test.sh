#!/usr/bin/env bash
# Install/uninstall round trip of a release archive. Destructive to the
# system it runs on: run it as root in a throwaway Ubuntu 26.04 container
# (CI does; locally: tests/run-in-container.sh).
#
#   tests/install-test.sh dist/goodix521d-ubuntu26.04-amd64.tar.gz
set -euo pipefail
archive=$(realpath "$1")
fail() { echo "FAIL: $*" >&2; exit 1; }
[[ $EUID -eq 0 ]] || fail "must run as root (in a container)"
[[ -f /.dockerenv || -n ${CI:-} ]] || fail "refusing to run outside a container or CI"

work=$(mktemp -d)
tar -C "$work" -xzf "$archive"
pkg=$(echo "$work"/goodix521d-*)

# a distro TOD driver that must keep loading alongside ours
tod_dir=$(dirname "$(ldconfig -p | awk '/libfprint-2-tod\.so\.1 / {p = $NF} END {print p}')")/libfprint-2/tod-1
mkdir -p "$tod_dir"; : > "$tod_dir/libfprint-tod-other.so"

# ldconfig that keeps writing after the libfprint line, so a reader that
# stops early ('| grep -q') makes it die of SIGPIPE every time instead of
# only on machines with a large library cache (the v0.1.0 bug)
shim=$(mktemp -d)
real_ldconfig=$(command -v ldconfig)
cat > "$shim/ldconfig" <<SHIM
#!/bin/sh
"$real_ldconfig" "\$@"
yes '	libpadding.so.0 (libc6,x86-64) => /nonexistent/libpadding.so.0' | head -n 200000
SHIM
chmod +x "$shim/ldconfig"
export PATH=$shim:$PATH

echo "--- install"
G521D_SKIP_DEVICE=1 "$pkg/scripts/install.sh"

m=/usr/local/lib/goodix521d
[[ $(stat -c %a "$m/libfprint-goodix521d.so") == 644 ]] || fail "module mode"
[[ -L $m/libfprint-tod-other.so ]] || fail "distro TOD driver not linked"
for t in g521d-pair g521d-calibrate g521d-capture; do
  [[ -x /usr/local/sbin/$t ]] || fail "$t not installed"
done
[[ $(stat -c %a /var/lib/fprint/goodix521d) == 700 ]] || fail "state dir mode"
grep -qx "Environment=FP_TOD_DRIVERS_DIR=$m" /etc/systemd/system/fprintd.service.d/goodix521d.conf \
  || fail "drop-in"
nm -D --defined-only "$m/libfprint-goodix521d.so" | grep -q ' T fpi_tod_shared_driver_get_type$' \
  || fail "module entry point"
# binaries resolve all their libraries on a stock system
for f in "$m/libfprint-goodix521d.so" /usr/local/sbin/g521d-*; do
  if ldd "$f" | grep 'not found'; then fail "$f has missing libraries"; fi
done
/usr/local/sbin/g521d-pair --help >/dev/null || fail "g521d-pair does not run"

echo "--- reinstall keeps the key"
head -c 32 /dev/urandom > /var/lib/fprint/goodix521d/psk.bin
G521D_SKIP_DEVICE=1 "$pkg/scripts/install.sh" >/dev/null
[[ -s /var/lib/fprint/goodix521d/psk.bin ]] || fail "reinstall removed the key"

echo "--- uninstall"
"$pkg/scripts/install.sh" uninstall
[[ ! -e $m/libfprint-goodix521d.so && ! -e $m/libfprint-tod-other.so ]] || fail "module left behind"
[[ ! -e /etc/systemd/system/fprintd.service.d/goodix521d.conf ]] || fail "drop-in left behind"
[[ -f /var/lib/fprint/goodix521d/psk.bin ]] || fail "uninstall without --unpair removed the key"
[[ -e $tod_dir/libfprint-tod-other.so ]] || fail "distro TOD driver touched"
echo "PASS"
