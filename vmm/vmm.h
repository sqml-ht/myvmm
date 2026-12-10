#ifndef VMM_H
#define VMM_H
#include <stdint.h>

#define MEM_SIZE (16u << 20)   // 16 MiB guest RAM (guest linker.ld stack_top matches)

// serial.c - 16550-style UART on the host terminal
void serial_init(void);
int  serial_pio(uint16_t port, int is_write, uint32_t *val);

// disk.c - paravirtual disk backed by a host file
int  disk_open(const char *path);
int  disk_pio(uint16_t port, int is_write, uint32_t *val, uint8_t *guest_mem);

#endif
