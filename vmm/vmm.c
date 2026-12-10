// KVM VMM, Day 2: boots a guest directly into 64-bit long mode and
// emulates a minimal 16550-style serial port at 0x3F8.
#include <errno.h>
#include <fcntl.h>
#include <linux/kvm.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

// ---- guest physical memory layout -------------------------------------
#define MEM_SIZE    (4u << 20)   // 4 MiB RAM (guest linker.ld stack_top matches)
#define GDT_ADDR    0x0500
#define PML4_ADDR   0x2000
#define PDPT_ADDR   0x3000
#define PD_ADDR     0x4000
#define GUEST_LOAD  0x10000
#define STACK_TOP   MEM_SIZE

// ---- x86 control register / MSR bits ----------------------------------
#define CR0_PE (1u << 0)   // protected mode enable
#define CR0_MP (1u << 1)
#define CR0_ET (1u << 4)
#define CR0_NE (1u << 5)
#define CR0_WP (1u << 16)
#define CR0_AM (1u << 18)
#define CR0_PG (1u << 31)  // paging enable
#define CR4_PAE (1u << 5)  // physical address extension (required for long mode)
#define EFER_LME (1u << 8) // long mode enable
#define EFER_LMA (1u << 10)// long mode active

// ---- page table entry bits --------------------------------------------
#define PTE_P  (1ull << 0)
#define PTE_RW (1ull << 1)
#define PTE_PS (1ull << 7) // 2 MiB page (in a PD entry)

// ---- serial port -------------------------------------------------------
#define SERIAL_BASE 0x3f8
#define SERIAL_LSR  (SERIAL_BASE + 5)

static void die(const char *msg) { perror(msg); exit(1); }

// Tell the vCPU which CPU features it has. We simply pass through what the
// host KVM supports.
static void setup_cpuid(int kvm, int vcpu) {
    int n = 256;
    struct kvm_cpuid2 *c = calloc(1, sizeof(*c) + n * sizeof(struct kvm_cpuid_entry2));
    if (!c) die("calloc");
    c->nent = n;
    if (ioctl(kvm, KVM_GET_SUPPORTED_CPUID, c) < 0) die("KVM_GET_SUPPORTED_CPUID");
    if (ioctl(vcpu, KVM_SET_CPUID2, c) < 0) die("KVM_SET_CPUID2");
    free(c);
}

// Build GDT + page tables in guest RAM and put the vCPU straight into
// 64-bit long mode (skipping the real -> protected -> long dance).
static void setup_long_mode(int vcpu, uint8_t *mem) {
    // GDT: null, 64-bit code (0x08), data (0x10)
    uint64_t *gdt = (uint64_t *)(mem + GDT_ADDR);
    gdt[0] = 0;
    gdt[1] = 0x00AF9A000000FFFFull;  // code: present, ring0, exec/read, L=1
    gdt[2] = 0x00CF92000000FFFFull;  // data: present, ring0, read/write

    // Page tables: identity-map all of guest RAM using 2 MiB pages.
    //   PML4[0] -> PDPT[0] -> PD[0..n]  (virtual address == physical address)
    uint64_t *pml4 = (uint64_t *)(mem + PML4_ADDR);
    uint64_t *pdpt = (uint64_t *)(mem + PDPT_ADDR);
    uint64_t *pd   = (uint64_t *)(mem + PD_ADDR);
    pml4[0] = PDPT_ADDR | PTE_P | PTE_RW;
    pdpt[0] = PD_ADDR   | PTE_P | PTE_RW;
    for (uint64_t i = 0; i < MEM_SIZE / (2u << 20); i++)
        pd[i] = (i << 21) | PTE_P | PTE_RW | PTE_PS;

    struct kvm_sregs sregs;
    if (ioctl(vcpu, KVM_GET_SREGS, &sregs) < 0) die("KVM_GET_SREGS");

    struct kvm_segment code = {
        .base = 0, .limit = 0xffffffff, .selector = 0x08,
        .type = 11, .present = 1, .dpl = 0, .db = 0, .s = 1, .l = 1, .g = 1,
    };
    struct kvm_segment data = {
        .base = 0, .limit = 0xffffffff, .selector = 0x10,
        .type = 3, .present = 1, .dpl = 0, .db = 1, .s = 1, .l = 0, .g = 1,
    };
    sregs.cs = code;
    sregs.ds = sregs.es = sregs.fs = sregs.gs = sregs.ss = data;
    sregs.gdt.base = GDT_ADDR;
    sregs.gdt.limit = 3 * 8 - 1;

    sregs.cr3  = PML4_ADDR;
    sregs.cr4  = CR4_PAE;
    sregs.cr0  = CR0_PE | CR0_MP | CR0_ET | CR0_NE | CR0_WP | CR0_AM | CR0_PG;
    sregs.efer = EFER_LME | EFER_LMA;
    if (ioctl(vcpu, KVM_SET_SREGS, &sregs) < 0) die("KVM_SET_SREGS");

    struct kvm_regs regs;
    memset(&regs, 0, sizeof(regs));
    regs.rip = GUEST_LOAD;
    regs.rsp = STACK_TOP;
    regs.rflags = 0x2;
    if (ioctl(vcpu, KVM_SET_REGS, &regs) < 0) die("KVM_SET_REGS");
}

// Serial port emulation. Returns the byte the guest reads for IN.
static uint8_t serial_in(uint16_t port) {
    if (port == SERIAL_LSR) return 0x60;  // THR empty + transmitter idle
    return 0;
}
static void serial_out(uint16_t port, uint8_t v) {
    if (port == SERIAL_BASE) { putchar(v); fflush(stdout); }
    // other registers (baud rate, IER, ...) are accepted and ignored
}

static void handle_io(struct kvm_run *run) {
    uint8_t *data = (uint8_t *)run + run->io.data_offset;
    uint16_t port = run->io.port;
    int in_serial = port >= SERIAL_BASE && port < SERIAL_BASE + 8;

    for (uint32_t i = 0; i < run->io.count; i++, data += run->io.size) {
        if (!in_serial) {
            fprintf(stderr, "[vmm] unhandled I/O port 0x%x\n", port);
            if (run->io.direction == KVM_EXIT_IO_IN) memset(data, 0xff, run->io.size);
            continue;
        }
        if (run->io.direction == KVM_EXIT_IO_OUT) {
            serial_out(port, data[0]);
        } else {
            memset(data, 0, run->io.size);
            data[0] = serial_in(port);
        }
    }
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: %s <guest.bin>\n", argv[0]); return 1; }

    int kvm = open("/dev/kvm", O_RDWR | O_CLOEXEC);
    if (kvm < 0) die("open /dev/kvm");
    if (ioctl(kvm, KVM_GET_API_VERSION, 0) != 12) { fprintf(stderr, "bad KVM API\n"); return 1; }

    int vm = ioctl(kvm, KVM_CREATE_VM, 0);
    if (vm < 0) die("KVM_CREATE_VM");

    uint8_t *mem = mmap(NULL, MEM_SIZE, PROT_READ | PROT_WRITE,
                        MAP_SHARED | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (mem == MAP_FAILED) die("mmap guest memory");
    struct kvm_userspace_memory_region region = {
        .slot = 0, .guest_phys_addr = 0, .memory_size = MEM_SIZE,
        .userspace_addr = (uintptr_t)mem,
    };
    if (ioctl(vm, KVM_SET_USER_MEMORY_REGION, &region) < 0) die("KVM_SET_USER_MEMORY_REGION");

    FILE *f = fopen(argv[1], "rb");
    if (!f) die("open guest binary");
    size_t n = fread(mem + GUEST_LOAD, 1, MEM_SIZE - GUEST_LOAD, f);
    fclose(f);
    if (n == 0) { fprintf(stderr, "guest binary is empty\n"); return 1; }

    int vcpu = ioctl(vm, KVM_CREATE_VCPU, 0);
    if (vcpu < 0) die("KVM_CREATE_VCPU");
    int run_size = ioctl(kvm, KVM_GET_VCPU_MMAP_SIZE, 0);
    struct kvm_run *run = mmap(NULL, run_size, PROT_READ | PROT_WRITE, MAP_SHARED, vcpu, 0);
    if (run == MAP_FAILED) die("mmap kvm_run");

    setup_cpuid(kvm, vcpu);
    setup_long_mode(vcpu, mem);

    for (;;) {
        if (ioctl(vcpu, KVM_RUN, 0) < 0) {
            if (errno == EINTR) continue;
            die("KVM_RUN");
        }
        switch (run->exit_reason) {
        case KVM_EXIT_HLT:
            printf("[vmm] guest halted cleanly\n");
            return 0;
        case KVM_EXIT_IO:
            handle_io(run);
            break;
        case KVM_EXIT_FAIL_ENTRY:
            fprintf(stderr, "[vmm] entry failed, reason 0x%llx\n",
                    (unsigned long long)run->fail_entry.hardware_entry_failure_reason);
            return 1;
        case KVM_EXIT_INTERNAL_ERROR:
            fprintf(stderr, "[vmm] internal error, suberror %u\n", run->internal.suberror);
            return 1;
        case KVM_EXIT_SHUTDOWN:
            fprintf(stderr, "[vmm] guest shutdown (triple fault?)\n");
            return 1;
        default:
            fprintf(stderr, "[vmm] unhandled exit reason %d\n", run->exit_reason);
            return 1;
        }
    }
}
