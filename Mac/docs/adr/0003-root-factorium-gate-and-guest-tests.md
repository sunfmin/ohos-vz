# Root Factorium gate orchestrates Mac gate and offline guest tests

Factorium reads `factorium.toml` at the repository root. Instead of keeping the default empty fast gate or duplicating `Mac/gate.sh` in a second script, the root `./gate.sh` orchestrates repo-wide checks and invokes `./Mac/gate.sh` unchanged as the single Mac entry point.

## Decision

- `./gate.sh` (`[gate] fast`) runs `docfit check`, `slimfit check`, `swift build` for the root `ohvz` launcher, `./Mac/Tests/Guest/run.sh` for offline guest checks, and `./Mac/gate.sh`.
- `./slow.sh` (`[gate] slow`) runs only release builds not covered by `./gate.sh`: `./scripts/build-launcher.sh` with virtualization entitlement verification and a macOS Release build of `OpenHarmonyMac`.
- `Mac/truefit.toml` remains the single truefit configuration and `Mac/Tests/Render/macOS/DesktopScreenRenderTests.swift` remains the single render source; root `lightbox.flows.json` and `lightbox.excuses.json` declare flows over those outputs without re-running renders.
- `slimfit.toml` covers `Mac/Packages/OpenHarmonyKit` (`preset = "swift"`) with `mutants_target = "origin/main"`. C, C++, ArkTS, shell scripts, and standalone Python scripts without a project manifest have no slimfit preset here and are checked by `./Mac/Tests/Guest/run.sh`.
- Private VM images, signing accounts, physical devices, network downloads, and `[cut]` release automation are excluded from normal landings.

## Considered Options

- **Keep the default empty fast gate**: fast to configure, but lets changes land without running `Mac/gate.sh`, root launcher builds, or guest checks.
- **Copy Mac checks into root `gate.sh`**: creates two drifting standards and breaks `Mac/gate.sh` as the standalone Mac entry point.

## Limits and Measurements

Measured on Apple Silicon (14 cores) through `factorium worker exclusive`:

- `factorium worker exclusive -- /usr/bin/time -p slimfit init`: 9.28s cold at load 28 (`0.023s` test CPU across 23 `OpenHarmonyKit` tests).
- `factorium worker exclusive -- /usr/bin/time -p ./gate.sh`: 35.75s cold at load 31, covering `docfit check`, `slimfit check`, `swift build`, `./Mac/Tests/Guest/run.sh`, and `./Mac/gate.sh`.
- `factorium worker exclusive -- /usr/bin/time -p ./slow.sh`: 13.86s cold at load 25, covering `./scripts/build-launcher.sh` and the macOS Release build of `OpenHarmonyMac`.
- Bounds: `fast_limit = 600` and `slow_limit = 1200` (below `hold_bound = 1800`) leave ample margin for cold caches under host load.

## Consequences

Subsequent guest features extend `Mac/Tests/Guest/run.sh`. Reverting removes root `gate.sh`, `slow.sh`, `factorium.toml`, `slimfit.toml`, `docfit.toml`, `lightbox.flows.json`, `lightbox.excuses.json`, and `Mac/Tests/Guest/`, leaving `Mac/gate.sh` and its tests intact.
