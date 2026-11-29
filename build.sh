#!/usr/bin/env bash
# One-command release build for Linux / macOS.
set -euo pipefail
cd "$(dirname "$0")"
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release --parallel
if [ -d build/Refract.app ]; then BIN=build/Refract.app; elif [ -f build/refract ]; then BIN=build/refract; else BIN=build/Release/refract; fi
echo
echo "Built: $(pwd)/$BIN"
