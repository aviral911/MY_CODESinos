#include <stdint.h>
#include "kernel.h"
#include "multiboot.h"
#include "pmm.h"
#ifdef PMM_SELFTEST
#include "pmm_test.h"
#endif

extern char _kernel_start[];
extern char _kernel_end[];

/* ---------- port I/O + serial mirror (COM1) ---------- */
static inline void outb(uint16_t port, uint8_t v)
{
    __asm__ volatile ("outb %0, %1" :: "a"(v), "Nd"(port));
}
static inline uint8_t inb(uint16_t port)
{
    uint8_t v;
    __asm__ volatile ("inb %1, %0" : "=a"(v) : "Nd"(port));
    return v;
}

static void serial_putc(char c)
{
    /* bounded wait so a machine without a UART can never hang here */
    for (int spin = 0; spin < 10000 && !(inb(0x3FD) & 0x20); spin++) { }
    outb(0x3F8, (uint8_t)c);
}

static void serial_init(void)
{
    outb(0x3F9, 0x00);  /* no UART interrupts */
    outb(0x3FB, 0x80);  /* DLAB on            */
    outb(0x3F8, 0x01);  /* divisor 1 = 115200 */
    outb(0x3F9, 0x00);
    outb(0x3FB, 0x03);  /* 8N1, DLAB off      */
    outb(0x3FA, 0xC7);  /* FIFO on            */
}

/* ---------- VGA text mode ---------- */
#define VGA_COLS 80
#define VGA_ROWS 25
static volatile uint16_t *vga = (volatile uint16_t *)0xB8000;
static int row = 0, col = 0;

/* The original print() never wrapped or scrolled, so output past row 24 would
 * have been written beyond the 80x25 buffer. PMM statistics need more lines. */
static void vga_scroll(void)
{
    for (int i = 0; i < VGA_COLS * (VGA_ROWS - 1); i++)
        vga[i] = vga[i + VGA_COLS];
    for (int i = VGA_COLS * (VGA_ROWS - 1); i < VGA_COLS * VGA_ROWS; i++)
        vga[i] = 0x0F20;
    row = VGA_ROWS - 1;
}

void print(const char *s)
{
    while (*s) {
        serial_putc(*s);
        if (*s == '\n') { row++; col = 0; }
        else {
            vga[row * VGA_COLS + col] = (uint16_t)(0x0F00 | (uint8_t)*s);
            if (++col >= VGA_COLS) { col = 0; row++; }
        }
        if (row >= VGA_ROWS) vga_scroll();
        s++;
    }
}

void print_dec(uint32_t v)
{
    char buf[11];
    int i = 10;
    buf[i] = '\0';
    do { buf[--i] = (char)('0' + v % 10u); v /= 10u; } while (v);
    print(&buf[i]);
}

void print_hex(uint32_t v)
{
    static const char digits[] = "0123456789ABCDEF";
    char buf[11];
    buf[0] = '0'; buf[1] = 'x';
    for (int i = 0; i < 8; i++)
        buf[2 + i] = digits[(v >> (28 - 4 * i)) & 0xF];
    buf[10] = '\0';
    print(buf);
}

void qemu_exit(int success)
{
    outb(0xF4, success ? 0x10 : 0x11);
}

static void clear(void)
{
    for (int i = 0; i < 80 * 25; i++) vga[i] = 0x0F20;
    row = col = 0;
}

/* ---------- ISR C handler ---------- */
typedef struct {
    uint32_t ds;
    uint32_t edi, esi, ebp, esp, ebx, edx, ecx, eax;
    uint32_t int_no, err_code;
    uint32_t eip, cs, eflags;
} registers_t;

static const char *names[32] = {
    "Divide Error", "Debug", "NMI", "Breakpoint", "Overflow",
    "Bound Range", "Invalid Opcode", "Device Not Available",
    "Double Fault", "Coprocessor Overrun", "Invalid TSS",
    "Segment Not Present", "Stack Fault", "General Protection Fault",
    "Page Fault", "Reserved", "x87 FPU Error", "Alignment Check",
    "Machine Check", "SIMD FP Exception", "Virtualization",
    "Reserved", "Reserved", "Reserved", "Reserved", "Reserved",
    "Reserved", "Reserved", "Reserved", "Reserved", "Security", "Reserved"
};

void isr_handler(registers_t *r)
{
    print("\nEXCEPTION: ");
    if (r->int_no < 32) print(names[r->int_no]);
    print("\nSystem halted.");
    for (;;) __asm__ volatile ("cli; hlt");
}

extern void gdt_init(void);
extern void idt_init(void);

static void print_pages(const char *label, uint32_t pages)
{
    print(label); print_dec(pages); print(" pages ("); print_dec(pages * 4u / 1024u); print(" MiB)\n");
}

static void pmm_bringup(uint32_t magic, const multiboot_info_t *mbi)
{
    pmm_status_t st = pmm_init(magic, mbi, (phys_addr_t)(uintptr_t)_kernel_start,
                               (phys_addr_t)(uintptr_t)_kernel_end);
    if (st != PMM_OK) {
        print("PMM init FAILED: "); print(pmm_strerror(st)); print("\n");
#ifdef PMM_SELFTEST
        qemu_exit(0);
#endif
        return;
    }
    print("PMM initialised\n");
    print_pages("  total:    ", pmm_get_total_pages());
    print_pages("  free:     ", pmm_get_free_pages());
    print_pages("  used:     ", pmm_get_used_pages());
    print_pages("  reserved: ", pmm_get_reserved_pages());
#ifdef PMM_SELFTEST
    {
        int failures = pmm_selftest(magic, mbi, (phys_addr_t)(uintptr_t)_kernel_start,
                                    (phys_addr_t)(uintptr_t)_kernel_end);
        qemu_exit(failures == 0);
        for (;;) __asm__ volatile ("cli; hlt");
    }
#endif
}

void kernel_main(uint32_t magic, const multiboot_info_t *mbi)
{
    serial_init();
    clear();
    print("NEBULA OS booting...\n");
    gdt_init();
    print("GDT loaded\n");
    idt_init();
    print("IDT loaded\n");
    pmm_bringup(magic, mbi);

#ifdef TEST_DIV0
    volatile int a = 5, b = 0;
    volatile int c = a / b;
    (void)c;
#endif
#ifdef TEST_GPF
    __asm__ volatile ("mov $0x28, %%ax; mov %%ax, %%ds" ::: "ax");
#endif
#ifdef TEST_INT3
    __asm__ volatile ("int3");
#endif
#ifdef TEST_UD2
    __asm__ volatile ("ud2");
#endif
    print("Kernel running OK\n");
}
