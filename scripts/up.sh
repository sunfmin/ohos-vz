#!/bin/sh
# Boot the OpenHarmony VM in the background and connect hdc to it.
#   scripts/up.sh            -> VM console log in out/console.log, input via out/console.in
#   scripts/hdc.sh shell     -> a shell with hdc's permissions
# VZ's NAT network is not reachable from this Mac, so the guest runs revtun
# (tools/revtun.c) which dials out to tools/revtun_host.py; hdc connects to
# 127.0.0.1:58555. Stop with: scripts/down.sh
set -eu
cd "$(dirname "$0")/.."
HOST_IP=${HOST_IP:-$(ipconfig getifaddr en0)}
zig cc -O2 -s -target aarch64-linux-musl -static tools/revtun.c -o out/revtun
zig cc -O2 -s -target aarch64-linux-musl -static bench/bench.c -o out/bench-linux
t=$(mktemp -d); cp out/revtun out/bench-linux "$t/"
COPYFILE_DISABLE=1 tar --format ustar -cf out/tools.tar -C "$t" revtun bench-linux; rm -rf "$t"
n=$(stat -f %z out/tools.tar); dd if=/dev/null of=out/tools.tar bs=1 count=0 seek=$(( (n+511)/512*512 )) 2>/dev/null

pkill -f 'revtun_host.py 58555' 2>/dev/null || true; sleep 0.5
nohup uv run --no-project python tools/revtun_host.py 58555 58601 > out/revtun-host.log 2>&1 &
rm -f out/console.in; mkfifo out/console.in
nohup sh -c 'sleep 86400 > out/console.in' >/dev/null 2>&1 &
EXTRA_DISK=out/tools.tar nohup scripts/run-ohos.sh < out/console.in > out/console.log 2>&1 &
echo $! > out/vm.pid
# Ready when the console shell echoes a marker back.
until grep -aq '^UP-READY' out/console.log 2>/dev/null; do printf '\necho UP-READY\n' > out/console.in; sleep 2; done
printf '\nmkdir -p /data/tools && cd /data/tools && tar -xf /dev/block/vde && chmod 755 revtun bench-linux && (./revtun %s 58601 55555 >/dev/null 2>&1 &)\n' "$HOST_IP" > out/console.in
for i in $(seq 40); do
  build/sdk/toolchains/hdc tconn 127.0.0.1:58555 >/dev/null 2>&1
  build/sdk/toolchains/hdc list targets -v 2>/dev/null | grep -q '58555.*Connected' && { echo "hdc connected"; exit 0; }
  sleep 1
done
echo "hdc did not connect; see out/console.log and out/revtun-host.log" >&2; exit 1
