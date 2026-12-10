// The guest's mini shell: help, echo, info, disk, memtest, memwalk, halt.
#include "guest.h"

#define PAGE_SIZE 4096
#define TEST_BASE 0x200000ul     // memtest region starts at 2 MiB ...
#define STACK_RESERVE 0x200000ul // ... and stops 2 MiB below the top of RAM (the stack)

static uint64_t ram_bytes(void) { return (uint64_t)inl(PLAT_MEM_MIB) << 20; }

static uint8_t sector_buf[SECTOR_SIZE] __attribute__((aligned(16)));

// ---- tokenizer: splits off the next space-separated word, in place ----
static char *next_token(char **p) {
    char *s = *p;
    while (*s == ' ') s++;
    if (!*s) { *p = s; return NULL; }
    char *start = s;
    while (*s && *s != ' ') s++;
    if (*s) *s++ = 0;
    *p = s;
    return start;
}
static char *skip_spaces(char *s) { while (*s == ' ') s++; return s; }

// ---- disk driver: program the registers, the VMM does the transfer ----
static uint32_t disk_rw(uint32_t sector, int write) {
    outl(DISK_SECTOR, sector);
    outl(DISK_ADDR, (uint32_t)(uintptr_t)sector_buf);
    outl(DISK_CMD, write ? DISK_CMD_WRITE : DISK_CMD_READ);
    return inl(DISK_STATUS);
}

static const char *disk_err(uint32_t st) {
    switch (st) {
    case 1: return "no disk attached (start the VMM with --disk)";
    case 2: return "sector out of range";
    case 3: return "bad buffer address";
    case 4: return "host I/O error";
    default: return "unknown error";
    }
}

static void cmd_disk(char *args) {
    char *sub = next_token(&args);
    uint32_t n;

    if (sub && !strcmp(sub, "info")) {
        print("disk: %u sectors of %d bytes (%u KiB)\n", inl(DISK_CAPACITY),
              SECTOR_SIZE, inl(DISK_CAPACITY) * SECTOR_SIZE / 1024);
    } else if (sub && !strcmp(sub, "write")) {
        char *num = next_token(&args);
        char *text = skip_spaces(args);
        if (!num || !parse_uint(num, &n) || !*text) { print("usage: disk write <sector> <text>\n"); return; }
        memset(sector_buf, 0, SECTOR_SIZE);
        for (int i = 0; text[i] && i < SECTOR_SIZE - 1; i++) sector_buf[i] = (uint8_t)text[i];
        uint32_t st = disk_rw(n, 1);
        if (st) print("disk write failed: %s\n", disk_err(st));
        else    print("wrote %u bytes to sector %u\n", (uint32_t)strlen(text), n);
    } else if (sub && !strcmp(sub, "read")) {
        char *num = next_token(&args);
        if (!num || !parse_uint(num, &n)) { print("usage: disk read <sector>\n"); return; }
        uint32_t st = disk_rw(n, 0);
        if (st) { print("disk read failed: %s\n", disk_err(st)); return; }
        if (sector_buf[0] == 0) { print("sector %u: (empty)\n", n); return; }
        print("sector %u: ", n);
        for (int i = 0; i < SECTOR_SIZE && sector_buf[i]; i++)
            putc_serial(sector_buf[i] >= 32 && sector_buf[i] < 127 ? (char)sector_buf[i] : '.');
        putc_serial('\n');
    } else {
        print("usage: disk info | disk write <sector> <text> | disk read <sector>\n");
    }
}

// ---- memtest: write a pattern to N pages, read it back, count mismatches ----
static void cmd_memtest(char *args) {
    uint32_t pages = 256;
    char *t = next_token(&args);
    uint32_t max = (uint32_t)((ram_bytes() - STACK_RESERVE - TEST_BASE) / PAGE_SIZE);
    if (t && !parse_uint(t, &pages)) { print("usage: memtest [pages]\n"); return; }
    if (pages == 0 || pages > max) { print("pages must be 1..%u\n", max); return; }

    volatile uint64_t *mem = (volatile uint64_t *)TEST_BASE;
    const uint32_t words = PAGE_SIZE / 8;
    print("memtest: writing %u pages (%u KiB) at 0x%lx\n", pages, pages * 4, (uint64_t)TEST_BASE);

    for (uint32_t p = 0; p < pages; p++)
        for (uint32_t w = 0; w < words; w++)
            mem[(uint64_t)p * words + w] = ((uint64_t)p << 32) ^ w ^ 0xA5A5A5A5A5A5A5A5ull;

    uint32_t errors = 0;
    for (uint32_t p = 0; p < pages; p++)
        for (uint32_t w = 0; w < words; w++)
            if (mem[(uint64_t)p * words + w] != (((uint64_t)p << 32) ^ w ^ 0xA5A5A5A5A5A5A5A5ull))
                errors++;
    print("memtest: %u pages verified, %u errors\n", pages, errors);
}

// ---- memwalk: like memtest, but slow, so the dashboard heatmap visibly sweeps ----
static void cmd_memwalk(char *args) {
    uint32_t pages = 1024;
    char *t = next_token(&args);
    uint32_t max = (uint32_t)((ram_bytes() - STACK_RESERVE - TEST_BASE) / PAGE_SIZE);
    if (t && !parse_uint(t, &pages)) { print("usage: memwalk [pages]\n"); return; }
    if (pages == 0 || pages > max) { print("pages must be 1..%u\n", max); return; }

    volatile uint64_t *mem = (volatile uint64_t *)TEST_BASE;
    print("memwalk: touching %u pages one by one (watch the heatmap)\n", pages);
    for (uint32_t p = 0; p < pages; p++) {
        mem[(uint64_t)p * (PAGE_SIZE / 8)] = p;            // dirty one page
        for (int i = 0; i < 400; i++) (void)inl(PLAT_EXITS); // slow down: each read is a VM exit
    }
    print("memwalk: done\n");
}

static void cmd_info(void) {
    print("RAM        : %u MiB\n", inl(PLAT_MEM_MIB));
    print("disk       : %u sectors\n", inl(DISK_CAPACITY));
    print("VM exits   : %u so far (each one = the guest asking the host for help)\n", inl(PLAT_EXITS));
}

static void cmd_help(void) {
    print("commands:\n"
          "  help                         show this list\n"
          "  echo <text>                  print text\n"
          "  info                         RAM size, disk size, VM exit counter\n"
          "  disk info                    show disk size\n"
          "  disk write <sector> <text>   write text to a sector\n"
          "  disk read <sector>           read a sector back\n"
          "  memtest [pages]              write+verify guest RAM (default 256 pages)\n"
          "  memwalk [pages]              touch pages slowly (for the dashboard heatmap)\n"
          "  halt                         stop the VM\n");
}

void guest_main(void) {
    char line[160];
    print("\nminivm guest shell (64-bit). Type 'help'.\n");

    for (;;) {
        print("minivm> ");
        if (readline(line, sizeof line) < 0) { print("\n"); break; }   // Ctrl-D

        char *p = line;
        char *cmd = next_token(&p);
        if (!cmd) continue;

        if      (!strcmp(cmd, "help"))    cmd_help();
        else if (!strcmp(cmd, "echo"))    print("%s\n", skip_spaces(p));
        else if (!strcmp(cmd, "info"))    cmd_info();
        else if (!strcmp(cmd, "disk"))    cmd_disk(p);
        else if (!strcmp(cmd, "memtest")) cmd_memtest(p);
        else if (!strcmp(cmd, "memwalk")) cmd_memwalk(p);
        else if (!strcmp(cmd, "halt") || !strcmp(cmd, "exit")) break;
        else print("unknown command '%s' (try 'help')\n", cmd);
    }
    print("halting.\n");
}
