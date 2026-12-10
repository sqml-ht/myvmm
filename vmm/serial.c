// Serial port (UART at 0x3F8) connected to the host terminal.
//  - guest writes to 0x3F8        -> printed on the host terminal
//  - host keystrokes              -> guest reads them from 0x3F8
//  - LSR (0x3FD) bit0 = data ready, bit5 = transmitter empty
#include "vmm.h"
#include "stats.h"
#include "dashboard.h"
#include <pthread.h>
#include <time.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <termios.h>
#include <unistd.h>

#define SERIAL_BASE 0x3f8
#define QUIT_KEY    0x1d    // Ctrl-]  quits the VMM

static struct termios orig_term;
static int raw_enabled;
static int rx_valid, rx_byte;
static int eof_sent;
static int idle_polls;

// Dashboard mode: keys arrive from the dashboard thread through this queue.
static int dash_mode;
static pthread_mutex_t q_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t q_cv = PTHREAD_COND_INITIALIZER;
static uint8_t q[4096];
static unsigned q_head, q_tail;

void serial_enable_dashboard(void) { dash_mode = 1; }

void serial_push_input(uint8_t c) {
    pthread_mutex_lock(&q_mu);
    if (q_tail - q_head < sizeof q) q[q_tail++ % sizeof q] = c;
    pthread_cond_signal(&q_cv);
    pthread_mutex_unlock(&q_mu);
}

static void restore_terminal(void) {
    if (raw_enabled) tcsetattr(STDIN_FILENO, TCSANOW, &orig_term);
}

static void on_signal(int sig) {
    (void)sig;
    restore_terminal();
    _exit(1);
}

void serial_init(void) {
    if (!isatty(STDIN_FILENO) || tcgetattr(STDIN_FILENO, &orig_term) != 0)
        return;                       // stdin is a pipe/file: nothing to do
    struct termios t = orig_term;
    t.c_lflag &= ~(ICANON | ECHO | ISIG | IEXTEN);  // raw-ish: no line buffering,
    t.c_iflag &= ~(ICRNL | INLCR | IXON);           // no echo, no signals
    t.c_cc[VMIN] = 1;                               // (output post-processing stays on)
    t.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSANOW, &t);
    raw_enabled = 1;
    atexit(restore_terminal);
    signal(SIGTERM, on_signal);
    signal(SIGHUP, on_signal);
}

// Try to get one byte from the host. Waits up to timeout_ms.
static void rx_fill(int timeout_ms) {
    if (rx_valid) return;
    if (dash_mode) {
        pthread_mutex_lock(&q_mu);
        if (q_head == q_tail && timeout_ms > 0) {
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_nsec += (long)timeout_ms * 1000000L;
            if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
            pthread_cond_timedwait(&q_cv, &q_mu, &ts);
        }
        if (q_head != q_tail) { rx_byte = q[q_head++ % sizeof q]; rx_valid = 1; }
        pthread_mutex_unlock(&q_mu);
        return;
    }
    if (eof_sent) { if (timeout_ms) usleep(timeout_ms * 1000); return; }
    struct pollfd p = { .fd = STDIN_FILENO, .events = POLLIN };
    if (poll(&p, 1, timeout_ms) <= 0) return;
    unsigned char c;
    ssize_t n = read(STDIN_FILENO, &c, 1);
    if (n == 1) {
        if (c == QUIT_KEY) { printf("\n[vmm] quit (Ctrl-])\n"); exit(0); }
        rx_byte = c; rx_valid = 1;
    } else {                          // EOF on stdin: deliver one Ctrl-D so the
        eof_sent = 1;                 // guest shell can exit cleanly
        rx_byte = 4; rx_valid = 1;
    }
}

int serial_pio(uint16_t port, int is_write, uint32_t *val) {
    if (port < SERIAL_BASE || port >= SERIAL_BASE + 8) return 0;
    unsigned off = port - SERIAL_BASE;

    if (is_write) {
        if (off == 0) {
            if (dash_mode) dashboard_console_putc((uint8_t)*val);
            else { putchar(*val & 0xff); fflush(stdout); }
            idle_polls = 0;
            STAT_INC(serial_tx_bytes);
        }
        return 1;                     // other registers: accepted and ignored
    }
    switch (off) {
    case 0:                           // receive buffer
        *val = rx_valid ? (uint32_t)rx_byte : 0;
        if (rx_valid) STAT_INC(serial_rx_bytes);
        rx_valid = 0;
        break;
    case 5:                           // line status register
        // If the guest keeps polling with nothing to read, it is waiting for a
        // key: block briefly in poll() instead of burning 100% host CPU.
        rx_fill(idle_polls > 64 ? 10 : 0);
        if (rx_valid) idle_polls = 0; else idle_polls++;
        *val = 0x60 | (rx_valid ? 1 : 0);
        break;
    default:
        *val = 0;
    }
    return 1;
}
