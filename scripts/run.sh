#!/usr/bin/env bash
# Runs the 64-bit C guest inside the VMM
set -euo pipefail
cd "$(dirname "$0")/.."
./scripts/build.sh
./build/vmm build/guest.bin
