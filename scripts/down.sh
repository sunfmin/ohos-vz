#!/bin/sh
# Stop what scripts/up.sh started, and wait until it is gone: up.sh must not
# see a process that is still exiting (that made every other restart fail).
cd "$(dirname "$0")/.."
build/sdk/toolchains/hdc kill >/dev/null 2>&1
for p in 'release/ohvz --kernel build/oniro' 'sleep 86400' 'revtun_host.py 58555'; do
  pkill -f "$p" 2>/dev/null
  i=0; while pgrep -f "$p" >/dev/null && [ $i -lt 50 ]; do sleep 0.1; i=$((i+1)); done
  pkill -9 -f "$p" 2>/dev/null
done
rm -f out/console.in out/vm.pid
echo stopped
