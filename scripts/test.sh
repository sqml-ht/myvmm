#!/usr/bin/env bash
# Automated test: boots the guest, feeds it commands through stdin, checks output.
set -uo pipefail
cd "$(dirname "$0")/.."
./scripts/build.sh >/dev/null || exit 1

IMG="$(mktemp /tmp/vmm-test-XXXXXX.img)"
trap 'rm -f "$IMG"' EXIT
dd if=/dev/zero of="$IMG" bs=512 count=64 status=none

PASS=0; FAIL=0
check() {  # check <name> <expected-substring> <output>
    if grep -qF -- "$2" <<<"$3"; then echo "  [PASS] $1"; PASS=$((PASS+1))
    else echo "  [FAIL] $1 (expected: $2)"; FAIL=$((FAIL+1)); fi
}
vm() { printf "$1" | timeout 20 ./build/vmm --disk "$IMG" build/guest.bin 2>&1; }

OUT=$(vm 'echo hello world\nhalt\n')
check "boots and echoes"        "hello world" "$OUT"
check "halts cleanly"           "guest halted cleanly" "$OUT"

OUT=$(vm 'disk write 5 persistent data\nhalt\n')
check "disk write"              "wrote" "$OUT"

OUT=$(vm 'disk read 5\nhalt\n')        # a brand-new VMM process
check "disk survives restart"   "sector 5: persistent data" "$OUT"

OUT=$(vm 'disk read 9999\nhalt\n')
check "bad sector rejected"     "sector out of range" "$OUT"

OUT=$(vm 'memtest 512\nhalt\n')
check "memtest passes"          "512 pages verified, 0 errors" "$OUT"

OUT=$(vm 'bogus\nhalt\n')
check "unknown command"         "unknown command" "$OUT"

echo "Passed: $PASS  Failed: $FAIL"
[ "$FAIL" -eq 0 ]
