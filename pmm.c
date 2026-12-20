/*
 * pmm.c - NEBULA-OS bitmap Physical Memory Manager. See pmm.h for the design
 * and assumptions. Freestanding: no libc, no dynamic allocation, no paging.
 */

#include "pmm.h"

_Static_assert(sizeof(void *) == 4, "pmm.c targets 32-bit x86 only");

#define BITMAP_WORDS        (PMM_MAX_FRAMES / 32u)
#define FIRST_MIB_FRAMES    256u                    /* 1 MiB / 4 KiB */
#define ONE_MIB             0x100000ull
#define FOUR_GIB            0x100000000ull
#define LAPIC_BASE          0xFEE00000u             /* memory-mapped local APIC */
#define IOAPIC_BASE         0xFEC00000u             /* memory-mapped I/O APIC   */
#define MAX_STRING_SCAN     1024u                   /* bound for boot-info strings */
#define MAX_MODULES         256u

/* Both bitmaps in one object so their combined extent is a single contiguous
 * range that can be reserved (the PMM must never hand out its own storage). */
static struct {
    uint32_t used[BITMAP_WORDS];        /* 1 = unavailable for allocation        */
    uint32_t reserved[BITMAP_WORDS];    /* 1 = permanently unavailable           */
} maps;

static uint32_t tracked_frames;         /* frames [0, tracked_frames) are managed */
static uint32_t free_frames;
static uint32_t reserved_frames;
static uint32_t search_hint;            /* frame where the next scan starts       */
static int      initialized;

/* ---------------------------------------------------------------------------
 * Bit helpers
 * ------------------------------------------------------------------------- */
static inline int map_test(const uint32_t *m, uint32_t frame)
{
    return (int)((m[frame >> 5] >> (frame & 31u)) & 1u);
}
static inline void map_set(uint32_t *m, uint32_t frame)
{
    m[frame >> 5] |= (1u << (frame & 31u));
}
static inline void map_clear(uint32_t *m, uint32_t frame)
{
    m[frame >> 5] &= ~(1u << (frame & 31u));
}

/* ---------------------------------------------------------------------------
 * Byte range -> frame range conversion. All arithmetic is 64-bit so a region
 * ending at or beyond 4 GiB, or an entry whose addr+len wraps, cannot overflow.
 * Returns 1 and sets [*first,*last) if the range covers at least one frame.
 * ------------------------------------------------------------------------- */
static uint64_t clamped_end(uint64_t start, uint64_t len)
{
    uint64_t end = start + len;
    if (end < start)                    /* wrapped around 2^64 */
        end = UINT64_MAX;
    if (end > FOUR_GIB)
        end = FOUR_GIB;
    return end;
}

/* Outward: every frame that overlaps the range (used for RESERVING). */
static int frames_outward(uint64_t start, uint64_t len, uint32_t *first, uint32_t *last)
{
    uint64_t end;
    if (len == 0 || start >= FOUR_GIB)
        return 0;
    end = clamped_end(start, len);
    *first = (uint32_t)(start >> PMM_PAGE_SHIFT);
    *last  = (uint32_t)((end + PMM_PAGE_SIZE - 1) >> PMM_PAGE_SHIFT);
    return *last > *first;
}

/* Inward: only frames fully inside the range (used for FREEING usable RAM). */
static int frames_inward(uint64_t start, uint64_t len, uint32_t *first, uint32_t *last)
{
    uint64_t end;
    if (len == 0 || start >= FOUR_GIB)
        return 0;
    end = clamped_end(start, len);
    *first = (uint32_t)((start + PMM_PAGE_SIZE - 1) >> PMM_PAGE_SHIFT);
    *last  = (uint32_t)(end >> PMM_PAGE_SHIFT);
    return *last > *first;
}

/* ---------------------------------------------------------------------------
 * Frame state transitions (the ONLY places counters change)
 * ------------------------------------------------------------------------- */
static void frame_make_free(uint32_t frame)
{
    if (map_test(maps.used, frame)) {
        map_clear(maps.used, frame);
        map_clear(maps.reserved, frame);
        free_frames++;
    }
}

static void frame_make_reserved(uint32_t frame)
{
    if (!map_test(maps.reserved, frame)) {
        map_set(maps.reserved, frame);
        reserved_frames++;
    }
    if (!map_test(maps.used, frame)) {
        map_set(maps.used, frame);
        free_frames--;
    }
}

static void reserve_frames(uint32_t first, uint32_t last)
{
    if (last > tracked_frames)
        last = tracked_frames;
    for (uint32_t f = first; f < last; f++)
        frame_make_reserved(f);
}

static void reserve_bytes(uint64_t start, uint64_t len)
{
    uint32_t first, last;
    if (frames_outward(start, len, &first, &last))
        reserve_frames(first, last);
}

/* ---------------------------------------------------------------------------
 * Boot-information parsing
 * ------------------------------------------------------------------------- */

/* Walk the Multiboot memory map. Returns 1 and advances *offset while entries
 * remain, 0 at the end. The map must already have passed validate_mmap(). */
static int mmap_next(const multiboot_info_t *mbi, uint32_t *offset,
                     const multiboot_mmap_entry_t **entry)
{
    if (*offset >= mbi->mmap_length)
        return 0;
    *entry = (const multiboot_mmap_entry_t *)(uintptr_t)(mbi->mmap_addr + *offset);
    *offset += 4u + (*entry)->size;     /* 'size' excludes itself */
    return 1;
}

/* Reject truncated or implausible maps before any state is changed.
 * On success *max_frame is the end (exclusive) of the highest usable frame. */
static int validate_mmap(const multiboot_info_t *mbi, uint32_t *max_frame)
{
    uint32_t offset = 0, top = 0;

    if (mbi->mmap_addr == 0 || mbi->mmap_length == 0)
        return 0;
    if ((uint64_t)mbi->mmap_addr + mbi->mmap_length > FOUR_GIB)
        return 0;

    while (offset < mbi->mmap_length) {
        const multiboot_mmap_entry_t *e;
        uint32_t first, last;

        if (mbi->mmap_length - offset < 4u)
            return 0;
        e = (const multiboot_mmap_entry_t *)(uintptr_t)(mbi->mmap_addr + offset);
        if (e->size < 20u)                                  /* addr+len+type */
            return 0;
        if ((uint64_t)offset + 4u + e->size > mbi->mmap_length)
            return 0;
        if (e->type == MULTIBOOT_MEMORY_AVAILABLE &&
            frames_inward(e->addr, e->len, &first, &last) && last > top)
            top = last;
        offset += 4u + e->size;
    }
    *max_frame = top;
    return top != 0;
}

static uint32_t bounded_strlen(uint32_t addr)
{
    const char *s = (const char *)(uintptr_t)addr;
    uint32_t n = 0;
    while (n < MAX_STRING_SCAN && s[n] != '\0')
        n++;
    return n + 1;                       /* include the terminator */
}

static void reserve_string(uint32_t addr)
{
    if (addr != 0)
        reserve_bytes(addr, bounded_strlen(addr));
}

/* ---------------------------------------------------------------------------
 * Public API
 * ------------------------------------------------------------------------- */
pmm_status_t pmm_init(uint32_t magic, const multiboot_info_t *mbi,
                      phys_addr_t kernel_start, phys_addr_t kernel_end)
{
    uint32_t top = 0;
    uint32_t first, last;

    /* ---- 1. Validate everything first: failure must not touch live state ---- */
    if (mbi == 0)
        return PMM_ERR_NULL;
    if (magic != MULTIBOOT_BOOTLOADER_MAGIC)
        return PMM_ERR_BAD_MAGIC;
    if (kernel_end <= kernel_start)
        return PMM_ERR_BAD_ARG;

    if (mbi->flags & MULTIBOOT_INFO_MEM_MAP) {
        if (!validate_mmap(mbi, &top))
            return PMM_ERR_BAD_MEMMAP;
    } else if (mbi->flags & MULTIBOOT_INFO_MEMORY) {
        /* Coarse fallback: one region starting at 1 MiB, mem_upper KiB long. */
        if (!frames_inward(ONE_MIB, (uint64_t)mbi->mem_upper * 1024u, &first, &last))
            return PMM_ERR_NO_MEMMAP;
        top = last;
    } else {
        return PMM_ERR_NO_MEMMAP;
    }

    if ((mbi->flags & MULTIBOOT_INFO_MODS) && mbi->mods_count != 0) {
        if (mbi->mods_count > MAX_MODULES || mbi->mods_addr == 0 ||
            (uint64_t)mbi->mods_addr + (uint64_t)mbi->mods_count * sizeof(multiboot_module_t) > FOUR_GIB)
            return PMM_ERR_BAD_MEMMAP;
    }

    /* ---- 2. Reset: every frame starts unavailable AND reserved ---- */
    for (uint32_t i = 0; i < BITMAP_WORDS; i++) {
        maps.used[i] = 0xFFFFFFFFu;
        maps.reserved[i] = 0xFFFFFFFFu;
    }
    tracked_frames  = top;
    free_frames     = 0;
    reserved_frames = 0;
    search_hint     = 0;
    initialized     = 0;

    /* ---- 3. Free only what the firmware says is usable RAM ---- */
    if (mbi->flags & MULTIBOOT_INFO_MEM_MAP) {
        uint32_t offset = 0;
        const multiboot_mmap_entry_t *e;
        while (mmap_next(mbi, &offset, &e)) {
            if (e->type == MULTIBOOT_MEMORY_AVAILABLE &&
                frames_inward(e->addr, e->len, &first, &last))
                for (uint32_t f = first; f < last; f++)
                    frame_make_free(f);
        }
    } else {
        if (frames_inward(ONE_MIB, (uint64_t)mbi->mem_upper * 1024u, &first, &last))
            for (uint32_t f = first; f < last; f++)
                frame_make_free(f);
    }

    /* ---- 4. Carve reservations out of the free pool ---- */

    /* 4a. First MiB: real-mode IVT, BIOS data area, EBDA, VGA memory (0xA0000..),
     *     option ROMs, BIOS ROM. Frame 0 is also what keeps address 0 == "failure". */
    reserve_frames(0, FIRST_MIB_FRAMES);

    /* 4b. Everything the firmware did not call usable (reserved, ACPI, NVS, bad
     *     RAM, device memory). They are already unavailable after step 2, but
     *     doing it explicitly also protects against an overlapping "available"
     *     entry having freed part of them in step 3. */
    if (mbi->flags & MULTIBOOT_INFO_MEM_MAP) {
        uint32_t offset = 0;
        const multiboot_mmap_entry_t *e;
        while (mmap_next(mbi, &offset, &e))
            if (e->type != MULTIBOOT_MEMORY_AVAILABLE)
                reserve_bytes(e->addr, e->len);
    }

    /* 4c. Well-known memory-mapped hardware, in case it falls inside tracked RAM. */
    reserve_bytes(LAPIC_BASE, PMM_PAGE_SIZE);
    reserve_bytes(IOAPIC_BASE, PMM_PAGE_SIZE);

    /* 4d. The kernel image (text, data, .bss with stack and these bitmaps). */
    reserve_bytes(kernel_start, (uint64_t)kernel_end - kernel_start);

    /* 4e. The bitmaps themselves (explicit even though they sit inside .bss). */
    reserve_bytes((uint32_t)(uintptr_t)&maps, sizeof maps);

    /* 4f. Bootloader information. The loader may place it in "available" RAM. */
    reserve_bytes((uint32_t)(uintptr_t)mbi, sizeof(multiboot_info_t));
    if (mbi->flags & MULTIBOOT_INFO_MEM_MAP)
        reserve_bytes(mbi->mmap_addr, mbi->mmap_length);
    if (mbi->flags & MULTIBOOT_INFO_CMDLINE)
        reserve_string(mbi->cmdline);
    if (mbi->flags & MULTIBOOT_INFO_BOOT_LOADER)
        reserve_string(mbi->boot_loader_name);
    if ((mbi->flags & MULTIBOOT_INFO_MODS) && mbi->mods_count != 0) {
        const multiboot_module_t *mods = (const multiboot_module_t *)(uintptr_t)mbi->mods_addr;
        reserve_bytes(mbi->mods_addr, (uint64_t)mbi->mods_count * sizeof(multiboot_module_t));
        for (uint32_t i = 0; i < mbi->mods_count; i++) {
            if (mods[i].mod_end > mods[i].mod_start)
                reserve_bytes(mods[i].mod_start, (uint64_t)mods[i].mod_end - mods[i].mod_start);
            reserve_string(mods[i].string);
        }
    }

    /* ---- 5. Finalise ---- */
    reserved_frames = tracked_frames - free_frames;     /* nothing is allocated yet */
    search_hint     = FIRST_MIB_FRAMES;
    initialized     = 1;
    return PMM_OK;
}

phys_addr_t pmm_alloc_page(void)
{
    uint32_t nwords, start;

    if (!initialized || free_frames == 0)
        return 0;

    /* First-fit scan beginning at the hint, one 32-frame word at a time. */
    nwords = (tracked_frames + 31u) >> 5;
    start  = search_hint >> 5;
    if (start >= nwords)
        start = 0;

    for (uint32_t n = 0; n < nwords; n++) {
        uint32_t idx = start + n;
        uint32_t word;
        if (idx >= nwords)
            idx -= nwords;
        word = maps.used[idx];
        if (word == 0xFFFFFFFFu)
            continue;
        {
            uint32_t frame = (idx << 5) + (uint32_t)__builtin_ctz(~word);
            if (frame >= tracked_frames || map_test(maps.reserved, frame))
                continue;               /* cannot happen unless the bitmap is corrupt */
            map_set(maps.used, frame);
            free_frames--;
            search_hint = frame;
            return frame << PMM_PAGE_SHIFT;
        }
    }
    return 0;                           /* counter said free>0 but nothing found */
}

pmm_status_t pmm_free_page(phys_addr_t addr)
{
    uint32_t frame;

    if (!initialized)
        return PMM_ERR_NOT_INIT;
    if (addr & (PMM_PAGE_SIZE - 1u))
        return PMM_ERR_UNALIGNED;
    frame = addr >> PMM_PAGE_SHIFT;
    if (frame >= tracked_frames)
        return PMM_ERR_RANGE;
    if (map_test(maps.reserved, frame))
        return PMM_ERR_RESERVED;        /* includes address 0, kernel, MMIO, ... */
    if (!map_test(maps.used, frame))
        return PMM_ERR_DOUBLE_FREE;

    map_clear(maps.used, frame);
    free_frames++;
    if (frame < search_hint)
        search_hint = frame;            /* keep allocation first-fit */
    return PMM_OK;
}

pmm_status_t pmm_reserve_range(phys_addr_t start, uint32_t length)
{
    uint32_t first, last;
    if (!initialized)
        return PMM_ERR_NOT_INIT;
    if (!frames_outward(start, length, &first, &last))
        return PMM_ERR_RANGE;
    reserve_frames(first, last);
    return PMM_OK;
}

uint32_t pmm_get_total_pages(void)    { return initialized ? tracked_frames : 0; }
uint32_t pmm_get_free_pages(void)     { return initialized ? free_frames : 0; }
uint32_t pmm_get_used_pages(void)     { return initialized ? tracked_frames - free_frames : 0; }
uint32_t pmm_get_reserved_pages(void) { return initialized ? reserved_frames : 0; }

int pmm_is_page_free(phys_addr_t addr)
{
    uint32_t frame = addr >> PMM_PAGE_SHIFT;
    if (!initialized || (addr & (PMM_PAGE_SIZE - 1u)) || frame >= tracked_frames)
        return 0;
    return !map_test(maps.used, frame);
}

int pmm_is_page_reserved(phys_addr_t addr)
{
    uint32_t frame = addr >> PMM_PAGE_SHIFT;
    if (!initialized || (addr & (PMM_PAGE_SIZE - 1u)) || frame >= tracked_frames)
        return 0;
    return map_test(maps.reserved, frame);
}

const uint32_t *pmm_debug_used_bitmap(uint32_t *word_count)
{
    if (word_count)
        *word_count = (tracked_frames + 31u) >> 5;
    return maps.used;
}

void pmm_debug_bitmap_extent(phys_addr_t *start, phys_addr_t *end)
{
    *start = (phys_addr_t)(uintptr_t)&maps;
    *end   = (phys_addr_t)(uintptr_t)&maps + (phys_addr_t)sizeof maps;
}

const char *pmm_strerror(pmm_status_t status)
{
    switch (status) {
    case PMM_OK:              return "ok";
    case PMM_ERR_NULL:        return "null pointer";
    case PMM_ERR_BAD_MAGIC:   return "bad bootloader magic";
    case PMM_ERR_NO_MEMMAP:   return "no memory information from bootloader";
    case PMM_ERR_BAD_MEMMAP:  return "malformed boot information";
    case PMM_ERR_BAD_ARG:     return "invalid argument";
    case PMM_ERR_NOT_INIT:    return "pmm not initialised";
    case PMM_ERR_UNALIGNED:   return "address not page aligned";
    case PMM_ERR_RANGE:       return "address outside managed memory";
    case PMM_ERR_RESERVED:    return "page is reserved";
    case PMM_ERR_DOUBLE_FREE: return "page already free";
    }
    return "unknown error";
}
