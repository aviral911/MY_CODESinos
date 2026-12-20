/*
 * pmm_test.c - in-kernel self-test for the PMM (TEST 1 .. TEST 12).
 * Built only with -DPMM_SELFTEST. Every verdict is computed by running the code
 * on the booted kernel; nothing is hard-coded.
 */

#include "pmm_test.h"
#include "kernel.h"

extern char __text_start[];     /* from linker.ld: start of .text            */
extern char __text_end[];       /* end of .rodata (all read-only kernel code) */

/* ---- state shared by the tests ---- */
static uint32_t g_magic;
static const multiboot_info_t *g_mbi;
static phys_addr_t g_kstart, g_kend;
static uint32_t base_total, base_free, base_used, base_reserved;
static uint32_t text_sum_at_start;

static phys_addr_t g_five[5];
static phys_addr_t g_many[128];
static uint32_t    g_snapshot[PMM_MAX_FRAMES / 32];

/* ---- tiny test harness ---- */
static int cur_no, cur_ok, passed, failed;
static const char *cur_name;

static void t_begin(int no, const char *name) { cur_no = no; cur_name = name; cur_ok = 1; }

static void t_expect(int cond, const char *what)
{
    if (!cond) {
        cur_ok = 0;
        print("    check failed: ");
        print(what);
        print("\n");
    }
}

static void t_end(void)
{
    print(cur_ok ? "[PASS] TEST " : "[FAIL] TEST ");
    print_dec((uint32_t)cur_no);
    print(": ");
    print(cur_name);
    print("\n");
    if (cur_ok) passed++; else failed++;
}

/* ---- helpers ---- */
static uint32_t checksum(const void *p, uint32_t len)
{
    const volatile uint8_t *b = (const volatile uint8_t *)p;
    uint32_t h = 2166136261u;                       /* FNV-1a */
    for (uint32_t i = 0; i < len; i++)
        h = (h ^ b[i]) * 16777619u;
    return h;
}

static uint32_t text_checksum(void)
{
    return checksum(__text_start, (uint32_t)(__text_end - __text_start));
}

static int overlaps(uint64_t a_start, uint64_t a_len, uint64_t b_start, uint64_t b_len)
{
    return a_start < b_start + b_len && b_start < a_start + a_len;
}

/* Is the whole page inside a region the firmware reported as available RAM? */
static int in_available_ram(phys_addr_t page)
{
    uint32_t offset = 0;
    if (!(g_mbi->flags & MULTIBOOT_INFO_MEM_MAP))
        return page >= 0x100000u &&
               (uint64_t)page + PMM_PAGE_SIZE <= 0x100000ull + (uint64_t)g_mbi->mem_upper * 1024u;
    while (offset < g_mbi->mmap_length) {
        const multiboot_mmap_entry_t *e =
            (const multiboot_mmap_entry_t *)(uintptr_t)(g_mbi->mmap_addr + offset);
        if (e->type == MULTIBOOT_MEMORY_AVAILABLE &&
            page >= e->addr && (uint64_t)page + PMM_PAGE_SIZE <= e->addr + e->len)
            return 1;
        offset += 4u + e->size;
    }
    return 0;
}

/* A page the PMM is allowed to hand out: aligned, above 1 MiB, real RAM, and not
 * overlapping the kernel image, the bitmaps, or the bootloader structures. */
static int page_is_legal(phys_addr_t page)
{
    phys_addr_t bm_start, bm_end;
    pmm_debug_bitmap_extent(&bm_start, &bm_end);
    if (page & (PMM_PAGE_SIZE - 1u)) return 0;
    if (page < 0x100000u) return 0;
    if (!in_available_ram(page)) return 0;
    if (overlaps(page, PMM_PAGE_SIZE, g_kstart, (uint64_t)g_kend - g_kstart)) return 0;
    if (overlaps(page, PMM_PAGE_SIZE, bm_start, bm_end - bm_start)) return 0;
    if (overlaps(page, PMM_PAGE_SIZE, (uint32_t)(uintptr_t)g_mbi, sizeof *g_mbi)) return 0;
    if ((g_mbi->flags & MULTIBOOT_INFO_MEM_MAP) &&
        overlaps(page, PMM_PAGE_SIZE, g_mbi->mmap_addr, g_mbi->mmap_length)) return 0;
    return 1;
}

static void fill_page(phys_addr_t page, uint8_t pattern)
{
    volatile uint8_t *p = (volatile uint8_t *)(uintptr_t)page;
    for (uint32_t i = 0; i < PMM_PAGE_SIZE; i++) p[i] = pattern;
}

static int page_has_pattern(phys_addr_t page, uint8_t pattern)
{
    const volatile uint8_t *p = (const volatile uint8_t *)(uintptr_t)page;
    for (uint32_t i = 0; i < PMM_PAGE_SIZE; i++)
        if (p[i] != pattern) return 0;
    return 1;
}

static uint32_t bitmap_hash(void)
{
    uint32_t words;
    const uint32_t *map = pmm_debug_used_bitmap(&words);
    return checksum(map, words * 4u);
}

static int counters_consistent(void)
{
    return pmm_get_free_pages() + pmm_get_used_pages() == pmm_get_total_pages();
}

/* Exhaustion run (TEST 10) results, consumed by TEST 11. */
static uint32_t ex_count, ex_illegal;
static phys_addr_t ex_first_illegal;

/* ======================================================================== */

static void test1_init(void)
{
    uint32_t f_before = pmm_get_free_pages(), t_before = pmm_get_total_pages();
    t_begin(1, "initialize PMM");

    t_expect(pmm_init(0xDEADBEEFu, g_mbi, g_kstart, g_kend) == PMM_ERR_BAD_MAGIC, "bad magic rejected");
    t_expect(pmm_init(g_magic, 0, g_kstart, g_kend) == PMM_ERR_NULL, "NULL boot info rejected");
    t_expect(pmm_init(g_magic, g_mbi, g_kend, g_kstart) == PMM_ERR_BAD_ARG, "inverted kernel range rejected");
    t_expect(pmm_get_free_pages() == f_before && pmm_get_total_pages() == t_before,
             "failed init left live state untouched");

    t_expect(pmm_init(g_magic, g_mbi, g_kstart, g_kend) == PMM_OK, "valid init succeeds");
    base_total = pmm_get_total_pages();
    base_free = pmm_get_free_pages();
    base_used = pmm_get_used_pages();
    base_reserved = pmm_get_reserved_pages();
    t_expect(base_total > 0 && base_free > 0, "total and free pages are non-zero");
    t_expect(counters_consistent(), "free + used == total");
    t_expect(base_used == base_reserved, "nothing allocated yet: used == reserved");
    t_expect(pmm_is_page_reserved(0) && !pmm_is_page_free(0), "frame 0 reserved");
    t_expect(pmm_is_page_reserved(0xB8000) && !pmm_is_page_free(0xB8000), "VGA text buffer reserved");
    t_end();
}

static void test2_alloc_one(void)
{
    phys_addr_t p;
    t_begin(2, "allocate one page");
    p = pmm_alloc_page();
    t_expect(p != 0, "allocation succeeded");
    t_expect((p & 0xFFFu) == 0, "page aligned");
    t_expect(page_is_legal(p), "page is legal RAM outside kernel/boot data");
    t_expect(pmm_get_free_pages() == base_free - 1, "free count dropped by 1");
    t_expect(pmm_get_used_pages() == base_used + 1, "used count rose by 1");
    t_expect(!pmm_is_page_free(p), "page marked in use");
    t_expect(pmm_free_page(p) == PMM_OK, "page can be freed again");
    t_expect(pmm_get_free_pages() == base_free, "free count restored");
    t_end();
}

static void test3_alloc_five(void)
{
    t_begin(3, "allocate five pages");
    for (int i = 0; i < 5; i++) {
        g_five[i] = pmm_alloc_page();
        t_expect(g_five[i] != 0 && page_is_legal(g_five[i]), "page valid");
    }
    t_expect(pmm_get_free_pages() == base_free - 5, "free count dropped by 5");
    t_end();
}

static void test4_unique(void)
{
    int dup = 0;
    t_begin(4, "multiple allocations return unique addresses");
    for (int i = 0; i < 128; i++) {
        g_many[i] = pmm_alloc_page();
        t_expect(g_many[i] != 0 && page_is_legal(g_many[i]), "page valid");
    }
    for (int i = 0; i < 5; i++)
        for (int j = i + 1; j < 5; j++)
            if (g_five[i] == g_five[j]) dup++;
    for (int i = 0; i < 128; i++) {
        for (int j = 0; j < 5; j++)
            if (g_many[i] == g_five[j]) dup++;
        for (int j = i + 1; j < 128; j++)
            if (g_many[i] == g_many[j]) dup++;
    }
    t_expect(dup == 0, "no duplicate addresses among 133 live pages");
    t_expect(pmm_get_free_pages() == base_free - 133, "free count dropped by 133");
    t_end();
}

static void test5_free(void)
{
    t_begin(5, "free allocated pages");
    for (int i = 0; i < 5; i++)
        t_expect(pmm_free_page(g_five[i]) == PMM_OK, "free of five-set page ok");
    for (int i = 0; i < 128; i++)
        t_expect(pmm_free_page(g_many[i]) == PMM_OK, "free of many-set page ok");
    t_end();
}

static void test6_counters(void)
{
    t_begin(6, "free/used counters match baseline");
    t_expect(pmm_get_free_pages() == base_free, "free == baseline");
    t_expect(pmm_get_used_pages() == base_used, "used == baseline");
    t_expect(pmm_get_total_pages() == base_total, "total unchanged");
    t_expect(pmm_get_reserved_pages() == base_reserved, "reserved unchanged");
    t_expect(counters_consistent(), "free + used == total");
    t_end();
}

static void test7_realloc(void)
{
    phys_addr_t p, q;
    t_begin(7, "allocate, free, and allocate the same page again");
    p = pmm_alloc_page();
    t_expect(p != 0, "first allocation");
    t_expect(pmm_free_page(p) == PMM_OK, "free");
    q = pmm_alloc_page();
    t_expect(q == p, "first-fit returns the page that was just freed");
    t_expect(pmm_free_page(q) == PMM_OK, "free again");
    t_expect(pmm_get_free_pages() == base_free, "counters back at baseline");
    t_end();
}

static void test8_double_free(void)
{
    phys_addr_t p;
    uint32_t free_after_first, hash_after_first;
    t_begin(8, "double free is detected and harmless");
    p = pmm_alloc_page();
    t_expect(p != 0, "allocation");
    t_expect(pmm_free_page(p) == PMM_OK, "first free ok");
    free_after_first = pmm_get_free_pages();
    hash_after_first = bitmap_hash();
    t_expect(pmm_free_page(p) == PMM_ERR_DOUBLE_FREE, "second free reports PMM_ERR_DOUBLE_FREE");
    t_expect(pmm_get_free_pages() == free_after_first, "free count not incremented twice");
    t_expect(bitmap_hash() == hash_after_first, "bitmap unchanged by rejected free");
    t_expect(pmm_is_page_free(p), "page still free (not corrupted)");
    t_end();
}

static void test9_invalid_free(void)
{
    uint32_t f = pmm_get_free_pages(), u = pmm_get_used_pages(), h = bitmap_hash();
    phys_addr_t bm_s, bm_e, last = (base_total - 1) << PMM_PAGE_SHIFT;
    t_begin(9, "invalid and unaligned frees are rejected");

    t_expect(pmm_free_page(0x200001u) == PMM_ERR_UNALIGNED, "off by one byte");
    t_expect(pmm_free_page(0x200800u) == PMM_ERR_UNALIGNED, "half page offset");
    t_expect(pmm_free_page(0xFFFFFFFFu) == PMM_ERR_UNALIGNED, "0xFFFFFFFF");
    t_expect(pmm_free_page(0) == PMM_ERR_RESERVED, "address 0");
    t_expect(pmm_free_page(0xB8000u) == PMM_ERR_RESERVED, "VGA memory");
    t_expect(pmm_free_page(g_kstart & ~0xFFFu) == PMM_ERR_RESERVED, "first kernel page");
    t_expect(pmm_free_page((g_kend - 1) & ~0xFFFu) == PMM_ERR_RESERVED, "last kernel page");
    pmm_debug_bitmap_extent(&bm_s, &bm_e);
    t_expect(pmm_free_page(bm_s & ~0xFFFu) == PMM_ERR_RESERVED, "PMM bitmap storage");
    t_expect(pmm_free_page((uint32_t)(uintptr_t)g_mbi & ~0xFFFu) == PMM_ERR_RESERVED, "boot info page");
    if (base_total < PMM_MAX_FRAMES) {
        t_expect(pmm_free_page(base_total << PMM_PAGE_SHIFT) == PMM_ERR_RANGE, "first frame past RAM");
        t_expect(pmm_free_page(0xFFFFF000u) == PMM_ERR_RANGE, "top of 4 GiB space");
    }
    if (pmm_is_page_free(last))
        t_expect(pmm_free_page(last) == PMM_ERR_DOUBLE_FREE, "never-allocated free page");

    t_expect(pmm_get_free_pages() == f && pmm_get_used_pages() == u, "counters unchanged by all rejected frees");
    t_expect(bitmap_hash() == h, "bitmap unchanged by all rejected frees");
    t_end();
}

static void test10_exhaust(void)
{
    /* Each allocated page stores a link to the previous one in its own first
     * word, so the whole set can be returned without any extra memory. */
    phys_addr_t head = 0, p;
    uint32_t returned = 0;
    t_begin(10, "exhaust memory and fail safely");

    ex_count = ex_illegal = 0;
    while ((p = pmm_alloc_page()) != 0) {
        if (!page_is_legal(p)) {
            if (ex_illegal == 0) ex_first_illegal = p;
            ex_illegal++;
            /* never touch a page we should not own; stop to avoid damage */
            pmm_free_page(p);
            break;
        }
        *(volatile uint32_t *)(uintptr_t)p = head;
        head = p;
        ex_count++;
    }
    t_expect(ex_illegal == 0, "no illegal page handed out while exhausting");
    t_expect(ex_count == base_free, "got exactly as many pages as were free");
    t_expect(pmm_get_free_pages() == 0, "free count is 0");
    t_expect(pmm_alloc_page() == 0, "allocation 1 after exhaustion fails");
    t_expect(pmm_alloc_page() == 0, "allocation 2 after exhaustion fails");
    t_expect(pmm_alloc_page() == 0, "allocation 3 after exhaustion fails");
    t_expect(pmm_get_free_pages() == 0 && counters_consistent(), "failed allocs did not disturb counters");

    while (head != 0) {                              /* a duplicate would be reported as double free */
        phys_addr_t next = *(volatile uint32_t *)(uintptr_t)head;
        if (pmm_free_page(head) != PMM_OK) { t_expect(0, "free during teardown"); break; }
        returned++;
        head = next;
    }
    t_expect(returned == ex_count, "every page returned exactly once (all unique)");
    t_expect(pmm_get_free_pages() == base_free, "free count restored after teardown");
    p = pmm_alloc_page();
    t_expect(p != 0, "allocation works again after teardown");
    if (p != 0)
        t_expect(pmm_free_page(p) == PMM_OK, "that page can be returned");
    t_expect(pmm_get_free_pages() == base_free, "free count still at baseline");
    t_end();
}

static void test11_reserved(void)
{
    phys_addr_t bm_s, bm_e, pg;
    int bad = 0;
    t_begin(11, "reserved memory is never allocated");

    t_expect(ex_count > 0, "exhaustion run produced data");
    t_expect(ex_illegal == 0, "all pages from the exhaustion run were legal");
    if (ex_illegal) { print("    first illegal page: "); print_hex(ex_first_illegal); print("\n"); }

    for (pg = g_kstart & ~0xFFFu; pg < g_kend; pg += PMM_PAGE_SIZE)
        if (!pmm_is_page_reserved(pg) || pmm_is_page_free(pg)) bad++;
    t_expect(bad == 0, "every kernel-image page is reserved");

    pmm_debug_bitmap_extent(&bm_s, &bm_e);
    bad = 0;
    for (pg = bm_s & ~0xFFFu; pg < bm_e; pg += PMM_PAGE_SIZE)
        if (!pmm_is_page_reserved(pg)) bad++;
    t_expect(bad == 0, "every PMM-bitmap page is reserved");

    bad = 0;
    for (pg = 0; pg < 0x100000u; pg += PMM_PAGE_SIZE)
        if (!pmm_is_page_reserved(pg) || pmm_is_page_free(pg)) bad++;
    t_expect(bad == 0, "entire first MiB is reserved");

    t_expect(pmm_is_page_reserved((uint32_t)(uintptr_t)g_mbi & ~0xFFFu), "boot-info page is reserved");
    t_expect(pmm_is_page_reserved(g_mbi->mmap_addr & ~0xFFFu), "memory-map page is reserved");
    t_end();
}

static void test12_no_corruption(void)
{
    phys_addr_t a, b, c, d;
    uint32_t words, i, hash_text_now;
    const uint32_t *map = pmm_debug_used_bitmap(&words);
    t_begin(12, "allocation and free do not corrupt other memory");

    for (i = 0; i < words; i++) g_snapshot[i] = map[i];

    a = pmm_alloc_page(); b = pmm_alloc_page(); c = pmm_alloc_page();
    t_expect(a && b && c, "three allocations");
    fill_page(a, 0xA5); fill_page(b, 0x5A); fill_page(c, 0xC3);
    t_expect(page_has_pattern(a, 0xA5) && page_has_pattern(b, 0x5A) && page_has_pattern(c, 0xC3),
             "patterns written to neighbouring pages are independent");

    t_expect(pmm_free_page(a) == PMM_OK && pmm_free_page(c) == PMM_OK, "free outer pages");
    t_expect(page_has_pattern(b, 0x5A), "middle page still intact after freeing its neighbours");

    d = pmm_alloc_page();
    t_expect(d != 0 && d != b, "re-allocation does not return the live page");
    if (d) fill_page(d, 0x77);
    t_expect(page_has_pattern(b, 0x5A), "middle page intact after new allocation and write");

    /* Bitmap must differ from the snapshot ONLY in the frames b and d. */
    {
        int unexpected = 0;
        for (i = 0; i < words; i++) {
            uint32_t expect = g_snapshot[i];
            if ((b >> 17) == i) expect |= 1u << ((b >> 12) & 31u);
            if (d && (d >> 17) == i) expect |= 1u << ((d >> 12) & 31u);
            if (map[i] != expect) unexpected++;
        }
        t_expect(unexpected == 0, "no bitmap bit changed except those of the live pages");
    }

    t_expect(pmm_free_page(b) == PMM_OK, "free middle page");
    if (d) t_expect(pmm_free_page(d) == PMM_OK, "free new page");
    {
        int diff = 0;
        for (i = 0; i < words; i++) if (map[i] != g_snapshot[i]) diff++;
        t_expect(diff == 0, "bitmap identical to snapshot after everything is freed");
    }
    hash_text_now = text_checksum();
    t_expect(hash_text_now == text_sum_at_start, "kernel .text/.rodata unchanged by the whole suite");
    t_expect(pmm_get_free_pages() == base_free, "free count at baseline");
    t_end();
}

int pmm_selftest(uint32_t magic, const multiboot_info_t *mbi,
                 phys_addr_t kernel_start, phys_addr_t kernel_end)
{
    g_magic = magic; g_mbi = mbi; g_kstart = kernel_start; g_kend = kernel_end;
    passed = failed = 0;
    text_sum_at_start = text_checksum();

    print("\n=== PMM SELFTEST ===\n");
    test1_init();
    test2_alloc_one();
    test3_alloc_five();
    test4_unique();
    test5_free();
    test6_counters();
    test7_realloc();
    test8_double_free();
    test9_invalid_free();
    test10_exhaust();
    test11_reserved();
    test12_no_corruption();

    print("=== PMM SELFTEST: ");
    print_dec((uint32_t)passed);
    print(" passed, ");
    print_dec((uint32_t)failed);
    print(" failed ===\n");
    return failed;
}
