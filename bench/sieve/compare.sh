#!/bin/sh
# From the Mac, with the guest connected through scripts/hdc.sh.
# Pass the OpenHarmony SDK directory and the guest paths to Zig and MoonBit.
set -eu
cd "$(dirname "$0")/../.."
root=$PWD
src=$root/bench/sieve
hdc=$root/scripts/hdc.sh
sdk=${1:?Pass the absolute path of the OpenHarmony SDK}
zig=${2:?Pass the guest Zig executable}
moon=${3:?Pass the guest moon executable}
case "$zig$moon" in *[!a-zA-Z0-9_./-]*) exit 2 ;; esac
loader=$sdk/ets/build-tools/ets-loader
native=$sdk/native
mkdir -p out/sieve
cd out/sieve

# Check the private runtime ABI before using the standalone Ark launcher.
"$hdc" file recv /system/lib64/platformsdk/libark_jsruntime.so ./libark_jsruntime.so >/dev/null
"$hdc" file recv /system/lib64/chipset-sdk-sp/libc++.so ./libc++.so >/dev/null
shasum -a 256 -c - >&2 <<'HASH'
a8654c14f678d195399bd8074890656d7e3ca51d0076b2d16322b733b935bce5  libark_jsruntime.so
f839c97d9d2e0d121e293009e7c50857c6eb7583c5422d7a1929268c16cb5afd  libc++.so
HASH
"$native/llvm/bin/clang++" --target=aarch64-linux-ohos --sysroot="$native/sysroot" \
    -std=c++17 -O2 "$src/runner.cpp" -L. -lark_jsruntime -nostdlib++ -lc++ -o runner
"$native/llvm/bin/clang" --target=aarch64-linux-ohos --sysroot="$native/sysroot" \
    -O2 "$src/time-one.c" -o time-one
node "$src/emit.cjs" "$loader/node_modules/typescript" "$src/sieve.ets"
"$loader/bin/ark/build-mac/bin/es2abc" --extension=js --opt-level=2 --output=sieve.abc sieve.js

guest=$("$hdc" shell 'mktemp -d /data/local/tmp/sieve.XXXXXX' | tr -d '\r')
case "$guest" in /data/local/tmp/sieve.??????) ;; *) exit 1 ;; esac
echo "Guest directory $guest" >&2
for f in runner time-one sieve.abc "$src/sieve.ets" "$src/sieve.zig" "$src/sieve.mbtx" "$src/run.sh"; do
    "$hdc" file send "$f" "$guest/" >/dev/null
done
"$hdc" shell "set -e
    cd $guest
    export HOME=$guest TMPDIR=$guest
    '$zig' build-exe sieve.zig -target aarch64-linux-musl -O ReleaseFast -lc -femit-bin=sieve-zig
    '$moon' build sieve.mbtx --target native --release >&2
    cp _build/sieve.mbtx/native/release/build/single/single.exe sieve-moon
    chmod 755 runner time-one sieve-zig sieve-moon run.sh
    taskset 4 ./run.sh && echo PASS" >runs.log
tr -d '\r' <runs.log | sed -n '/^variant primes /,$p' >runs.txt
cat runs.txt
if ! grep -qx PASS runs.txt || [ "$(wc -l <runs.txt)" -ne 52 ]; then
    tail -20 runs.log >&2
    exit 1
fi
