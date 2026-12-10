#!/usr/bin/env bash
# Builds the VMM and the 64-bit C guest into ./build
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p build

# --- VMM (a normal Linux program) ---
gcc -Wall -Wextra -O2 -pthread -o build/vmm vmm/*.c -lncurses

# --- Guest (freestanding: no libc, no SSE, no red zone, no PIE) ---
GFLAGS="-ffreestanding -fno-pic -fno-pie -fno-stack-protector -mno-red-zone \
        -mno-sse -mno-mmx -mno-80387 -mcmodel=small -O2 -Wall -Wextra \
        -fno-tree-loop-distribute-patterns"
gcc $GFLAGS -c guest/start.S -o build/start.o
OBJS=""
for src in guest/*.c; do
    obj="build/guest_$(basename "${src%.c}").o"
    gcc $GFLAGS -c "$src" -o "$obj"
    OBJS="$OBJS $obj"
done
# A flat binary is one RWX blob by design; hide the (harmless) newer-ld warning.
LDFLAGS=""
LD_HELP="$(ld --help 2>&1 || true)"
case "$LD_HELP" in *--no-warn-rwx-segments*) LDFLAGS="--no-warn-rwx-segments" ;; esac
ld $LDFLAGS -nostdlib -static -T guest/linker.ld -o build/guest.elf build/start.o $OBJS
objcopy -O binary build/guest.elf build/guest.bin

echo "Build OK -> build/vmm, build/guest.bin ($(stat -c %s build/guest.bin) bytes)"
