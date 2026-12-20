#ifndef PMM_TEST_H
#define PMM_TEST_H

#include <stdint.h>
#include "pmm.h"

/* In-kernel PMM test suite (TEST 1 .. TEST 12). Compiled only with -DPMM_SELFTEST.
 * It re-initialises the PMM itself (TEST 1), so call it after the normal boot-time
 * pmm_init(). Returns the number of FAILED tests (0 = all passed). Results are
 * printed through print(), i.e. VGA and COM1. */
int pmm_selftest(uint32_t magic, const multiboot_info_t *mbi,
                 phys_addr_t kernel_start, phys_addr_t kernel_end);

#endif
