// Tiny "libc" for the guest: serial I/O, printf, line editor, string helpers.
#include "guest.h"

void putc_serial(char c) {
    while (!(inb(SERIAL_LSR) & 0x20)) ;      // wait: transmitter empty
    outb(SERIAL_DATA, (uint8_t)c);
}

void puts_serial(const char *s) { while (*s) putc_serial(*s++); }

int getc_serial(void) {
    while (!(inb(SERIAL_LSR) & 0x01)) ;      // wait: data ready
    return inb(SERIAL_DATA);
}

static void print_num(uint64_t v, unsigned base, int neg) {
    char buf[32];
    int i = 0;
    if (v == 0) buf[i++] = '0';
    while (v) { buf[i++] = "0123456789abcdef"[v % base]; v /= base; }
    if (neg) putc_serial('-');
    while (i--) putc_serial(buf[i]);
}

void print(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    for (; *fmt; fmt++) {
        if (*fmt != '%') { putc_serial(*fmt); continue; }
        fmt++;
        int is_long = 0;
        if (*fmt == 'l') { is_long = 1; fmt++; }
        switch (*fmt) {
        case 's': { const char *s = va_arg(ap, const char *); puts_serial(s ? s : "(null)"); break; }
        case 'c': putc_serial((char)va_arg(ap, int)); break;
        case 'd': {
            int64_t v = is_long ? va_arg(ap, int64_t) : va_arg(ap, int);
            print_num(v < 0 ? (uint64_t)-v : (uint64_t)v, 10, v < 0);
            break;
        }
        case 'u': print_num(is_long ? va_arg(ap, uint64_t) : va_arg(ap, unsigned), 10, 0); break;
        case 'x': print_num(is_long ? va_arg(ap, uint64_t) : va_arg(ap, unsigned), 16, 0); break;
        case '%': putc_serial('%'); break;
        default:  putc_serial('%'); putc_serial(*fmt); break;
        }
    }
    va_end(ap);
}

// Reads one line with echo and backspace. Returns -1 on Ctrl-D at an empty line.
int readline(char *buf, int max) {
    int len = 0;
    for (;;) {
        int c = getc_serial();
        if (c == '\r' || c == '\n') { putc_serial('\n'); buf[len] = 0; return len; }
        if (c == 4) { if (len == 0) return -1; continue; }
        if (c == 3) { puts_serial("^C\n"); buf[0] = 0; return 0; }
        if (c == 127 || c == '\b') {
            if (len > 0) { len--; puts_serial("\b \b"); }
            continue;
        }
        if (c >= 32 && c < 127 && len < max - 1) { buf[len++] = (char)c; putc_serial((char)c); }
    }
}

int parse_uint(const char *s, uint32_t *out) {
    if (!*s) return 0;
    uint64_t v = 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9') return 0;
        v = v * 10 + (uint64_t)(*s - '0');
        if (v > 0xffffffffull) return 0;
    }
    *out = (uint32_t)v;
    return 1;
}

// ---- string/memory helpers (the compiler may also call memset/memcpy itself) ----
size_t strlen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }

int strcmp(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return (unsigned char)*a - (unsigned char)*b;
}

void *memset(void *d, int c, size_t n) {
    volatile uint8_t *p = d;
    while (n--) *p++ = (uint8_t)c;
    return d;
}

void *memcpy(void *d, const void *s, size_t n) {
    volatile uint8_t *dp = d;
    const uint8_t *sp = s;
    while (n--) *dp++ = *sp++;
    return d;
}
