# NEBULA-OS-
# NEBULA OS - Personal Development Archive

This repository contains my individual contributions and development work for the NEBULA OS project.

## Purpose
To maintain a transparent record of my original implementations, development progress, and individual technical contributions.

## Contents
- Kernel development
- Global Descriptor Table (GDT)
- Interrupt Descriptor Table (IDT)
- Physical Memory Manager (PMM)
- VGA Text Mode
- Shell and CLI development

## Note
This repository serves as a personal development archive. The main integrated project is maintained separately in the team repository.

**Developer:** Aviral Pandey










A small 32-bit x86 hobby kernel: VGA text output, GDT, IDT/exception handling, and a bitmap Physical Memory Manager.

> `final_CLI.c` and `protypeinterface.c` are hosted Windows console programs (they include `<windows.h>` / `<direct.h>`). They are **not** part of the kernel and are not built by the Makefile.

## Source layout

| File | Purpose |
|------|---------|
| `boot.asm` | Multiboot 1 header and `_start`; calls `kernel_main(magic, mbi)` |
| `interrupts.asm` | `gdt_flush`, `idt_load`, the 32 ISR stubs and `isr_stub_table` |
| `linker.ld` | Loads the kernel at 1 MiB; exports `_kernel_start` / `_kernel_end` |
| `kernel.c`, `kernel.h` | VGA + COM1 console, exception handler, `kernel_main` |
| `gdt.c`, `idt.c` | GDT / IDT setup (unchanged) |
| `multiboot.h` | Multiboot 1 boot-information structures |
| `pmm.h`, `pmm.c` | Physical Memory Manager |
| `pmm_test.h`, `pmm_test.c` | In-kernel PMM test suite (built only with `-DPMM_SELFTEST`) |
| `Makefile` | `make`, `make run`, `make test`, `make test-exc`, `make clean` |

### Build-infrastructure note
`boot.asm`, `interrupts.asm`, `linker.ld` and the Makefile were **not in the repository**, although `gdt.c`, `idt.c` and `kernel.c` reference symbols only they can define (`gdt_flush`, `idt_load`, `isr_stub_table`, the entry point). They were written for this branch to match the C code (the register layout pushed by `interrupts.asm` matches `registers_t` in `kernel.c`). Multiboot 1 was chosen because `qemu -kernel` and GRUB both load it directly. **If you have working local versions of these files, diff them against these before merging.**

## Build and run

Tested toolchain: Ubuntu 24.04, gcc 13.3 (`-m32`, no multilib or cross compiler needed), nasm 2.16.01, GNU ld 2.42, QEMU 8.2.2. The Makefile uses POSIX shell; on Windows use WSL2.

```sh
sudo apt install build-essential nasm qemu-system-x86
make            # build/nebula.elf
make run        # boot in a QEMU window; console output is mirrored to this terminal
make test       # build with -DPMM_SELFTEST, boot headless, run the 12 PMM tests
make test-exc   # boot DIV0 / GPF / INT3 / UD2 builds, check the exception handler output
```

The equivalent raw command for `make run` is `qemu-system-i386 -kernel build/nebula.elf -serial stdio`.

## Boot sequence

1. QEMU/GRUB loads the ELF at 1 MiB and jumps to `_start` with `EAX = 0x2BADB002`, `EBX = &multiboot_info`.
2. `kernel_main` initialises the serial port and screen, then GDT, then IDT.
3. `pmm_init()` builds the allocator from the Multiboot memory map and prints statistics.
4. With `-DPMM_SELFTEST` the 12 tests run and QEMU exits (status 33 = pass, 35 = fail).
5. The kernel continues and prints `Kernel running OK`.

Paging is **not** enabled by this branch; it is not required for the PMM.

## PMM design

### Bitmaps
Physical memory is divided into 4 KiB frames (frame *n* = bytes `n*4096 .. n*4096+4095`). Two static bitmaps (1 bit per frame, 128 KiB each, sized for the full 4 GiB, living in `.bss`, so no dynamic allocation):

* **used** — 1 = not available for allocation (reserved *or* currently allocated).
* **reserved** — 1 = permanently unavailable. A reserved frame can never be allocated *and can never be freed*, so a buggy `pmm_free_page(kernel_page)` cannot push kernel memory into the free pool.

Invariants (asserted by the tests): `free + used == total` and `used == reserved + allocated`.

### Initialisation (`pmm_init`)
1. **Validate first.** Magic, pointers, kernel range, and the entire memory map (entry sizes, truncation, overflow) are checked *before* any state changes, so a failed call leaves a working PMM untouched.
2. Mark every frame used and reserved.
3. For each map entry of type *available*, free only the frames **fully inside** it (range rounded inward). All range maths is 64-bit, clamped to 4 GiB, so entries that wrap or lie above 4 GiB cannot overflow.
4. Reserve (rounded **outward**):
   * the first MiB (real-mode IVT, BIOS data, EBDA, VGA memory, ROMs) — this also makes physical address 0 permanently invalid, so `0` is the failure return of `pmm_alloc_page()`;
   * every non-available map entry (reserved, ACPI, NVS, bad RAM, device memory) — explicitly, in case an overlapping "available" entry freed part of it;
   * the local APIC and I/O APIC pages;
   * the kernel image `[_kernel_start, _kernel_end)` including `.bss` (stack);
   * the PMM bitmaps themselves;
   * Multiboot structures: the info block, the memory-map buffer, command line, boot-loader name, module table, each module and its string.
5. If the loader gave no memory map, fall back to a single region from 1 MiB of length `mem_upper` KiB; if neither exists, `pmm_init` fails with `PMM_ERR_NO_MEMMAP`.

### Allocation (`pmm_alloc_page`)
First-fit scan, one 32-frame word at a time, starting at a *hint* (the last allocated frame, lowered on free). The first zero bit is located with `ctz`, set, and the free counter decremented. Returns the physical address, or `0` when memory is exhausted or the PMM is uninitialised. The page is **not** zeroed.

### Deallocation (`pmm_free_page`)
Checked in this order, with no state change on any error: initialised → page-aligned (`PMM_ERR_UNALIGNED`) → inside tracked RAM (`PMM_ERR_RANGE`) → not reserved (`PMM_ERR_RESERVED`) → currently allocated (`PMM_ERR_DOUBLE_FREE`). Only then is the bit cleared.

### API summary
```c
pmm_status_t pmm_init(uint32_t magic, const multiboot_info_t *mbi,
                      phys_addr_t kernel_start, phys_addr_t kernel_end);
phys_addr_t  pmm_alloc_page(void);                 /* 0 on failure */
pmm_status_t pmm_free_page(phys_addr_t addr);
pmm_status_t pmm_reserve_range(phys_addr_t start, uint32_t length);
uint32_t pmm_get_total_pages(void);  uint32_t pmm_get_free_pages(void);
uint32_t pmm_get_used_pages(void);   uint32_t pmm_get_reserved_pages(void);
int pmm_is_page_free(phys_addr_t);   int pmm_is_page_reserved(phys_addr_t);
const char *pmm_strerror(pmm_status_t);
```

### Assumptions
1. 32-bit protected mode, paging **off** (or all RAM identity-mapped); Multiboot structures are read by physical address.
2. Multiboot 1 handoff; a real memory map is expected, `mem_upper` is only a fallback.
3. Only physical memory below 4 GiB is managed.
4. Single CPU, no allocation from interrupt handlers; **no locking**.
5. Boot information stays reserved forever; copy anything you need out of it before reusing that memory.

## Tests

`make test` runs `pmm_test.c` inside the booted kernel. Each test's verdict is computed at run time.

| # | Test |
|---|------|
| 1 | Initialise PMM (also: bad magic, NULL, inverted kernel range rejected and leave state untouched) |
| 2 | Allocate one page (aligned, legal RAM, counters, free it again) |
| 3 | Allocate five pages |
| 4 | 128 further allocations; all 133 live addresses unique |
| 5 | Free all of them |
| 6 | Free/used/total/reserved counters back at baseline; `free + used == total` |
| 7 | Allocate, free, allocate again returns the same page |
| 8 | Double free returns `PMM_ERR_DOUBLE_FREE`; counters and bitmap unchanged |
| 9 | Unaligned, out-of-range, address 0, VGA, kernel, bitmap and boot-info frees all rejected; counters and bitmap hash unchanged |
| 10 | Exhaust all RAM, check exact count, three further allocs fail, free everything back (a duplicate would surface as a double free) |
| 11 | Every page handed out in test 10 is inside available RAM and outside kernel/bitmap/boot data; kernel, bitmap and first-MiB frames are reserved |
| 12 | Patterns in neighbouring pages stay intact; bitmap differs from a snapshot only in the live frames; `.text/.rodata` checksum unchanged by the whole suite |

### Actual results (run 2026-12-20, QEMU 8.2.2 `qemu-system-i386`, `-m 128M`, TCG)
```
PMM initialised
  total:    32736 pages (127 MiB)
  free:     32373 pages (126 MiB)      <- selftest build; normal build: 32408 free
  used:     363 pages (1 MiB)
  reserved: 363 pages (1 MiB)

[PASS] TEST 1 .. [PASS] TEST 12
=== PMM SELFTEST: 12 passed, 0 failed ===      (QEMU exit status 33)
```
Additional runs, all `12 passed, 0 failed`: `-m 16M`, `64M`, `512M`, `2048M`, `3500M`, `4096M`.
`make test-exc`: `TEST_DIV0`, `TEST_GPF`, `TEST_INT3`, `TEST_UD2` all reach the original handler.

**How the tests were checked for sensitivity:** six deliberately broken copies of `pmm.c` (reserved-check removed, double-free check removed, kernel not reserved, alloc not setting its bit, first MiB not reserved, alignment check removed) were each built and run; all six made the suite fail, in the tests expected. This was done on throw-away copies and is not part of the repo.

Also exercised ad hoc on throw-away copies (not in the repo): the `mem_upper` fallback path (12/12 pass) and a truncated memory map (rejected with "malformed boot information", exit status 35).

## Known limitations
* Only tested under QEMU (TCG) with `-kernel` Multiboot loading. **Not tested on real hardware or via GRUB**, so non-trivial loader behaviour (modules, large maps) is exercised only by code review and the ad hoc checks above.
* Memory above 4 GiB is ignored (QEMU `-m 4096M` therefore tracks ~3 GiB); no PAE.
* The first MiB is never used, even the usable parts below 640 KiB.
* No multi-page / physically contiguous allocation, no DMA zones, no NUMA.
* No locking; not safe against allocation from interrupt context or SMP.
* Pages are not zeroed on allocation or free.
* `pmm_init` expects the Multiboot structures to be readable at their physical addresses; it must run before paging is enabled (or with identity mapping).
* `print()` in `kernel.c` was changed to wrap at column 80, scroll, and mirror to COM1; the original wrote past the screen buffer after 25 lines. Serial output waits are bounded so a machine without a UART does not hang.
* `kernel_main` now takes `(uint32_t magic, const multiboot_info_t *)`.

## Integrating paging (for Shashwat)
* Call order must stay: `gdt_init` → `idt_init` → `pmm_init` → paging. **Never call `pmm_init` or `pmm_selftest` after enabling paging** (they read/write physical addresses directly).
* Get page-directory / page-table frames from `pmm_alloc_page()`. The result is a *physical* address and the frame is **not zeroed** — clear it before use as a page table.
* Identity-map at least the kernel image (`_kernel_start`..`_kernel_end`, which contains the PMM bitmaps and stack) and the VGA buffer before setting `CR0.PG`, because the PMM touches its bitmaps at their link addresses. If you later move the kernel to a higher half, `pmm.c` must translate `&maps` to a physical address in `pmm_init` (currently a plain cast).
* Frames you must never recycle (e.g. an MMIO window you map) can be protected with `pmm_reserve_range(start, length)`.
* Free a frame only after unmapping it everywhere; `pmm_free_page` reports double frees but cannot know about mappings.
* The page-fault vector (14) currently goes to the generic handler in `kernel.c`, which prints and halts.
* Keep paging code in separate files (e.g. `vmm.c`, `vmm.h`); `pmm.c` has no dependency on it.













