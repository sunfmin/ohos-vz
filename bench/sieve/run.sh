#!/bin/sh
# Run from the benchmark directory on OpenHarmony. Each row is one process.
set -eu
cd "$(dirname "$0")"
mkdir -p plain
cp sieve.abc plain/sieve.abc
compile() {
    ark_aot_compiler --compiler-target-triple=aarch64-unknown-linux-gnu \
        --compiler-enable-litecg=true "$@"
}
compile --aot-file="$PWD/plain/sieve" "$PWD/plain/sieve.abc"
# Collect a profile in an untimed process. Compile the profiled version separately.
./runner --enable-pgo-profiler=true --compiler-pgo-profiler-path="$PWD/sieve.ap" \
    --compiler-pgo-hotness-threshold=0 "$PWD/sieve.abc" >/dev/null
compile --compiler-pgo-profiler-path="$PWD/sieve.ap" --compiler-pgo-hotness-threshold=0 \
    --aot-file="$PWD/sieve" "$PWD/sieve.abc"
for base in plain/sieve sieve; do
    test -s "$base.an" && test -s "$base.ai" || exit 1
done
round() {
    for variant do
        case "$variant" in
            abc) ./time-one abc ./runner "$PWD/sieve.abc" ;;
            aot) ./time-one aot ./runner --aot-file="$PWD/plain/sieve" "$PWD/plain/sieve.abc" ;;
            pgo) ./time-one pgo ./runner --aot-file="$PWD/sieve" "$PWD/sieve.abc" ;;
            zig) ./time-one zig ./sieve-zig ;;
            moon) ./time-one moon ./sieve-moon ;;
        esac
    done
}
round abc aot pgo zig moon >/dev/null
echo 'variant primes computation_ms process_ms cpu_ms'
# Balance positions and adjacent pairs by rotating the order and reversing it.
set -- abc aot pgo zig moon
for _ in 1 2 3 4 5; do
    round "$1" "$2" "$5" "$3" "$4"
    round "$4" "$3" "$5" "$2" "$1"
    set -- "$2" "$3" "$4" "$5" "$1"
done
