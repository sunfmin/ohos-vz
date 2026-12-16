#!/bin/bash
# Run after gate.sh on a Mac with an audio output device.
set -euo pipefail
cd "$(dirname "$0")/../.."
products=.build/gate/macOS/Build/Products/Debug
swiftc -swift-version 6 -D DEBUG -parse-as-library -I "$products" "$products/OpenHarmonyKit.o" \
    Apps/macOS/SpeakerPort.swift Tests/Audio/Replay.swift -o .build/audio-replay
exec .build/audio-replay
