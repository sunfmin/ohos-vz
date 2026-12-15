#!/bin/sh
# Build ohvz and sign it with the virtualization entitlement (ad-hoc).
set -eu
cd "$(dirname "$0")/.."
swift build -c release 2>&1 | grep -vE '^\[|^Building|^Compiling|^Write' || true
codesign -f -s - --entitlements ohvz.entitlements .build/release/ohvz
echo .build/release/ohvz
