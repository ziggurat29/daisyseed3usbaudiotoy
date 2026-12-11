#!/usr/bin/env bash
# Build inside the ds3-arm container (tools/docker/Dockerfile).
#
#   ./build.sh              build the firmware -> build/ds3usbaudiotoy.{elf,bin}
#   ./build.sh clean        remove build/
#   ./build.sh libdaisy     build 3rdpty/libDaisy/build/libdaisy.a (once, and
#                           again whenever libDaisy changes)
#   ./build.sh <make args>  anything else is passed to make, e.g. APP_TYPE=BOOT_QSPI
set -euo pipefail

root="$(cd "$(dirname "$0")" && pwd -W 2>/dev/null || pwd)"
run() { MSYS_NO_PATHCONV=1 docker run --rm -v "$root:/w" -w "$1" ds3-arm "${@:2}"; }

case "${1:-}" in
libdaisy) run /w/3rdpty/libDaisy make -j8 "${@:2}" ;;
*)        run /w make -j8 "$@" ;;
esac
