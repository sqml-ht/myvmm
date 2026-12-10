#!/usr/bin/env bash
# Creates a blank disk image.  usage: mkdisk.sh [image] [sectors] [--force]
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p images
IMG="${1:-images/disk.img}"
SECTORS="${2:-2048}"                       # 2048 sectors = 1 MiB
if [ -e "$IMG" ] && [ "${3:-}" != "--force" ]; then
    echo "$IMG already exists (add --force as 3rd argument to recreate it)"
    exit 0
fi
dd if=/dev/zero of="$IMG" bs=512 count="$SECTORS" status=none
echo "Created $IMG ($SECTORS sectors)"
