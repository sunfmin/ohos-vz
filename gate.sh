#!/usr/bin/env bash
# Root fast gate for ohos-vz: orchestrates repo-wide fits, root launcher build,
# offline guest tests, and the existing Mac/gate.sh without duplicating Mac checks.
set -euo pipefail
cd "$(dirname "$0")"

docfit check
slimfit check
swift build
./Mac/Tests/Guest/run.sh
./Mac/gate.sh
