#!/usr/bin/env bash
# Offline guest-side tests that run on macOS without a VM, SDK download or private image.
# Future guest logic tests extend this script.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
mac=$(cd "$here/../.." && pwd)
out="$mac/.build/guest-tests"
mkdir -p "$out"

clang++ -std=c++17 -Wall -Wextra -Werror -O2 "$here/rfb_test.cpp" -o "$out/rfb_test"
"$out/rfb_test"

clang -std=c11 -Wall -Wextra -Werror -Wno-unknown-warning-option -Wno-unterminated-string-initialization -O2 "$here/audio_adapter_test.c" -o "$out/audio_adapter_test"
"$out/audio_adapter_test"

# Check syntax of guest POSIX shell scripts without executing them.
for script in \
	"$mac/Guest/build.sh" \
	"$mac/Guest/check-pointer.sh" \
	"$mac/Guest/ghostty/enter" \
	"$mac/Guest/ghostty/launch" \
	"$mac/Guest/ghostty/start" \
	"$mac/Guest/ghostty/startghost" \
	"$mac/Guest/ghostty/talk"; do
	sh -n "$script"
done

# Check syntax of guest Python preparation scripts without writing __pycache__ into the tree.
python3 -B - "$out" "$mac/Guest/Audio/prepare.py" "$mac/Guest/Launcher/prepare.py" <<'PY'
import os
import py_compile
import sys

out_dir = sys.argv[1]
for index, path in enumerate(sys.argv[2:]):
    cfile = os.path.join(out_dir, f"guest_script_{index}.pyc")
    py_compile.compile(path, cfile=cfile, doraise=True)
PY
echo "guest script syntax checks passed"
