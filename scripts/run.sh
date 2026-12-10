#!/usr/bin/env bash
# Builds everything and starts the VM. Extra arguments go to the VMM, e.g.
#   ./run.sh --mem 64
# Quit with Ctrl-] or the guest's 'halt' command. Statistics print on exit.
set -euo pipefail
cd "$(dirname "$0")/.."
./scripts/build.sh
./scripts/mkdisk.sh
exec ./build/vmm --disk images/disk.img --guest build/guest.bin "$@"
