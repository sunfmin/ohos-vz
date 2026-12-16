#!/system/bin/sh
# Run inside an idle test VM with the desktop helper active. Keep the window
# stationary. Restore its original viewport even when a check fails.
set -eu
queue=/dev/ohvz-input
test -p "$queue"
original=$(grep '^display .* 0$' /dev/ohvz-status | tail -1 | cut -d' ' -f2- | sed 's/ 0$//')
test -n "$original"
trap 'echo R "$original" >"$queue"' EXIT
check() {
    echo R "$1" "$2" >"$queue"
    sleep .4
    echo M "$3" "$4" >"$queue"
    sleep .45
    row=$(hidumper -s 3101 -a '-c' | sed -n '/lastPhysicalX/{n;n;p;}' | cut -d'|' -f4,5)
    actual=$(echo "$row" | sed 's/|/ /g;s/  */ /g;s/^ //;s/ $//')
    echo "$1 x $2 expected $5 $6, got $actual"
    test "$actual" = "$5 $6"
}
check 1220 810 16384 16384 610 405
sleep 12
check 728 1192 8192 16384 182 596
