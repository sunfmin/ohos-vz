#!/bin/sh
# Stop what scripts/up.sh started.
cd "$(dirname "$0")/.."
build/sdk/toolchains/hdc kill >/dev/null 2>&1
[ -f out/vm.pid ] && pkill -P "$(cat out/vm.pid)" 2>/dev/null; pkill -f 'release/ohvz --kernel build/oniro' 2>/dev/null
pkill -f 'sleep 86400' 2>/dev/null
pkill -f 'revtun_host.py 58555' 2>/dev/null
rm -f out/console.in out/vm.pid
echo stopped
