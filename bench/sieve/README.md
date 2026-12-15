# Sieve on the OpenHarmony guest

Each program counts the 1,270,607 primes below 20,000,000 with a byte per
integer. The timed region allocates and fills the array, marks multiples
starting at p², and sums the flags from index 2. All versions print the count
and the elapsed time in integer milliseconds.

Run from the checkout on macOS after starting the VM and connecting hdc.

```sh
bench/sieve/compare.sh "$OHOS_SDK" /data/tools/zig /data/tools/moon
```

The first argument is the OpenHarmony SDK directory containing `ets` and
`native`. The last two arguments name executables already installed on the
guest. The run used the following tools.

- Node and DevEco Studio's OpenHarmony SDK 26.0.0.105 on the Mac. The SDK
  parses the ETS source, runs the ArkTS 1.1 linter and emits JavaScript.
  `es2abc` produces one ABC file for all three Ark runs.
- OpenHarmony 7.0.0.39 on arm64. The guest has the Ark runtime and
  `ark_aot_compiler`. The small standalone launcher uses private platform
  ABI. The host verifies both shared library hashes before building it.
  A different image requires checking the ABI again.
- Zig 0.16.0 in the guest, targeting aarch64-linux-musl with ReleaseFast.
- MoonBit 1.0.0-rc2+ca74ebe6d in the guest. The Linux arm64 compiler uses
  a private glibc loader. Configure its matching core library with
  `moon -C "$MOON_HOME/lib/core" bundle --target native --warn-list -a`.
  For native release builds the guest's cc and ar wrappers invoke
  `zig cc -target aarch64-linux-musl -static` and `zig ar`. Moon supplies
  the C optimization flag (-O2).

The script builds in a fresh guest directory, then pins the runner to vCPU 2.
It warms each variant once and measures ten interleaved rounds with fresh
processes, balancing run position and predecessor. The driver rejects an
incorrect count, a nonpositive time or an unsuccessful exit. Raw samples go
to `out/sieve/runs.txt`. Compiler and profiler time is excluded.

| Label | Code executed |
| --- | --- |
| abc | Ark bytecode without explicitly loading AOT |
| aot | Ark AOT using LiteCG without profile data |
| pgo | Ark AOT using LiteCG and a profile trained on the same sieve |
| zig | Native Zig executable |
| moon | Native MoonBit executable via its C backend |

`computation_ms` is measured inside each program using wall time.
`process_ms` uses a monotonic clock from immediately before fork through
wait4, including startup, output and shutdown. `cpu_ms` is user plus system
CPU time from wait4. Treat overlapping ranges with care. The workload
touches a 20 MB array and the VM uses 4 KiB pages. The [memory
measurements](../../README.md#memory-speed-4k-guest-pages-on-a-16k-host)
show how much page size can affect this workload.

The [recorded run](results-2026-12-15.txt) adds a second block of ten
rounds in fixed order to the balanced block, using the very same binaries.
The host was busy. The ordering of Zig, MoonBit and profiled Ark varied
between blocks. A separate guest hiperf sample of Zig attributed 59 of
65 user CPU samples to the inlined main function and six to memset.
