// Live ncurses dashboard: guest console, VM statistics and a memory heatmap.
//
// Threads:  the main thread runs the vCPU (KVM_RUN); the dashboard thread owns
// the terminal (keyboard input + all drawing). They share only
//   - g_stats        (relaxed atomic counters, written by the vCPU thread)
//   - the console text buffer (guarded by con_mu)
//   - the keyboard queue in serial.c (guarded by its own mutex)
#include "dashboard.h"
#include "stats.h"
#include "vmm.h"

#include <ncurses.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define QUIT_KEY      0x1d          // Ctrl-]
#define TICK_NS       250000000ull  // heatmap + rate sampling interval
#define DRAW_NS       100000000ull  // redraw interval
#define PAGE_SIZE_B   4096
#define HIST_LEN      48

volatile sig_atomic_t g_quit_requested;

static struct dash_config cfg;
static pthread_t thread, main_thread;
static volatile int running, active;

// ---------------------------------------------------------------- console
#define CON_LINES 256
#define CON_COLS  240
static char con_buf[CON_LINES][CON_COLS];
static int  con_len[CON_LINES];
static unsigned con_cur;            // absolute index of the line being written
static int con_col;
static pthread_mutex_t con_mu = PTHREAD_MUTEX_INITIALIZER;

void dashboard_console_putc(uint8_t c) {
    pthread_mutex_lock(&con_mu);
    int L = con_cur % CON_LINES;
    if (c == '\n') {
        con_cur++;
        con_len[con_cur % CON_LINES] = 0;
        con_col = 0;
    } else if (c == '\r') {
        con_col = 0;
    } else if (c == '\b') {
        if (con_col > 0) con_col--;
    } else if (c >= 32 && c < 127 && con_col < CON_COLS - 1) {
        con_buf[L][con_col++] = (char)c;
        if (con_col > con_len[L]) con_len[L] = con_col;
    }
    pthread_mutex_unlock(&con_mu);
}

// ---------------------------------------------------------------- state
static uint64_t npages, nwords;
static uint8_t *age;                // 255 = never written, else ticks since last write
static uint64_t *bitmap;
static int heat_ok = 1;
static uint64_t pages_ever, pages_last_tick;

static uint64_t hist[HIST_LEN];     // exits/s samples for the sparkline
static uint64_t rate_now, peak_now, last_exits, last_rate_ns;

static WINDOW *w_con, *w_stat, *w_heat;
static int have_color;

static pthread_mutex_t key_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t key_cv = PTHREAD_COND_INITIALIZER;
static int waiting_key, key_acked;
static char banner[96];

// ---------------------------------------------------------------- sampling
static void tick(uint64_t now) {
    // exits per second
    uint64_t ex = STAT_GET(exits_total);
    double dt = (double)(now - last_rate_ns) / 1e9;
    if (last_rate_ns && dt > 0) {
        rate_now = (uint64_t)((double)(ex - last_exits) / dt);
        memmove(hist, hist + 1, sizeof(hist) - sizeof(hist[0]));
        hist[HIST_LEN - 1] = rate_now;
        if (rate_now > peak_now) peak_now = rate_now;
    }
    last_exits = ex;
    last_rate_ns = now;

    // dirty pages -> ages
    if (!cfg.get_dirty || cfg.get_dirty(cfg.ctx, bitmap, nwords) != 0) { heat_ok = 0; return; }
    heat_ok = 1;
    pages_last_tick = 0;
    for (uint64_t p = 0; p < npages; p++) {
        if ((bitmap[p >> 6] >> (p & 63)) & 1) {
            if (age[p] == 255) pages_ever++;
            age[p] = 0;
            pages_last_tick++;
        } else if (age[p] < 254) {
            age[p]++;
        }
    }
}

// ---------------------------------------------------------------- layout
static void destroy_windows(void) {
    if (w_con)  { delwin(w_con);  w_con = NULL; }
    if (w_stat) { delwin(w_stat); w_stat = NULL; }
    if (w_heat) { delwin(w_heat); w_heat = NULL; }
}

static int too_small(void) { return COLS < 80 || LINES < 24; }

static void layout(void) {
    destroy_windows();
    erase();
    if (too_small()) return;
    int body = LINES - 2;
    int panel_h = body / 2;
    if (panel_h < 10) panel_h = 10;
    int heat_h = body - panel_h;
    if (heat_h < 8) { heat_h = 8; panel_h = body - heat_h; }
    int con_w = COLS * 55 / 100;
    w_con  = newwin(panel_h, con_w, 1, 0);
    w_stat = newwin(panel_h, COLS - con_w, 1, con_w);
    w_heat = newwin(heat_h, COLS, 1 + panel_h, 0);
}

enum { P_RED = 1, P_YEL, P_GRN, P_BLU, P_TITLE };

static void titled_box(WINDOW *w, const char *title) {
    werase(w);
    box(w, 0, 0);
    wattron(w, A_BOLD);
    mvwprintw(w, 0, 2, " %s ", title);
    wattroff(w, A_BOLD);
}

// ---------------------------------------------------------------- console panel
static void draw_console(void) {
    titled_box(w_con, "Guest console (your keyboard goes here)");
    int ih = getmaxy(w_con) - 2, iw = getmaxx(w_con) - 2;

    struct row { const char *p; int n; int cursor; } rows[64];
    int nrows = 0;
    if (ih > 64) ih = 64;

    pthread_mutex_lock(&con_mu);
    // Collect the last ih visual rows, walking backwards from the current line.
    for (long k = con_cur; k >= 0 && (long)con_cur - k < CON_LINES && nrows < ih; k--) {
        int L = k % CON_LINES;
        int eff = con_len[L];
        int cursor_col = -1;
        if ((unsigned)k == con_cur) {
            cursor_col = con_col;
            if (eff < con_col + 1) eff = con_col + 1;
        }
        int vr = (eff + iw - 1) / iw;
        if (vr < 1) vr = 1;
        for (int r = vr - 1; r >= 0 && nrows < ih; r--) {
            int start = r * iw;
            int n = con_len[L] - start;
            if (n > iw) n = iw;
            if (n < 0) n = 0;
            int cur = (cursor_col >= start && cursor_col < start + iw) ? cursor_col - start : -1;
            rows[nrows++] = (struct row){ con_buf[L] + start, n, cur };
        }
    }
    for (int i = 0; i < nrows; i++) {
        struct row *r = &rows[nrows - 1 - i];
        mvwaddnstr(w_con, 1 + i, 1, r->p, r->n);
        if (r->cursor >= 0) {
            char ch = r->cursor < r->n ? r->p[r->cursor] : ' ';
            wattron(w_con, A_REVERSE);
            mvwaddch(w_con, 1 + i, 1 + r->cursor, ch);
            wattroff(w_con, A_REVERSE);
        }
    }
    pthread_mutex_unlock(&con_mu);
}

// ---------------------------------------------------------------- stats panel
static const char *human(uint64_t b, char *buf, size_t n) {
    if (b < 1024) snprintf(buf, n, "%lluB", (unsigned long long)b);
    else if (b < 1024 * 1024) snprintf(buf, n, "%.1fK", (double)b / 1024);
    else snprintf(buf, n, "%.1fM", (double)b / 1048576);
    return buf;
}

static void spark(char *out, int len) {
    static const char ramp[] = " .:-=+*#%@";
    uint64_t mx = 1;
    for (int i = 0; i < HIST_LEN; i++) if (hist[i] > mx) mx = hist[i];
    int n = len < HIST_LEN ? len : HIST_LEN;
    for (int i = 0; i < n; i++) {
        uint64_t v = hist[HIST_LEN - n + i];
        out[i] = ramp[v * 9 / mx];
    }
    out[n] = 0;
}

static void draw_stats(void) {
    titled_box(w_stat, "VM statistics");
    int ih = getmaxy(w_stat) - 2, iw = getmaxx(w_stat) - 2;
    int y = 1;
    char buf[160], b1[24], b2[24];
#define LINE(...) do { if (y <= ih) { snprintf(buf, sizeof buf, __VA_ARGS__); \
                       mvwaddnstr(w_stat, y, 1, buf, iw); } y++; } while (0)

    uint64_t now = now_ns();
    double up = (double)(now - g_stats.start_ns) / 1e9;
    int s = (int)up;
    double guest_pct = 100.0 * (double)STAT_GET(ns_guest) / (up * 1e9 + 1);
    double vmm_pct   = 100.0 * (double)STAT_GET(ns_vmm)   / (up * 1e9 + 1);

    LINE("Uptime  %02d:%02d:%02d   RAM %llu MiB", s / 3600, s / 60 % 60, s % 60,
         (unsigned long long)g_stats.mem_mib);
    LINE("Exits   %llu", (unsigned long long)STAT_GET(exits_total));
    LINE("Rate    %llu/s  (peak %llu/s)", (unsigned long long)rate_now,
         (unsigned long long)(g_stats.peak_rate > peak_now ? g_stats.peak_rate : peak_now));
    LINE("Time    guest %.1f%%   VMM %.1f%%", guest_pct, vmm_pct);
    char sp[HIST_LEN + 1];
    int sl = iw - 9; if (sl > HIST_LEN) sl = HIST_LEN;
    spark(sp, sl > 4 ? sl : 4);
    LINE("exits/s [%s]", sp);

    // exit reasons on one line
    char rs[160] = "Reasons ";
    for (int r = 0; r < MAX_EXIT_REASONS; r++) {
        uint64_t c = STAT_GET(exits_by_reason[r]);
        if (!c) continue;
        char nb[24];
        size_t l = strlen(rs);
        snprintf(rs + l, sizeof rs - l, "%s %llu  ", stats_reason_name(r, nb, sizeof nb),
                 (unsigned long long)c);
    }
    LINE("%s", rs);

    LINE("Disk    R %llu (%s) W %llu (%s) E%llu",
         (unsigned long long)STAT_GET(disk_reads), human(STAT_GET(disk_read_bytes), b1, sizeof b1),
         (unsigned long long)STAT_GET(disk_writes), human(STAT_GET(disk_write_bytes), b2, sizeof b2),
         (unsigned long long)STAT_GET(disk_errors));
    LINE("Serial  tx %llu  rx %llu", (unsigned long long)STAT_GET(serial_tx_bytes),
         (unsigned long long)STAT_GET(serial_rx_bytes));

    // busiest ports, as many as fit
    int slots = ih - y + 1;
    if (slots > 1) {
        slots--;                                   // one row for the heading
        if (slots > 8) slots = 8;
        struct { unsigned port; uint64_t n; } best[8];
        int nb = 0;
        for (unsigned p = 0; p < 65536; p++) {
            uint64_t t = STAT_GET(port_in[p]) + STAT_GET(port_out[p]);
            if (!t) continue;
            if (nb == slots && t <= best[nb - 1].n) continue;   // not in the top list
            int i = nb < slots ? nb++ : nb - 1;                  // append, or replace the last
            best[i].port = p;
            best[i].n = t;
            while (i > 0 && best[i].n > best[i - 1].n) {         // keep the list sorted
                unsigned tp = best[i].port; uint64_t tn = best[i].n;
                best[i] = best[i - 1];
                best[i - 1].port = tp; best[i - 1].n = tn;
                i--;
            }
        }
        LINE("Busiest ports:");
        for (int i = 0; i < nb; i++)
            LINE(" 0x%04x %-22.22s %llu", best[i].port, stats_port_name(best[i].port),
                 (unsigned long long)best[i].n);
    }
#undef LINE
}

// ---------------------------------------------------------------- heatmap
static void put_cell(int y, int x, int a) {
    if (a == 255) {                                    // never written
        wattron(w_heat, A_DIM);
        mvwaddch(w_heat, y, x, '.');
        wattroff(w_heat, A_DIM);
        return;
    }
    int level = a == 0 ? 0 : a <= 3 ? 1 : a <= 11 ? 2 : 3;
    static const char plain[] = "#*+-";
    if (have_color) {
        wattron(w_heat, COLOR_PAIR(P_RED + level));
        mvwaddch(w_heat, y, x, ' ');
        wattroff(w_heat, COLOR_PAIR(P_RED + level));
    } else {
        mvwaddch(w_heat, y, x, plain[level]);
    }
}

static void legend_item(int y, int *x, int level, const char *label) {
    static const char plain[] = "#*+-";
    if (have_color) { wattron(w_heat, COLOR_PAIR(P_RED + level)); mvwaddch(w_heat, y, *x, ' '); wattroff(w_heat, COLOR_PAIR(P_RED + level)); }
    else mvwaddch(w_heat, y, *x, plain[level]);
    mvwaddstr(w_heat, y, *x + 2, label);
    *x += 3 + (int)strlen(label) + 2;
}

static void draw_heat(void) {
    titled_box(w_heat, "Guest memory heatmap (pages the guest wrote to)");
    int ih = getmaxy(w_heat) - 2, iw = getmaxx(w_heat) - 2;
    const int label_w = 8;
    int cols = iw - label_w, rows = ih - 1;
    if (cols < 8 || rows < 1) return;

    uint64_t cells = (uint64_t)cols * (uint64_t)rows;
    uint64_t ppc = (npages + cells - 1) / cells;
    if (ppc < 1) ppc = 1;
    uint64_t used = (npages + ppc - 1) / ppc;

    for (int r = 0; r < rows; r++) {
        uint64_t first = (uint64_t)r * (uint64_t)cols;
        if (first >= used) break;
        mvwprintw(w_heat, 1 + r, 1, "%6.1fM ", (double)(first * ppc * PAGE_SIZE_B) / 1048576.0);
        for (int c = 0; c < cols; c++) {
            uint64_t idx = first + (uint64_t)c;
            if (idx >= used) break;
            uint64_t p0 = idx * ppc, p1 = p0 + ppc;
            if (p1 > npages) p1 = npages;
            int a = 255;
            for (uint64_t p = p0; p < p1; p++) if (age[p] < a) a = age[p];
            put_cell(1 + r, 1 + label_w + c, a);
        }
    }

    int y = 1 + rows, x = 1;
    if (!heat_ok) {
        mvwaddstr(w_heat, y, 1, "dirty-page log unavailable");
        return;
    }
    legend_item(y, &x, 0, "now");
    legend_item(y, &x, 1, "<1s");
    legend_item(y, &x, 2, "<3s");
    legend_item(y, &x, 3, "older");
    mvwaddstr(w_heat, y, x, ". never");
    x += 9;
    char info[120];
    snprintf(info, sizeof info, "| written %llu/%llu pages (%.1f%%)  now %llu  1 cell=%llu pg (%llu KiB)",
             (unsigned long long)pages_ever, (unsigned long long)npages,
             100.0 * (double)pages_ever / (double)npages, (unsigned long long)pages_last_tick,
             (unsigned long long)ppc, (unsigned long long)(ppc * 4));
    if (x < iw) mvwaddnstr(w_heat, y, x, info, iw - x + 1);
}

// ---------------------------------------------------------------- frame
static void draw(void) {
    if (too_small()) {
        erase();
        mvprintw(0, 0, "Terminal too small: need at least 80x24 (now %dx%d).", COLS, LINES);
        mvprintw(1, 0, "Resize the window, or press Ctrl-] to quit.");
        wnoutrefresh(stdscr);
        doupdate();
        return;
    }
    if (!w_con) layout();

    erase();
    attron(A_REVERSE);
    mvhline(0, 0, ' ', COLS);
    mvprintw(0, 1, "minivm - KVM virtual machine monitor | guest: %s | disk: %s",
             cfg.guest_name ? cfg.guest_name : "?", cfg.disk_name ? cfg.disk_name : "none");
    mvhline(LINES - 1, 0, ' ', COLS);
    if (waiting_key) mvprintw(LINES - 1, 1, "%s", banner);
    else mvprintw(LINES - 1, 1, "Ctrl-] quit VM | keystrokes go to the guest shell | try: help | memwalk 2000 | disk write 1 hi");
    attroff(A_REVERSE);
    wnoutrefresh(stdscr);

    draw_console(); draw_stats(); draw_heat();
    wnoutrefresh(w_con); wnoutrefresh(w_stat); wnoutrefresh(w_heat);
    doupdate();
}

// ---------------------------------------------------------------- input
static void request_quit(void) {
    g_quit_requested = 1;
    pthread_kill(main_thread, SIGUSR1);        // interrupt KVM_RUN
    pthread_mutex_lock(&key_mu);
    key_acked = 1;
    pthread_cond_broadcast(&key_cv);
    pthread_mutex_unlock(&key_mu);
}

static void handle_key(int ch) {
    if (ch == KEY_RESIZE) { layout(); return; }
    if (ch == QUIT_KEY) { request_quit(); return; }

    pthread_mutex_lock(&key_mu);
    if (waiting_key) {                          // "guest halted, press a key"
        key_acked = 1;
        pthread_cond_broadcast(&key_cv);
        pthread_mutex_unlock(&key_mu);
        return;
    }
    pthread_mutex_unlock(&key_mu);

    if (ch == KEY_BACKSPACE || ch == 127 || ch == 8) serial_push_input(127);
    else if (ch == KEY_ENTER || ch == '\n' || ch == '\r') serial_push_input('\r');
    else if (ch >= 0 && ch < 256) serial_push_input((uint8_t)ch);
}

static void *dash_thread(void *arg) {
    (void)arg;
    sigset_t all;                               // signals belong to the main thread
    sigfillset(&all);
    sigdelset(&all, SIGSEGV); sigdelset(&all, SIGBUS);
    sigdelset(&all, SIGFPE);  sigdelset(&all, SIGILL);
    pthread_sigmask(SIG_BLOCK, &all, NULL);

    uint64_t last_tick = 0, last_draw = 0;
    while (running) {
        int ch = getch();                       // waits up to 50 ms
        if (ch != ERR) handle_key(ch);
        uint64_t now = now_ns();
        if (now - last_tick >= TICK_NS) { tick(now); last_tick = now; }
        if (ch != ERR || now - last_draw >= DRAW_NS) { draw(); last_draw = now; }
    }
    return NULL;
}

// ---------------------------------------------------------------- public API
static void noop_handler(int sig) { (void)sig; }
static void quit_handler(int sig) { (void)sig; g_quit_requested = 1; }

int dashboard_start(const struct dash_config *c) {
    cfg = *c;
    npages = (cfg.mem_size + PAGE_SIZE_B - 1) / PAGE_SIZE_B;
    nwords = (npages + 63) / 64;
    age = malloc(npages);
    bitmap = calloc(nwords + 1, sizeof(uint64_t));
    if (!age || !bitmap) return -1;
    memset(age, 255, npages);

    main_thread = pthread_self();
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sigemptyset(&sa.sa_mask);
    sa.sa_handler = noop_handler;               // no SA_RESTART: KVM_RUN returns EINTR
    sigaction(SIGUSR1, &sa, NULL);
    sa.sa_handler = quit_handler;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);

    if (!initscr()) return -1;
    raw();                                      // Ctrl-C etc. go to the guest
    noecho();
    nonl();
    keypad(stdscr, TRUE);
    curs_set(0);
    timeout(50);
    have_color = has_colors();
    if (have_color) {
        start_color();
        init_pair(P_RED, COLOR_BLACK, COLOR_RED);
        init_pair(P_YEL, COLOR_BLACK, COLOR_YELLOW);
        init_pair(P_GRN, COLOR_BLACK, COLOR_GREEN);
        init_pair(P_BLU, COLOR_BLACK, COLOR_BLUE);
    }
    layout();

    running = 1;
    active = 1;
    if (pthread_create(&thread, NULL, dash_thread, NULL) != 0) { endwin(); active = 0; return -1; }
    atexit(dashboard_stop);
    return 0;
}

int dashboard_active(void) { return active; }

void dashboard_wait_for_key(const char *msg) {
    if (!active) return;
    pthread_mutex_lock(&key_mu);
    snprintf(banner, sizeof banner, "%s", msg);
    waiting_key = 1;
    key_acked = 0;
    while (!key_acked) {
        struct timespec ts;
        clock_gettime(CLOCK_REALTIME, &ts);
        ts.tv_nsec += 100 * 1000000;
        if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
        pthread_cond_timedwait(&key_cv, &key_mu, &ts);
        if (g_quit_requested) break;
    }
    waiting_key = 0;
    pthread_mutex_unlock(&key_mu);
}

void dashboard_stop(void) {
    if (!active) return;
    running = 0;
    pthread_join(thread, NULL);
    destroy_windows();
    endwin();
    active = 0;
}
