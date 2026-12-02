#!/usr/bin/env bash
# kde-lockscreen.sh against fixture PAM files (no root, nothing outside a
# temp dir).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
script=$here/../scripts/kde-lockscreen.sh
fail() { echo "FAIL: $*" >&2; exit 1; }
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
mkdir -p "$t/vendor" "$t/etc"
cp "$here/pam/kde" "$here/pam/kde-fingerprint" "$t/vendor/"
cp "$here/pam/common-auth" "$t/etc/"
export PAM_VENDOR_DIR=$t/vendor PAM_ETC_DIR=$t/etc

"$script" enable >/dev/null
k=$t/etc/kde; f=$t/etc/kde-fingerprint
grep -q pam_fprintd "$k" && fail "password stack still scans the finger"
grep -q '^auth.*pam_unix.so' "$k" || fail "password stack lost pam_unix"
grep -q '^@include common-auth' "$k" && fail "common-auth still included"
grep -q '^auth.*optional.*pam_kwallet5' "$f" && fail "kde-fingerprint still blocks on kwallet"
grep -q '^auth.*pam_fprintd' "$f" || fail "kde-fingerprint lost pam_fprintd"
grep -q '^session.*pam_kwallet5' "$f" || fail "kde-fingerprint lost the kwallet session hook"
# the jump in the generated stack must land on pam_permit
awk '/^auth/ {n++; if ($0 ~ /success=1/) j = n + 2; if ($0 ~ /pam_permit/) p = n} END {exit !(j == p)}' "$k" \
  || fail "[success=1] does not land on pam_permit"

"$script" enable >/dev/null                      # idempotent
cp "$k" "$t/kde.ours"; echo "# local edit" > "$k"   # someone else's file
"$script" enable >/dev/null 2>&1 && fail "overwrote a file it did not write"
cp "$t/kde.ours" "$k"

"$script" disable >/dev/null
[[ ! -e $k && ! -e $f ]] || fail "disable left overrides"

echo "auth required pam_sss.so" >> "$t/etc/common-auth"
"$script" enable >/dev/null 2>&1 && fail "accepted an unknown module in common-auth"
[[ ! -e $k ]] || fail "wrote files despite refusing"
echo "PASS"
