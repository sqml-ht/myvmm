#!/usr/bin/env bash
# Checks KVM support/permissions and installs dependencies.
set -u
ok()   { echo "  [ OK ] $1"; }
fail() { echo "  [FAIL] $1"; FAILED=1; }
FAILED=0

echo "== Installing dependencies =="
sudo apt update -qq && sudo apt install -y build-essential nasm gdb git \
    cpu-checker qemu-system-x86 libncurses-dev strace pkg-config

echo "== Checking KVM =="
[ "$(grep -Ec '(vmx|svm)' /proc/cpuinfo)" -gt 0 ] && ok "CPU virtualization flag" || fail "No vmx/svm flag (enable in BIOS)"
lsmod | grep -q '^kvm' && ok "KVM kernel modules loaded" || fail "KVM modules not loaded"
[ -e /dev/kvm ] && ok "/dev/kvm exists" || fail "/dev/kvm missing"
[ -r /dev/kvm ] && [ -w /dev/kvm ] && ok "/dev/kvm access without sudo" || fail "No access (sudo usermod -aG kvm \$USER, then re-login)"
[ -f /usr/include/linux/kvm.h ] && ok "linux/kvm.h header" || fail "kvm.h missing (sudo apt install linux-libc-dev)"

[ "$FAILED" -eq 0 ] && echo "All good." || { echo "Some checks failed."; exit 1; }
