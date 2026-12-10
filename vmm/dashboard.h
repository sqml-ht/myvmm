#ifndef DASHBOARD_H
#define DASHBOARD_H
#include <signal.h>
#include <stddef.h>
#include <stdint.h>

struct dash_config {
    uint64_t mem_size;                 // guest RAM in bytes
    // Fetch-and-clear the dirty-page bitmap (1 bit per 4 KiB page).
    // Returns 0 on success.
    int (*get_dirty)(void *ctx, uint64_t *bitmap, size_t nwords);
    void *ctx;
    const char *guest_name;
    const char *disk_name;             // may be NULL
};

// Set when the user presses Ctrl-] or the VMM gets SIGTERM/SIGHUP/SIGINT.
// The run loop checks it after every KVM_RUN.
extern volatile sig_atomic_t g_quit_requested;

int  dashboard_start(const struct dash_config *cfg);  // 0 = ok
void dashboard_stop(void);                            // idempotent; restores the terminal
int  dashboard_active(void);
void dashboard_console_putc(uint8_t c);               // guest serial output -> console panel
void dashboard_wait_for_key(const char *msg);         // show a banner, block until a key

#endif
