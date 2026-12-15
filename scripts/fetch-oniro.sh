#!/bin/sh
# Download the prebuilt OpenHarmony 7.0 arm64 emulator images from Eclipse Oniro
# (Apache-2.0) into build/oniro/img.
set -eu
cd "$(dirname "$0")/.."
TAG=${ONIRO_TAG:-v7.0.5}
mkdir -p build/oniro && cd build/oniro
gh release download "$TAG" -R eclipse-oniro4openharmony/device_board_oniro -p oniro_emulator_arm64.zip --clobber
rm -rf img && mkdir img && unzip -q oniro_emulator_arm64.zip -d img
ls -l img/images
