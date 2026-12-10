// Freestanding 64-bit guest: no libc, no OS. Just us and the CPU.
#include <stdarg.h>
#include <stdint.h>

#define SERIAL_DATA 0x3f8
#define SERIAL_LSR  0x3fd

static inline void outb(uint16_t port, uint8_t v) {
    __asm__ volatile("outb %0, %1" : : "a"(v), "Nd"(port));
}
static inline uint8_t inb(uint16_t port) {
    uint8_t v;
    __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}

static void putc_serial(char c) {
    while (!(inb(SERIAL_LSR) & 0x20))   // wait until "transmitter empty"
        ;
    outb(SERIAL_DATA, (uint8_t)c);
}

static void puts_serial(const char *s) {
    while (*s) putc_serial(*s++);
}

static void print_num(uint64_t v, unsigned base, int is_neg) {
    char buf[32];
    int i = 0;
    if (v == 0) buf[i++] = '0';
    while (v) {
        buf[i++] = "0123456789abcdef"[v % base];
        v /= base;
    }
    if (is_neg) putc_serial('-');
    while (i--) putc_serial(buf[i]);
}

// Minimal printf: %s %c %d %u %x with optional 'l' (64-bit) and %%
static void print(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    for (; *fmt; fmt++) {
        if (*fmt != '%') { putc_serial(*fmt); continue; }
        fmt++;
        int is_long = 0;
        if (*fmt == 'l') { is_long = 1; fmt++; }
        switch (*fmt) {
        case 's': puts_serial(va_arg(ap, const char *)); break;
        case 'c': putc_serial((char)va_arg(ap, int)); break;
        case 'd': {
            int64_t v = is_long ? va_arg(ap, int64_t) : va_arg(ap, int);
            print_num(v < 0 ? (uint64_t)-v : (uint64_t)v, 10, v < 0);
            break;
        }
        case 'u':
            print_num(is_long ? va_arg(ap, uint64_t) : va_arg(ap, unsigned), 10, 0);
            break;
        case 'x':
            print_num(is_long ? va_arg(ap, uint64_t) : va_arg(ap, unsigned), 16, 0);
            break;
        case '%': putc_serial('%'); break;
        default:  putc_serial('%'); putc_serial(*fmt); break;
        }
    }
    va_end(ap);
}

void guest_main(void) {
    print("Hello from a 64-bit C guest!\n");
    print("sizeof(void*) = %d bytes\n", (int)sizeof(void *));
    print("64-bit value  = 0x%lx\n", (uint64_t)0xDEADBEEFCAFEBABEULL);
    print("signed        = %d, unsigned = %u\n", -42, 42u);

    uint64_t sum = 0;
    for (uint64_t i = 1; i <= 100; i++) sum += i;
    print("sum(1..100)   = %lu\n", sum);
    print("string/char   = %s %c\n", "ok", '!');
}
