#!/bin/bash
# Compare the same ARM64 loop and offscreen GLES draws on both sides.
# Usage: bench.sh HDC_TARGET OHOS_NATIVE_SDK ANGLE_LIB_DIR [--software]
# Run against a test VM. Results exclude startup and HDC transfers.
set -euo pipefail
cd "$(dirname "$0")/../../.."
target=${1:?HDC target required}
sdk=${2:?OpenHarmony native SDK required}
angle=${3:?directory containing libEGL.dylib and libGLESv2.dylib required}
hdc=(build/sdk/toolchains/hdc -t "$target")
mkdir -p Mac/.build
work=$(mktemp -d "$PWD/Mac/.build/bench.XXXXXXXX")
dest="/data/local/tmp/ohvz-${work##*/}"
echo "Results in $work"
mkdir "$work/include"
for name in KHR EGL GLES2; do ln -s "$sdk/sysroot/usr/include/$name" "$work/include/"; done
for name in EGL GLESv2; do ln -s "$angle/lib$name.dylib" "$work/"; done
"${hdc[@]}" shell "mkdir -m 700 $dest"
for test in arm draw; do
    file="Mac/Tests/Metal/$test.c"
    clang -arch arm64 -O2 -Wall -Werror -I "$work/include" -L "$work" "$file" -lEGL -lGLESv2 -o "$work/$test"
    "$sdk/llvm/bin/clang" --target=aarch64-linux-ohos --sysroot="$sdk/sysroot" -O2 -Wall -Werror \
        "$file" -lEGL -lGLESv3 -o "$work/guest-$test"
    "${hdc[@]}" file send "$work/guest-$test" "$dest/$test"
    "${hdc[@]}" shell "chmod 700 $dest/$test"
done
for test in arm draw; do
    rounds=8
    if [[ $test = draw ]]; then rounds=4; fi
    for ((i=1; i<=rounds; i++)); do
        sides="host guest"
        if ((i%2==0)); then sides="guest host"; fi
        for side in $sides; do
            file="$work/$side-$test.$i"
            if [[ $side = host ]]; then
                (cd "$work"; "./$test") > "$file"
            else
                "${hdc[@]}" shell "$dest/$test" | tr -d '\r' > "$file"
            fi
            if [[ $test = draw ]]; then
                grep -q 'Metal Renderer' "$file"
                [[ $(grep -c '^GPU ' "$file") = 25 ]]
            else
                grep -q '^CPU .* 68f622c755a2863e$' "$file"
            fi
        done
    done
    for side in host guest; do
        printf '%s %s ' "$side" "$test"
        awk '$1=="CPU" || ($1=="GPU" && FNR>=9) {print $2}' "$work/$side-$test".* |
            sort -n | awk '{v[NR]=$1} END { print NR,"samples, median ms",(v[NR/2]+v[NR/2+1])/2 }'
    done
done
# Compare both sample pixels of every draw, even those in the warm-up.
awk '/^GPU / { if (!x) {x=$3; y=$4} if (!y || x==y || x!=$3 || y!=$4) exit 1 }' "$work/"{guest,host}-draw.*
if [[ ${4:-} = --software ]]; then
    "${hdc[@]}" shell "LIBGL_ALWAYS_SOFTWARE=1 $dest/draw --software" | tee "$work/software.log"
    grep -q llvmpipe "$work/software.log"
fi
"${hdc[@]}" shell "rm -f $dest/arm $dest/draw && rmdir $dest"
