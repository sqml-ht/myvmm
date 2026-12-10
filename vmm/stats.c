// Statistics collection and reporting.
#include "stats.h"
#include <linux/kvm.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

struct vm_stats g_stats;

static int started, reported;
static int print_enabled = 1;
static const char *json_path;

uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

void stats_configure(int print_report, const char *path) {
    print_enabled = print_report;
    json_path = path;
}

void stats_start(uint64_t mem_mib) {
    g_stats.mem_mib = mem_mib;
    g_stats.start_ns = now_ns();
    g_stats.win_start_ns = g_stats.start_ns;
    started = 1;
}

// Called after every KVM_RUN returns (i.e. on every VM exit).
void stats_record_exit(int reason, uint64_t ns_in_guest) {
    STAT_INC(exits_total);
    STAT_INC(exits_by_reason[(unsigned)reason < MAX_EXIT_REASONS ? reason : 0]);
    STAT_ADD(ns_guest, ns_in_guest);

    // exits-per-second, measured over 1 second windows
    uint64_t now = now_ns();
    g_stats.win_count++;
    uint64_t dt = now - g_stats.win_start_ns;
    if (dt >= 1000000000ull) {
        uint64_t rate = g_stats.win_count * 1000000000ull / dt;
        __atomic_store_n(&g_stats.cur_rate, rate, __ATOMIC_RELAXED);
        if (rate > g_stats.peak_rate) g_stats.peak_rate = rate;
        g_stats.win_start_ns = now;
        g_stats.win_count = 0;
    }
}

static const char *reason_name(int r) {
    switch (r) {
    case KVM_EXIT_UNKNOWN:         return "UNKNOWN";
    case KVM_EXIT_EXCEPTION:       return "EXCEPTION";
    case KVM_EXIT_IO:              return "IO";
    case KVM_EXIT_HYPERCALL:       return "HYPERCALL";
    case KVM_EXIT_DEBUG:           return "DEBUG";
    case KVM_EXIT_HLT:             return "HLT";
    case KVM_EXIT_MMIO:            return "MMIO";
    case KVM_EXIT_IRQ_WINDOW_OPEN: return "IRQ_WINDOW_OPEN";
    case KVM_EXIT_SHUTDOWN:        return "SHUTDOWN";
    case KVM_EXIT_FAIL_ENTRY:      return "FAIL_ENTRY";
    case KVM_EXIT_INTR:            return "INTR";
    case KVM_EXIT_NMI:             return "NMI";
    case KVM_EXIT_INTERNAL_ERROR:  return "INTERNAL_ERROR";
    case KVM_EXIT_SYSTEM_EVENT:    return "SYSTEM_EVENT";
    default:                       return NULL;
    }
}

const char *stats_port_name(unsigned p) {
    switch (p) {
    case 0x3f8: return "serial data";
    case 0x3fd: return "serial line status";
    case 0x600: return "disk: sector register";
    case 0x604: return "disk: buffer address";
    case 0x608: return "disk: command";
    case 0x60c: return "disk: status";
    case 0x610: return "disk: capacity";
    case 0x620: return "platform: RAM size";
    case 0x624: return "platform: exit counter";
    }
    if (p >= 0x3f8 && p < 0x400) return "serial (other register)";
    return "unknown device";
}

const char *stats_reason_name(int r, char *buf, size_t n) {
    const char *name = reason_name(r);
    if (name) return name;
    snprintf(buf, n, "reason_%d", r);
    return buf;
}

struct port_row { unsigned port; uint64_t in, out; };
static int cmp_rows(const void *a, const void *b) {
    const struct port_row *x = a, *y = b;
    uint64_t tx = x->in + x->out, ty = y->in + y->out;
    return (tx < ty) - (tx > ty);                 // descending
}

#define U(x) ((unsigned long long)(x))

static void write_json(const char *path, double secs) {
    FILE *f = fopen(path, "w");
    if (!f) { perror("stats json"); return; }
    fprintf(f, "{\n");
    fprintf(f, "  \"mem_mib\": %llu,\n", U(g_stats.mem_mib));
    fprintf(f, "  \"runtime_ms\": %llu,\n", U(secs * 1000));
    fprintf(f, "  \"exits_total\": %llu,\n", U(g_stats.exits_total));
    fprintf(f, "  \"exits_by_reason\": {");
    int first = 1;
    for (int r = 0; r < MAX_EXIT_REASONS; r++) {
        if (!g_stats.exits_by_reason[r]) continue;
        const char *n = reason_name(r);
        char buf[24];
        if (!n) { snprintf(buf, sizeof buf, "reason_%d", r); n = buf; }
        fprintf(f, "%s\"%s\": %llu", first ? "" : ", ", n, U(g_stats.exits_by_reason[r]));
        first = 0;
    }
    fprintf(f, "},\n");
    fprintf(f, "  \"peak_exits_per_sec\": %llu,\n", U(g_stats.peak_rate));
    fprintf(f, "  \"unhandled_io\": %llu,\n", U(g_stats.unhandled_io));
    fprintf(f, "  \"disk_reads\": %llu,\n", U(g_stats.disk_reads));
    fprintf(f, "  \"disk_writes\": %llu,\n", U(g_stats.disk_writes));
    fprintf(f, "  \"disk_read_bytes\": %llu,\n", U(g_stats.disk_read_bytes));
    fprintf(f, "  \"disk_write_bytes\": %llu,\n", U(g_stats.disk_write_bytes));
    fprintf(f, "  \"disk_errors\": %llu,\n", U(g_stats.disk_errors));
    fprintf(f, "  \"serial_tx_bytes\": %llu,\n", U(g_stats.serial_tx_bytes));
    fprintf(f, "  \"serial_rx_bytes\": %llu\n", U(g_stats.serial_rx_bytes));
    fprintf(f, "}\n");
    fclose(f);
}

// Registered with atexit(): runs on every way the VMM can end.
void stats_report(void) {
    if (!started || reported) return;
    reported = 1;
    g_stats.end_ns = now_ns();
    double secs = (double)(g_stats.end_ns - g_stats.start_ns) / 1e9;
    if (secs <= 0) secs = 1e-9;
    double avg = (double)g_stats.exits_total / secs;
    if (g_stats.peak_rate == 0) g_stats.peak_rate = (uint64_t)avg;

    if (json_path) write_json(json_path, secs);
    if (!print_enabled) return;

    FILE *o = stderr;
    double guest_pct = 100.0 * (double)g_stats.ns_guest / (secs * 1e9);
    double vmm_pct   = 100.0 * (double)g_stats.ns_vmm   / (secs * 1e9);

    fprintf(o, "\n================== VM statistics ==================\n");
    fprintf(o, "Guest RAM        : %llu MiB\n", U(g_stats.mem_mib));
    fprintf(o, "Run time         : %.2f s   (in guest %.1f%%, in VMM handlers %.1f%%)\n",
            secs, guest_pct, vmm_pct);
    fprintf(o, "Total VM exits   : %llu\n", U(g_stats.exits_total));
    fprintf(o, "Exit rate        : %.0f/s average, %llu/s peak\n", avg, U(g_stats.peak_rate));

    fprintf(o, "\nExits by reason:\n");
    for (int r = 0; r < MAX_EXIT_REASONS; r++) {
        uint64_t c = g_stats.exits_by_reason[r];
        if (!c) continue;
        const char *n = reason_name(r);
        char buf[24];
        if (!n) { snprintf(buf, sizeof buf, "reason_%d", r); n = buf; }
        fprintf(o, "  %-12s %10llu  (%.1f%%)\n", n, U(c),
                100.0 * (double)c / (double)g_stats.exits_total);
    }

    struct port_row *rows = calloc(65536, sizeof *rows);
    size_t nrows = 0;
    if (rows) {
        for (unsigned p = 0; p < 65536; p++)
            if (g_stats.port_in[p] || g_stats.port_out[p])
                rows[nrows++] = (struct port_row){ p, g_stats.port_in[p], g_stats.port_out[p] };
        qsort(rows, nrows, sizeof *rows, cmp_rows);
        fprintf(o, "\nPort I/O (busiest first):\n");
        fprintf(o, "  %-7s %-26s %10s %10s\n", "port", "device", "IN", "OUT");
        for (size_t i = 0; i < nrows && i < 10; i++)
            fprintf(o, "  0x%04x  %-26s %10llu %10llu\n", rows[i].port,
                    stats_port_name(rows[i].port), U(rows[i].in), U(rows[i].out));
        free(rows);
    }
    if (g_stats.unhandled_io)
        fprintf(o, "  (%llu accesses to unknown ports)\n", U(g_stats.unhandled_io));

    fprintf(o, "\nDisk   : %llu reads (%llu B), %llu writes (%llu B), %llu errors\n",
            U(g_stats.disk_reads), U(g_stats.disk_read_bytes),
            U(g_stats.disk_writes), U(g_stats.disk_write_bytes), U(g_stats.disk_errors));
    fprintf(o, "Serial : %llu bytes sent by guest, %llu bytes typed by you\n",
            U(g_stats.serial_tx_bytes), U(g_stats.serial_rx_bytes));
    fprintf(o, "===================================================\n");
}
