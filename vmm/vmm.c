// KVM VMM, Day 5: live dashboard with memory heatmap (dirty page tracking).
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <linux/kvm.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include "dashboard.h"
#include "stats.h"
#include "vmm.h"

// ---- guest physical memory layout -------------------------------------
#define GDT_ADDR    0x0500
#define PML4_ADDR   0x2000
#define PDPT_ADDR   0x3000
#define PD_ADDR     0x4000
#define GUEST_LOAD  0x10000

// ---- platform info ports (read-only, for the guest) ---------------------
#define PLAT_MEM_MIB 0x620       // guest RAM size in MiB
#define PLAT_EXITS   0x624       // number of VM exits so far (low 32 bits)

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

static void die(const char *msg) { dashboard_stop(); perror(msg); exit(1); }

// Tell the vCPU which CPU features it has: pass through what the host supports.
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
// 64-bit long mode. The stack starts at the very top of guest RAM.
static void setup_long_mode(int vcpu, uint8_t *mem, uint64_t mem_size) {
    uint64_t *gdt = (uint64_t *)(mem + GDT_ADDR);
    gdt[0] = 0;
    gdt[1] = 0x00AF9A000000FFFFull;  // code: present, ring0, exec/read, L=1
    gdt[2] = 0x00CF92000000FFFFull;  // data: present, ring0, read/write

    // Identity-map all of guest RAM with 2 MiB pages (max 512 entries = 1 GiB).
    uint64_t *pml4 = (uint64_t *)(mem + PML4_ADDR);
    uint64_t *pdpt = (uint64_t *)(mem + PDPT_ADDR);
    uint64_t *pd   = (uint64_t *)(mem + PD_ADDR);
    pml4[0] = PDPT_ADDR | PTE_P | PTE_RW;
    pdpt[0] = PD_ADDR   | PTE_P | PTE_RW;
    for (uint64_t i = 0; i < (mem_size + (2u << 20) - 1) / (2u << 20); i++)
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
    regs.rsp = mem_size;             // stack grows down from the top of RAM
    regs.rflags = 0x2;
    if (ioctl(vcpu, KVM_SET_REGS, &regs) < 0) die("KVM_SET_REGS");
}

// A tiny read-only "platform" device so the guest can learn about its machine.
static int platform_pio(uint16_t port, int is_write, uint32_t *val) {
    if (port != PLAT_MEM_MIB && port != PLAT_EXITS) return 0;
    if (!is_write)
        *val = port == PLAT_MEM_MIB ? (uint32_t)g_stats.mem_mib
                                    : (uint32_t)STAT_GET(exits_total);
    return 1;
}

// Dispatch one port-I/O exit to the device models.
static void handle_io(struct kvm_run *run, uint8_t *mem, uint64_t mem_size) {
    uint8_t *data = (uint8_t *)run + run->io.data_offset;
    uint16_t port = run->io.port;
    int is_write = (run->io.direction == KVM_EXIT_IO_OUT);
    uint32_t sz = run->io.size < 4 ? run->io.size : 4;

    if (is_write) STAT_INC(port_out[port]); else STAT_INC(port_in[port]);

    for (uint32_t i = 0; i < run->io.count; i++, data += run->io.size) {
        uint32_t val = 0;
        if (is_write) memcpy(&val, data, sz);

        int handled = serial_pio(port, is_write, &val) ||
                      disk_pio(port, is_write, &val, mem, mem_size) ||
                      platform_pio(port, is_write, &val);
        if (!handled) {
            STAT_INC(unhandled_io);
            if (!dashboard_active())      // (the dashboard shows this counter instead)
                fprintf(stderr, "[vmm] unhandled %s port 0x%x\n",
                        is_write ? "write to" : "read from", port);
            val = 0xffffffff;
        }
        if (!is_write) {
            memset(data, 0, run->io.size);
            memcpy(data, &val, sz);
        }
    }
}

// Called by the dashboard to fetch-and-clear the "pages the guest wrote" bitmap.
static int get_dirty_log(void *ctx, uint64_t *bitmap, size_t nwords) {
    (void)nwords;
    struct kvm_dirty_log log;
    memset(&log, 0, sizeof log);
    log.slot = 0;
    log.dirty_bitmap = bitmap;
    return ioctl((int)(intptr_t)ctx, KVM_GET_DIRTY_LOG, &log);
}

static void usage(FILE *o, const char *prog) {
    fprintf(o,
        "usage: %s [options] [guest.bin]\n"
        "\n"
        "options:\n"
        "  -g, --guest FILE       guest binary to run (or give it as the last argument)\n"
        "  -d, --disk FILE        disk image for the virtual disk (see scripts/mkdisk.sh)\n"
        "  -m, --mem MiB          guest RAM size, %d..%d (default %d)\n"
        "      --dashboard        live ncurses dashboard: console, stats, memory heatmap\n"
        "      --no-stats         do not print the statistics report on exit\n"
        "      --stats-json FILE  also write the statistics as JSON\n"
        "  -h, --help             show this help\n"
        "\n"
        "Press Ctrl-] to quit the VM from the keyboard.\n",
        prog, MIN_MEM_MIB, MAX_MEM_MIB, DEFAULT_MEM_MIB);
}

int main(int argc, char **argv) {
    const char *disk_path = NULL, *guest_path = NULL, *json_path = NULL;
    unsigned long mem_mib = DEFAULT_MEM_MIB;
    int print_stats = 1, dashboard = 0;

    static const struct option opts[] = {
        {"guest", required_argument, 0, 'g'}, {"disk", required_argument, 0, 'd'},
        {"mem", required_argument, 0, 'm'},   {"dashboard", no_argument, 0, 'D'},
        {"no-stats", no_argument, 0, 'q'},    {"stats-json", required_argument, 0, 'j'},
        {"help", no_argument, 0, 'h'},        {0, 0, 0, 0},
    };
    int c;
    while ((c = getopt_long(argc, argv, "g:d:m:h", opts, NULL)) != -1) {
        switch (c) {
        case 'g': guest_path = optarg; break;
        case 'd': disk_path = optarg; break;
        case 'm': {
            char *end;
            errno = 0;
            mem_mib = strtoul(optarg, &end, 10);
            if (errno || *end || !*optarg || mem_mib < MIN_MEM_MIB || mem_mib > MAX_MEM_MIB) {
                fprintf(stderr, "error: --mem must be a number between %d and %d (MiB)\n",
                        MIN_MEM_MIB, MAX_MEM_MIB);
                return 2;
            }
            break;
        }
        case 'D': dashboard = 1; break;
        case 'q': print_stats = 0; break;
        case 'j': json_path = optarg; break;
        case 'h': usage(stdout, argv[0]); return 0;
        default:  usage(stderr, argv[0]); return 2;
        }
    }
    if (!guest_path && optind < argc) guest_path = argv[optind];
    if (!guest_path) {
        fprintf(stderr, "error: no guest binary given\n\n");
        usage(stderr, argv[0]);
        return 2;
    }
    if (access(guest_path, R_OK) != 0) {
        fprintf(stderr, "error: cannot read guest '%s': %s\n", guest_path, strerror(errno));
        return 1;
    }
    if (disk_path && disk_open(disk_path) < 0) {
        fprintf(stderr, "error: cannot open disk image '%s' (run scripts/mkdisk.sh)\n", disk_path);
        return 1;
    }
    if (dashboard && (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO))) {
        fprintf(stderr, "error: --dashboard needs an interactive terminal (stdin and stdout must be a TTY)\n");
        return 1;
    }

    uint64_t mem_size = (uint64_t)mem_mib << 20;

    // ---- KVM setup ----
    int kvm = open("/dev/kvm", O_RDWR | O_CLOEXEC);
    if (kvm < 0) die("open /dev/kvm");
    if (ioctl(kvm, KVM_GET_API_VERSION, 0) != 12) { fprintf(stderr, "bad KVM API\n"); return 1; }

    int vm = ioctl(kvm, KVM_CREATE_VM, 0);
    if (vm < 0) die("KVM_CREATE_VM");

    uint8_t *mem = mmap(NULL, mem_size, PROT_READ | PROT_WRITE,
                        MAP_SHARED | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (mem == MAP_FAILED) die("mmap guest memory");
    struct kvm_userspace_memory_region region = {
        .slot = 0,
        .flags = dashboard ? KVM_MEM_LOG_DIRTY_PAGES : 0,   // dirty tracking feeds the heatmap
        .guest_phys_addr = 0, .memory_size = mem_size,
        .userspace_addr = (uintptr_t)mem,
    };
    if (ioctl(vm, KVM_SET_USER_MEMORY_REGION, &region) < 0) die("KVM_SET_USER_MEMORY_REGION");

    FILE *f = fopen(guest_path, "rb");
    if (!f) die("open guest binary");
    size_t n = fread(mem + GUEST_LOAD, 1, mem_size - GUEST_LOAD, f);
    fclose(f);
    if (n == 0) { fprintf(stderr, "error: guest binary is empty\n"); return 1; }

    int vcpu = ioctl(vm, KVM_CREATE_VCPU, 0);
    if (vcpu < 0) die("KVM_CREATE_VCPU");
    int run_size = ioctl(kvm, KVM_GET_VCPU_MMAP_SIZE, 0);
    struct kvm_run *run = mmap(NULL, run_size, PROT_READ | PROT_WRITE, MAP_SHARED, vcpu, 0);
    if (run == MAP_FAILED) die("mmap kvm_run");

    // atexit handlers run in reverse order: the terminal is restored first
    // (registered in serial_init), then the statistics are printed.
    stats_configure(print_stats, json_path);
    atexit(stats_report);
    if (dashboard) serial_enable_dashboard(); else serial_init();
    setup_cpuid(kvm, vcpu);
    setup_long_mode(vcpu, mem, mem_size);

    // ---- the run loop ----
    stats_start(mem_mib);
    if (dashboard) {
        struct dash_config dc = {
            .mem_size = mem_size, .get_dirty = get_dirty_log, .ctx = (void *)(intptr_t)vm,
            .guest_name = guest_path, .disk_name = disk_path,
        };
        if (dashboard_start(&dc) != 0) { fprintf(stderr, "error: cannot start the dashboard\n"); return 1; }
    }
    for (;;) {
        if (g_quit_requested) {
            dashboard_stop();
            printf("[vmm] quit requested\n");
            return 0;
        }
        uint64_t t0 = now_ns();
        int rc = ioctl(vcpu, KVM_RUN, 0);
        uint64_t t1 = now_ns();
        if (rc < 0 && errno != EINTR) die("KVM_RUN");
        stats_record_exit(rc < 0 ? KVM_EXIT_INTR : (int)run->exit_reason, t1 - t0);
        if (rc < 0) continue;            // interrupted by a signal: re-check g_quit_requested

        switch (run->exit_reason) {
        case KVM_EXIT_HLT:
            dashboard_wait_for_key(" Guest halted. Press any key to leave the dashboard (statistics follow).");
            dashboard_stop();
            printf("[vmm] guest halted cleanly\n");
            return 0;
        case KVM_EXIT_IO:
            handle_io(run, mem, mem_size);
            break;
        case KVM_EXIT_FAIL_ENTRY:
            dashboard_stop();
            fprintf(stderr, "[vmm] entry failed, reason 0x%llx\n",
                    (unsigned long long)run->fail_entry.hardware_entry_failure_reason);
            return 1;
        case KVM_EXIT_INTERNAL_ERROR:
            dashboard_stop();
            fprintf(stderr, "[vmm] internal error, suberror %u\n", run->internal.suberror);
            return 1;
        case KVM_EXIT_SHUTDOWN:
            dashboard_stop();
            fprintf(stderr, "[vmm] guest shutdown (triple fault?)\n");
            return 1;
        default:
            dashboard_stop();
            fprintf(stderr, "[vmm] unhandled exit reason %d\n", run->exit_reason);
            return 1;
        }
        STAT_ADD(ns_vmm, now_ns() - t1);
    }
}
