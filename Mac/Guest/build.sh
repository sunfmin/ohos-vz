#!/bin/sh
# Usage: build.sh /path/to/openharmony/native /path/to/guest/libdm.z.so /path/to/guest/libmmi-client.z.so output
set -eu
"$1/llvm/bin/clang" --target=aarch64-linux-ohos --sysroot="$1/sysroot" \
  -std=c++17 -O2 -Wall -Wextra -Werror -Wl,--allow-shlib-undefined \
  "$(dirname "$0")/desktop.cpp" "$2" "$3" -o "$4"
