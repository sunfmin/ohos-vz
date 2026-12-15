#!/bin/sh
# hdc against the VM, through the reverse tunnel (scripts/up.sh starts it).
exec "$(dirname "$0")/../build/sdk/toolchains/hdc" -t 127.0.0.1:${HDC_PORT:-58555} "$@"
