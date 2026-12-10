#ifndef STATS_H
#define STATS_H
#include <stddef.h>
#include <stdint.h>

#define MAX_EXIT_REASONS 64

// All counters live in one global struct so a dashboard thread can read them
// (Day 5). Updates use relaxed atomics, so concurrent reads are safe.
struct vm_stats {
    uint64_t exits_total;
    uint64_t exits_by_reason[MAX_EXIT_REASONS];
    uint64_t port_in[65536];
    uint64_t port_out[65536];
    uint64_t unhandled_io;

    uint64_t disk_reads, disk_writes;
    uint64_t disk_read_bytes, disk_write_bytes;
    uint64_t disk_errors;

    uint64_t serial_tx_bytes, serial_rx_bytes;

    uint64_t ns_guest;            // time spent inside KVM_RUN (guest + KVM)
    uint64_t ns_vmm;              // time spent handling exits in the VMM
    uint64_t start_ns, end_ns;

    uint64_t cur_rate, peak_rate; // exits per second (1 s windows)
    uint64_t win_start_ns, win_count;

    uint64_t mem_mib;
};

extern struct vm_stats g_stats;

#define STAT_ADD(field, n) __atomic_fetch_add(&g_stats.field, (uint64_t)(n), __ATOMIC_RELAXED)
#define STAT_INC(field)    STAT_ADD(field, 1)
#define STAT_GET(field)    __atomic_load_n(&g_stats.field, __ATOMIC_RELAXED)

uint64_t now_ns(void);
void stats_start(uint64_t mem_mib);             // call right before the run loop
void stats_record_exit(int reason, uint64_t ns_in_guest);
void stats_configure(int print_report, const char *json_path);
const char *stats_port_name(unsigned port);
const char *stats_reason_name(int reason, char *buf, size_t n);
void stats_report(void);                        // register with atexit()

#endif
