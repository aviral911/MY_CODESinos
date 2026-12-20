#ifndef PMM_H
#define PMM_H

/*
 * NEBULA-OS Physical Memory Manager (PMM)
 *
 * Bitmap allocator for 4 KiB physical frames on 32-bit x86.
 *
 * ASSUMPTIONS (also listed in README.md):
 *   1. The CPU is in 32-bit protected mode with paging DISABLED, or paging is
 *      identity-mapping all RAM the PMM is asked to touch. pmm_init() reads the
 *      Multiboot structures through their physical addresses.
 *   2. Boot information is Multiboot 1. A BIOS-style memory map (flag bit 6) is
 *      preferred; mem_upper (flag bit 0) is a coarse fallback.
 *   3. Only physical addresses below 4 GiB are managed (32-bit phys_addr_t).
 *      RAM above 4 GiB is ignored.
 *   4. Single CPU, interrupts do not allocate. There is NO locking.
 *   5. Frame 0 and the whole first MiB are permanently reserved, therefore
 *      physical address 0 is never a valid allocation and doubles as the
 *      "out of memory / failure" return value of pmm_alloc_page().
 *   6. The bitmaps live in the kernel's .bss (no dynamic allocation) and are
 *      sized for the full 4 GiB space: 2 x 128 KiB.
 *
 * DESIGN
 *   used bitmap     : bit set = frame is not available for allocation
 *                     (reserved by firmware/kernel OR currently allocated).
 *   reserved bitmap : bit set = frame is permanently unavailable. A frame in this
 *                     bitmap can never be handed out and can never be freed, which
 *                     stops a stray pmm_free_page() from putting kernel memory
 *                     into the free pool.
 *   Invariants (checked by the self-test):
 *       free + used == total
 *       used == reserved + allocated
 */

#include <stdint.h>
#include "multiboot.h"

#define PMM_PAGE_SIZE   4096u
#define PMM_PAGE_SHIFT  12u
#define PMM_MAX_FRAMES  (1u << 20)              /* 4 GiB / 4 KiB */

typedef uint32_t phys_addr_t;

typedef enum {
    PMM_OK              =  0,
    PMM_ERR_NULL        = -1,   /* NULL boot-info pointer                        */
    PMM_ERR_BAD_MAGIC   = -2,   /* not a Multiboot 1 handoff                     */
    PMM_ERR_NO_MEMMAP   = -3,   /* bootloader gave no usable memory information  */
    PMM_ERR_BAD_MEMMAP  = -4,   /* memory map malformed (truncated, bad size...) */
    PMM_ERR_BAD_ARG     = -5,   /* e.g. kernel_end <= kernel_start               */
    PMM_ERR_NOT_INIT    = -6,
    PMM_ERR_UNALIGNED   = -7,   /* address not a multiple of 4 KiB               */
    PMM_ERR_RANGE       = -8,   /* frame outside the range the PMM tracks        */
    PMM_ERR_RESERVED    = -9,   /* frame is permanently reserved                 */
    PMM_ERR_DOUBLE_FREE = -10   /* frame is already free                         */
} pmm_status_t;

/* Initialise from the Multiboot handoff.
 *   magic, mbi             : values received in EAX/EBX at boot
 *   kernel_start/kernel_end: physical extent of the kernel image incl. .bss
 * All arguments are validated BEFORE any internal state is modified, so a failed
 * call leaves a previously initialised PMM untouched. Calling again after a
 * success re-initialises from scratch (every allocation is forgotten). */
pmm_status_t pmm_init(uint32_t magic, const multiboot_info_t *mbi,
                      phys_addr_t kernel_start, phys_addr_t kernel_end);

/* Allocate one 4 KiB frame. Returns its physical address, or 0 on failure
 * (out of memory or PMM not initialised). The frame's contents are NOT cleared. */
phys_addr_t pmm_alloc_page(void);

/* Return a frame obtained from pmm_alloc_page(). Never modifies state on error. */
pmm_status_t pmm_free_page(phys_addr_t addr);

/* Permanently remove [start, start+length) from the allocatable pool (rounded
 * outward to whole frames). For later users, e.g. paging structures that must
 * not be recycled. Frames already allocated become reserved. */
pmm_status_t pmm_reserve_range(phys_addr_t start, uint32_t length);

/* Statistics (all in 4 KiB pages). */
uint32_t pmm_get_total_pages(void);      /* frames from 0 up to the end of RAM   */
uint32_t pmm_get_free_pages(void);
uint32_t pmm_get_used_pages(void);       /* reserved + allocated                 */
uint32_t pmm_get_reserved_pages(void);   /* permanently unavailable              */

/* Queries. Return 0 for any invalid / unaligned / out-of-range address. */
int pmm_is_page_free(phys_addr_t addr);
int pmm_is_page_reserved(phys_addr_t addr);

/* Read-only view of the used bitmap, for diagnostics and the self-test. */
const uint32_t *pmm_debug_used_bitmap(uint32_t *word_count);
/* Physical extent of the PMM's own bitmap storage (inclusive start, exclusive end). */
void pmm_debug_bitmap_extent(phys_addr_t *start, phys_addr_t *end);

const char *pmm_strerror(pmm_status_t status);

#endif
