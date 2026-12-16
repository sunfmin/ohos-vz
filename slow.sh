#!/usr/bin/env bash
# Root promotion gate (`[gate] slow`): release builds not run by `./gate.sh`.
# Never invokes `./gate.sh`, because factorium runs `fast` before `slow`.
set -euo pipefail
cd "$(dirname "$0")"

./scripts/build-launcher.sh
test -x .build/release/ohvz
entitlements=$(codesign -d --entitlements - --xml .build/release/ohvz 2>&1)
printf '%s\n' "$entitlements" | grep -q 'com.apple.security.virtualization'

(
	cd Mac
	xcodegen generate --quiet
	xcodebuild -quiet -project OpenHarmony.xcodeproj -scheme OpenHarmonyMac \
		-configuration Release -destination 'platform=macOS,arch=arm64' \
		-derivedDataPath .build/slow/macos -clonedSourcePackagesDirPath .build/gate/packages \
		CODE_SIGNING_ALLOWED=NO build
)
