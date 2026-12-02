#!/usr/bin/env bash
# Run the CI test suite locally in a throwaway Ubuntu 26.04 container.
#
#   tests/run-in-container.sh
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
docker run --rm -e CI=1 -v "$root:/src:ro" ubuntu:26.04 bash -euo pipefail -c '
  cp -r /src /w && cd /w && rm -rf build* dist
  tests/ci/deps.sh
  scripts/make-release.sh dist
  shellcheck scripts/*.sh tests/*.sh tests/ci/*.sh
  tests/pam-test.sh
  tests/install-test.sh dist/goodix521d-ubuntu26.04-amd64.tar.gz
'
