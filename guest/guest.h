#ifndef GUEST_H
#define GUEST_H
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

// ---- hardware ports ----
#define SERIAL_DATA     0x3f8
#define SERIAL_LSR      0x3fd           // bit0 = data ready, bit5 = can send
#define DISK_BASE       0x600
#define DISK_SECTOR     (DISK_BASE + 0x00)
#define DISK_ADDR       (DISK_BASE + 0x04)
#define DISK_CMD        (DISK_BASE + 0x08)
#define DISK_STATUS     (DISK_BASE + 0x0c)
#define DISK_CAPACITY   (DISK_BASE + 0x10)
#define DISK_CMD_READ   1
#define DISK_CMD_WRITE  2
#define SECTOR_SIZE     512
#define PLAT_MEM_MIB    0x620           // RAM size in MiB (read)
#define PLAT_EXITS      0x624           // VM exits so far (read)

static inline void outb(uint16_t p, uint8_t v)  { __asm__ volatile("outb %0, %1" : : "a"(v), "Nd"(p)); }
static inline uint8_t inb(uint16_t p)           { uint8_t v; __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(p)); return v; }
static inline void outl(uint16_t p, uint32_t v) { __asm__ volatile("outl %0, %1" : : "a"(v), "Nd"(p)); }
static inline uint32_t inl(uint16_t p)          { uint32_t v; __asm__ volatile("inl %1, %0" : "=a"(v) : "Nd"(p)); return v; }

// ---- lib.c ----
void putc_serial(char c);
void puts_serial(const char *s);
int  getc_serial(void);                 // blocks until a key arrives
void print(const char *fmt, ...);       // %s %c %d %u %x, 'l' prefix = 64-bit
int  readline(char *buf, int max);      // line editing; returns length, -1 on EOF
int  parse_uint(const char *s, uint32_t *out);

size_t strlen(const char *s);
int    strcmp(const char *a, const char *b);
void  *memset(void *d, int c, size_t n);
void  *memcpy(void *d, const void *s, size_t n);

#endif
