#ifndef KERNEL_H
#define KERNEL_H

#include <stdint.h>

/* Console output (VGA text mode, mirrored to COM1 for headless QEMU runs). */
void print(const char *s);
void print_dec(uint32_t value);
void print_hex(uint32_t value);          /* prints 0x%08X */

/* Terminate QEMU through the isa-debug-exit device (iobase 0xF4).
 * success -> QEMU exit status 33, failure -> 35. Harmless no-op on real
 * hardware / when the device is absent; the caller must still halt afterwards. */
void qemu_exit(int success);

#endif
