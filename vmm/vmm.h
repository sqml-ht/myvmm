#ifndef VMM_H
#define VMM_H
#include <stdint.h>

#define MIN_MEM_MIB      8
#define MAX_MEM_MIB      1024     // page tables map at most 1 GiB
#define DEFAULT_MEM_MIB  16

// serial.c - 16550-style UART on the host terminal
void serial_init(void);             // normal mode: host terminal in raw mode
void serial_enable_dashboard(void); // dashboard mode: console I/O goes through dashboard.c
void serial_push_input(uint8_t c);  // dashboard thread -> guest keyboard queue
int  serial_pio(uint16_t port, int is_write, uint32_t *val);

// disk.c - paravirtual disk backed by a host file
int  disk_open(const char *path);
int  disk_pio(uint16_t port, int is_write, uint32_t *val,
              uint8_t *guest_mem, uint64_t mem_size);

#endif
