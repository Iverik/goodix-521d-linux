#!/usr/bin/env bash
# Install the goodix521d driver for the system fprintd.
#
#   sudo scripts/install.sh                 install, pair, calibrate
#   sudo scripts/install.sh uninstall       remove driver files (sensor stays paired)
#   sudo scripts/install.sh uninstall --unpair
#                                           also restore the sensor's stock key
#
# Works from a source checkout (after `meson setup build && meson compile -C build`)
# or from an unpacked release archive.
#
# Writes only these paths; distro libfprint/fprintd packages are not modified:
#   /usr/local/lib/goodix521d/libfprint-goodix521d.so       driver module
#   /usr/local/sbin/g521d-{pair,calibrate,capture}          tools
#   /etc/systemd/system/fprintd.service.d/goodix521d.conf   FP_TOD_DRIVERS_DIR
#   /var/lib/fprint/goodix521d/{psk.bin,calibration.bin}    key + calibration (0700 dir)
# PAM is not changed: enabling fingerprint login is a separate, explicit step
# (see README).
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
module_dir=/usr/local/lib/goodix521d
bin_dir=/usr/local/sbin
state_dir=/var/lib/fprint/goodix521d
dropin_dir=/etc/systemd/system/fprintd.service.d
dropin=$dropin_dir/goodix521d.conf
fw_name=GFUSB_GM168SEC_APP_10034.bin
tools=(g521d-pair g521d-calibrate g521d-capture)

say() { printf '\033[1;34m==>\033[0m %s\n' "$*"; }
die() { printf '\033[1;31merror:\033[0m %s\n' "$*" >&2; exit 1; }
[[ $EUID -eq 0 ]] || die "run with sudo"

# release archive (lib/, bin/) or source build (build/)
if [[ -f $root/lib/libfprint-goodix521d.so ]]; then
  module_src=$root/lib/libfprint-goodix521d.so; tool_src=$root/bin
else
  module_src=$root/build/libfprint-goodix521d.so; tool_src=$root/build
fi

reload_fprintd() {
  if [[ ! -d /run/systemd/system ]]; then
    echo "systemd is not running: restart fprintd yourself to pick up the change"
    return
  fi
  systemctl daemon-reload
  # D-Bus activated: the next client starts it with the new configuration.
  # Stopping a unit that is not running is not an error worth reporting.
  systemctl stop fprintd.service 2>/dev/null || true
}

firmware() {
  local fw=$root/firmware/$fw_name
  [[ -f $fw ]] || "$here/fetch-firmware.sh" "$fw" >&2
  echo "$fw"
}

do_install() {
  [[ -f $module_src ]] || die "$module_src missing: build first (meson setup build && meson compile -C build)"
  # no 'ldconfig | grep -q' here: grep exiting early SIGPIPEs ldconfig,
  # which pipefail reports as failure
  tod_lib=$(ldconfig -p | awk '/libfprint-2-tod\.so\.1 / {p = $NF} END {print p}')
  [[ -n $tod_lib ]] \
    || die "libfprint-2-tod1 is not installed (apt install fprintd libfprint-2-tod1)"
  command -v fprintd-enroll >/dev/null || die "fprintd is not installed (apt install fprintd)"

  say "installing driver and tools"
  install -D -m 0644 "$module_src" "$module_dir/libfprint-goodix521d.so"
  # FP_TOD_DRIVERS_DIR replaces libfprint's default TOD directory, so link
  # any distro TOD drivers in here to keep them loading.
  local distro_tod m
  distro_tod=$(dirname "$tod_lib")/libfprint-2/tod-1
  for m in "$distro_tod"/lib*.so; do
    if [[ -e $m ]]; then
      ln -sfn "$m" "$module_dir/"
      echo "keeping distro TOD driver $(basename "$m")"
    fi
  done
  for t in "${tools[@]}"; do install -m 0755 "$tool_src/$t" "$bin_dir/$t"; done
  install -d -m 0700 "$state_dir"
  install -d -m 0755 "$dropin_dir"
  cat > "$dropin" <<EOF
# Installed by goodix-521d-linux scripts/install.sh; remove with 'install.sh uninstall'.
[Service]
Environment=FP_TOD_DRIVERS_DIR=$module_dir
# The matcher needs no thread pools; keep OpenBLAS/OpenMP single-threaded
# inside fprintd's syscall-filtered sandbox.
Environment=OPENBLAS_NUM_THREADS=1
Environment=OMP_NUM_THREADS=1
EOF
  chmod 0644 "$dropin"
  reload_fprintd   # fprintd must not hold the sensor while we pair/calibrate

  # CI has no sensor: G521D_SKIP_DEVICE=1 stops after installing files
  if [[ ${G521D_SKIP_DEVICE:-0} == 1 ]]; then
    say "G521D_SKIP_DEVICE=1: not pairing or calibrating"
    return
  fi

  say "pairing the sensor with a private key"
  if "$bin_dir/g521d-pair" status >/dev/null 2>&1; then
    echo "already paired with $state_dir/psk.bin"
  else
    "$bin_dir/g521d-pair" pair --firmware "$(firmware)"
  fi

  say "calibrating"
  if [[ -f $state_dir/calibration.bin ]]; then
    echo "keeping existing $state_dir/calibration.bin (rerun: sudo g521d-calibrate)"
  else
    "$bin_dir/g521d-calibrate"
  fi

  say "done. Enrol a finger as your normal user (not root):"
  echo "    fprintd-enroll -f right-index-finger && fprintd-verify"
  echo "  fingerprint for sudo / login / lock screen (optional):"
  echo "    sudo pam-auth-update --enable fprintd"
  echo "    sudo $here/kde-lockscreen.sh enable     # KDE Plasma only"
}

do_uninstall() {
  if [[ ${1:-} == --unpair ]]; then
    say "restoring the sensor's stock (all-zero) key"
    reload_fprintd
    "$bin_dir/g521d-pair" pair --zero --firmware "$(firmware)"
    rm -f "$state_dir/psk.bin"
  elif [[ -f $state_dir/psk.bin ]]; then
    echo "note: keeping $state_dir/psk.bin; the sensor is still paired with it."
    echo "      'uninstall --unpair' restores the stock key."
  fi
  say "removing driver files"
  rm -f "$dropin" "$module_dir/libfprint-goodix521d.so" "$state_dir/calibration.bin"
  if [[ -d $module_dir ]]; then
    find "$module_dir" -maxdepth 1 -type l -delete
  fi
  # g521d-pair stays while the sensor is paired, so it can be unpaired later
  if [[ ${1:-} == --unpair ]]; then
    for t in "${tools[@]}"; do rm -f "$bin_dir/$t"; done
  fi
  rmdir "$dropin_dir" "$module_dir" 2>/dev/null || true
  reload_fprintd
  echo "fprintd is back to its stock configuration."
  echo "enrolled prints: remove with 'fprintd-delete <user>'"
}

case "${1:-install}" in
  install)   do_install ;;
  uninstall) do_uninstall "${2:-}" ;;
  *)         die "usage: sudo $0 [install | uninstall [--unpair]]" ;;
esac
