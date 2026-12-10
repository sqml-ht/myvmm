#!/usr/bin/env bash
# Builds everything and starts the VM.  Quit with Ctrl-] or the 'halt' command.
set -euo pipefail
cd "$(dirname "$0")/.."
./scripts/build.sh
./scripts/mkdisk.sh
exec ./build/vmm --disk images/disk.img build/guest.bin
