#!/bin/sh
# Which benchmark test makes VZ stop the VM? For each test: fresh VM, run it
# N times over hdc, record crash or not.  Results: out/crash-hunt.txt
cd "$(dirname "$0")/.."
N=${N:-30}
: > out/crash-hunt.txt
for t in ${TESTS:-fork getppid sieve memcpy matmul}; do
  scripts/down.sh >/dev/null 2>&1; sleep 2
  scripts/up.sh >/dev/null 2>&1 || { echo "$t: VM did not come up" >> out/crash-hunt.txt; continue; }
  s=$(date +%s); i=0; crashed=no
  while [ $i -lt $N ]; do
    i=$((i+1))
    case $t in
      *-huge) cmd="echo 600 > /proc/sys/vm/nr_hugepages; BENCH_HUGE=1 /data/tools/bench-linux ${t%-huge}" ;;
      *) cmd="/data/tools/bench-linux $t" ;;
    esac
    scripts/hdc.sh shell "$cmd" >> out/crash-hunt-$t.log 2>&1
    if grep -aq 'vm stopped' out/console.log; then crashed="yes, run $i"; break; fi
  done
  echo "$t: $i runs, $(( $(date +%s)-s ))s, crashed: $crashed" | tee -a out/crash-hunt.txt
done
scripts/down.sh >/dev/null 2>&1
