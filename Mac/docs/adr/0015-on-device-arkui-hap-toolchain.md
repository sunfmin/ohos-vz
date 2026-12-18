# Build, test, sign, install, and roll back standalone ArkUI HAPs on device

Official OpenHarmony Linux SDK prebuilts ship x86_64 host binaries, so Mac-side Hvigor builds and `hdc install` cannot prove ARM64 on-device ArkUI self-hosting.

## Decision

- Package an optional read-only ARM64 runtime (`Mac/Guest/devspace/prepare_ohsdk.py`) at `/data/dev/runtime/ohsdk`, mounted read-only at `/opt/ohsdk` inside `ohdev-enter` (`uid 50001..59999`), combining pinned Alpine aarch64 Node.js (v26.15.0) + OpenJDK 17 (17.0.21.1), Hvigor 6.26.8 (linux-arm64-musl oxc-resolver), API 26 ArkTS SDK jars, and static aarch64-linux-musl restool, es2abc, and syscap_tool built from Apache-2.0 OpenHarmony 7.0 sources.
- Ship an owned-source standalone ArkUI Stage-model test app (com.sunfmin.ohoslab in `Mac/Guest/devspace/native-arkui/`) with `node --test` unit tests, private storage persistence, and `/app/preview/controls.json` plus `/app/scene.json` metadata.
- Enforce manifest, signature, signer SHA-256 continuity, preinstall, protected-bundle (desktop, ghostty, preview, agent), and single-tile rules in C11 (`Mac/Guest/devspace/hap_policy.h`, `Mac/Guest/devspace/ohhap-ctl.c`, tested by `Mac/Tests/Guest/hap_policy_test.c`), driving native `bm`/`aa` via `Mac/Guest/devspace/ohhap` and `Mac/Guest/devspace/ohapp` (`kind=hap`) without loosening BMS checks or permissions.

## Considered Options

- **Mac precompile + `hdc install`**: breaks when Mac build or HDC install proxy is disabled.
- **Disable BMS signature checks**: violates platform security boundaries.
- **Target desktop directly first**: risks stranding the launcher before rollback is proven.

## Limits and Measurements

Measured via `factorium worker exclusive` on Apple Silicon with isolated APFS clones of Oniro 7.0 ARM64 (Linux 6.6.101 aarch64, 4 vCPU, 4 GiB RAM; VM, not physical hardware; zero Mac ArkUI builds and zero `hdc install`/`hdc file send`):

- `scripts/verify-native-arkui.py` (108.74s): landscape 1280x800 boot 18.59s, pre-HDC hvc0 doctor/init/test exit 0, build v1.0.1 6s (uid 20010050, 1 tile), on-device UI edit + try v1.0.2 6s, rollback 1s, try+keep 3s, 6 negative/recovery checks (corrupt, unsigned, alternate-signer, protected desktop/ghostty, syntax error, interrupted tx) rejected/recovered with user data intact, portrait 800x1280 reboot 12.23s, clean undo verified.
- `Mac/Tests/Guest/run.sh` (22s): offline C/C++/Zig/Node/Python/sh checks including 6/6 native-arkui tests.
- Gaps: optional ark_aot_compiler, panda_guard, previewer, and C++ NDK clang remain x86_64-only upstream; on Oniro 7.0, hvc0 console has AccessToken=0 so bm/snapshot_display require an hdcd-backed shell AccessToken while build, test, packaging, and signing run completely off-HDC inside ohdev.

## Consequences

`ohhap uninstall-app` and `ohhap uninstall-toolchain` remove the test app, its tile, and `/data/dev/runtime/ohsdk` while preserving user projects and protected apps. Optional upstream ARM64 SDK gaps stay tracked separately.
