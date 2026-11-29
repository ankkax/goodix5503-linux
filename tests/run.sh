#!/bin/bash
# Build and run the unit tests, with the address and undefined-behaviour
# sanitizers. Needs gcc/g++, pkg-config, glib2, openssl and opencv.
#
# The matcher tests that need a fingerprint image are skipped unless a recorded
# frame pair is given:
#   GX5503_TEST_FRAME=finger.bin GX5503_TEST_BACKGROUND=empty.bin ./run.sh
set -euo pipefail

here=$(dirname "$(readlink -f "$0")")
driver=$here/../driver/goodix5503
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT

san="-g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer"
opencv=opencv4
pkg-config --exists opencv4 || opencv=opencv5

gcc $san -Wall -Wextra -Wno-unused-parameter -I"$driver" -I"$here" \
  -o "$out/test-core" "$here/test-core.c" \
  "$driver/gx5503-proto.c" "$driver/gx5503-image.c" "$driver/gx5503-tls.c" \
  $(pkg-config --cflags --libs glib-2.0 gio-2.0 openssl)

gcc $san -Wall -Wextra -c -I"$driver" $(pkg-config --cflags glib-2.0) \
  "$here/test-match.c" -o "$out/test-match.o"
gcc $san -c -I"$driver" $(pkg-config --cflags glib-2.0) \
  "$driver/gx5503-image.c" -o "$out/image.o"
g++ $san -std=c++17 -I"$driver" $(pkg-config --cflags "$opencv") \
  "$out/test-match.o" "$out/image.o" "$driver/gx5503-match.cpp" -o "$out/test-match" \
  -Wl,--as-needed $(pkg-config --libs glib-2.0 "$opencv") 2>&1 |
  { grep -vE "libvtk|opencv_viz" || true; }

"$out/test-core"
"$out/test-match"
