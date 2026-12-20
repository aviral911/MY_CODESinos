#ifndef MULTIBOOT_H
#define MULTIBOOT_H

/* Multiboot 1 (0.6.96) boot information structures. Only the parts the kernel
 * uses are described; layout follows the specification exactly. */

#include <stdint.h>

#define MULTIBOOT_BOOTLOADER_MAGIC 0x2BADB002u

/* multiboot_info.flags bits */
#define MULTIBOOT_INFO_MEMORY      (1u << 0)   /* mem_lower / mem_upper valid   */
#define MULTIBOOT_INFO_CMDLINE     (1u << 2)   /* cmdline valid                 */
#define MULTIBOOT_INFO_MODS        (1u << 3)   /* mods_count / mods_addr valid  */
#define MULTIBOOT_INFO_MEM_MAP     (1u << 6)   /* mmap_length / mmap_addr valid */
#define MULTIBOOT_INFO_BOOT_LOADER (1u << 9)   /* boot_loader_name valid        */

/* memory map entry types */
#define MULTIBOOT_MEMORY_AVAILABLE 1u
#define MULTIBOOT_MEMORY_RESERVED  2u
#define MULTIBOOT_MEMORY_ACPI_RECLAIMABLE 3u
#define MULTIBOOT_MEMORY_NVS       4u
#define MULTIBOOT_MEMORY_BADRAM    5u

typedef struct multiboot_info {
    uint32_t flags;
    uint32_t mem_lower;          /* KiB below 1 MiB   */
    uint32_t mem_upper;          /* KiB above 1 MiB   */
    uint32_t boot_device;
    uint32_t cmdline;            /* phys addr of NUL-terminated string */
    uint32_t mods_count;
    uint32_t mods_addr;          /* phys addr of multiboot_module_t[]  */
    uint32_t syms[4];            /* a.out / ELF section header info    */
    uint32_t mmap_length;        /* total bytes in the memory map      */
    uint32_t mmap_addr;          /* phys addr of first entry           */
    uint32_t drives_length;
    uint32_t drives_addr;
    uint32_t config_table;
    uint32_t boot_loader_name;   /* phys addr of NUL-terminated string */
    uint32_t apm_table;
    uint32_t vbe_control_info;
    uint32_t vbe_mode_info;
    uint16_t vbe_mode;
    uint16_t vbe_interface_seg;
    uint16_t vbe_interface_off;
    uint16_t vbe_interface_len;
} __attribute__((packed)) multiboot_info_t;

typedef struct multiboot_mmap_entry {
    uint32_t size;               /* bytes in this entry NOT counting this field */
    uint64_t addr;
    uint64_t len;
    uint32_t type;
} __attribute__((packed)) multiboot_mmap_entry_t;

typedef struct multiboot_module {
    uint32_t mod_start;
    uint32_t mod_end;            /* exclusive */
    uint32_t string;
    uint32_t reserved;
} __attribute__((packed)) multiboot_module_t;

#endif
