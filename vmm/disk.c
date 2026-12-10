// Paravirtual disk. The guest programs four 32-bit registers, then the VMM
// copies a 512-byte sector between the host file and guest RAM ("DMA").
//
//   0x600  SECTOR    sector number
//   0x604  ADDR      guest-physical address of the 512-byte buffer
//   0x608  CMD       write 1 = read sector, 2 = write sector (starts the op)
//   0x60C  STATUS    read: 0 = OK, else error code
//   0x610  CAPACITY  read: number of sectors in the disk
#include "vmm.h"
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define DISK_BASE   0x600
#define SECTOR_SIZE 512

enum { ST_OK = 0, ST_NO_DISK = 1, ST_BAD_SECTOR = 2, ST_BAD_ADDR = 3,
       ST_IO_ERROR = 4, ST_BAD_CMD = 5 };

static int fd = -1;
static uint64_t sectors;
static uint32_t reg_sector, reg_addr, reg_status;

int disk_open(const char *path) {
    fd = open(path, O_RDWR);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) < 0) return -1;
    sectors = st.st_size / SECTOR_SIZE;
    return 0;
}

static uint32_t disk_command(uint32_t cmd, uint8_t *mem) {
    if (fd < 0) return ST_NO_DISK;
    if (reg_sector >= sectors) return ST_BAD_SECTOR;
    if ((uint64_t)reg_addr + SECTOR_SIZE > MEM_SIZE) return ST_BAD_ADDR;
    off_t off = (off_t)reg_sector * SECTOR_SIZE;

    if (cmd == 1) {
        return pread(fd, mem + reg_addr, SECTOR_SIZE, off) == SECTOR_SIZE
               ? ST_OK : ST_IO_ERROR;
    } else if (cmd == 2) {
        if (pwrite(fd, mem + reg_addr, SECTOR_SIZE, off) != SECTOR_SIZE)
            return ST_IO_ERROR;
        fsync(fd);
        return ST_OK;
    }
    return ST_BAD_CMD;
}

int disk_pio(uint16_t port, int is_write, uint32_t *val, uint8_t *mem) {
    if (port < DISK_BASE || port >= DISK_BASE + 0x14) return 0;
    switch (port - DISK_BASE) {
    case 0x00: if (is_write) reg_sector = *val; else *val = reg_sector; break;
    case 0x04: if (is_write) reg_addr = *val;   else *val = reg_addr;   break;
    case 0x08: if (is_write) reg_status = disk_command(*val, mem); else *val = 0; break;
    case 0x0c: if (!is_write) *val = reg_status; break;
    case 0x10: if (!is_write) *val = (uint32_t)sectors; break;
    default:   if (!is_write) *val = 0;
    }
    return 1;
}
