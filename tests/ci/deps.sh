#!/usr/bin/env bash
# Build and runtime dependencies on Ubuntu 26.04 (CI and local containers).
set -euo pipefail
export DEBIAN_FRONTEND=noninteractive
apt-get update -qq
apt-get install -y -qq --no-install-recommends \
  ca-certificates git meson ninja-build pkg-config gcc g++ binutils \
  libgio-2.0-dev libgusb-dev libssl-dev \
  libfprint-2-dev libfprint-2-tod-dev fprintd \
  libopencv-core-dev libopencv-imgproc-dev \
  libopencv-features2d-dev libopencv-calib3d-dev \
  curl 7zip shellcheck >/dev/null
