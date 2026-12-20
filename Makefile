# NEBULA-OS kernel build (32-bit x86, Multiboot 1, freestanding)
#
#   make            build build/nebula.elf
#   make run        boot in QEMU window (serial mirrored to this terminal)
#   make test       build with -DPMM_SELFTEST, boot headless, check PMM results
#   make test-exc   boot each exception test build and check the handler output
#   make clean
#
# The hosted Windows CLI sources (final_CLI.c, protypeinterface.c) are NOT part
# of the kernel and are deliberately excluded.

CC      := gcc
LD      := ld
AS      := nasm
QEMU    := qemu-system-i386

CFLAGS  := -m32 -std=gnu11 -O2 -Wall -Wextra \
           -ffreestanding -fno-stack-protector -fno-pic -fno-pie \
           -fno-asynchronous-unwind-tables -fno-tree-loop-distribute-patterns \
           -mgeneral-regs-only -nostdlib -fno-builtin
LDFLAGS := -m elf_i386 -T linker.ld -nostdlib -z noexecstack --no-warn-rwx-segments
ASFLAGS := -f elf32

BUILD   := build
KERNEL_SRC := kernel.c gdt.c idt.c pmm.c
ASM_SRC    := boot.asm interrupts.asm

OBJS    := $(addprefix $(BUILD)/,$(KERNEL_SRC:.c=.o) $(ASM_SRC:.asm=.o))

QEMU_COMMON := -display none -no-reboot -device isa-debug-exit,iobase=0xf4,iosize=0x04

.PHONY: all run test test-exc clean
all: $(BUILD)/nebula.elf

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/%.o: %.c | $(BUILD)
	$(CC) $(CFLAGS) $(EXTRA_CFLAGS) -c $< -o $@

$(BUILD)/%.o: %.asm | $(BUILD)
	$(AS) $(ASFLAGS) $< -o $@

$(BUILD)/nebula.elf: $(OBJS) linker.ld
	$(LD) $(LDFLAGS) $(OBJS) -o $@

run: $(BUILD)/nebula.elf
	$(QEMU) -kernel $< -serial stdio

# ---- PMM self-test: separate build dir so normal objects are never mixed ----
TESTDIR := $(BUILD)/selftest
test:
	$(MAKE) --no-print-directory BUILD=$(TESTDIR) \
	    KERNEL_SRC="$(KERNEL_SRC) pmm_test.c" \
	    EXTRA_CFLAGS="-DPMM_SELFTEST" $(TESTDIR)/nebula.elf
	@rm -f $(TESTDIR)/serial.log
	-timeout 60 $(QEMU) -kernel $(TESTDIR)/nebula.elf $(QEMU_COMMON) \
	    -serial file:$(TESTDIR)/serial.log -m 128M ; echo "qemu exit status: $$?" > $(TESTDIR)/status.txt
	@cat $(TESTDIR)/serial.log
	@cat $(TESTDIR)/status.txt
	@# isa-debug-exit: writing 0x10 -> exit 33 (all passed), 0x11 -> exit 35 (failure)
	@grep -q "qemu exit status: 33" $(TESTDIR)/status.txt && echo "RESULT: PMM SELFTEST PASSED" \
	    || (echo "RESULT: PMM SELFTEST FAILED OR DID NOT FINISH"; exit 1)

# ---- exception regression: each TEST_* macro must reach the original handler ----
EXC_TESTS := TEST_DIV0:Divide\ Error TEST_GPF:General\ Protection\ Fault \
             TEST_INT3:Breakpoint TEST_UD2:Invalid\ Opcode
test-exc:
	@set -e; for t in $(EXC_TESTS); do \
	    macro=$${t%%:*}; want=$${t#*:}; want=$$(echo "$$want" | sed 's/\\//g'); \
	    d=$(BUILD)/exc_$$macro; \
	    $(MAKE) --no-print-directory BUILD=$$d EXTRA_CFLAGS="-D$$macro" $$d/nebula.elf >/dev/null; \
	    rm -f $$d/serial.log; \
	    timeout 10 $(QEMU) -kernel $$d/nebula.elf -display none -no-reboot \
	        -serial file:$$d/serial.log -m 128M || true; \
	    if grep -q "EXCEPTION: $$want" $$d/serial.log; then echo "[PASS] $$macro -> $$want"; \
	    else echo "[FAIL] $$macro (expected '$$want')"; cat $$d/serial.log; exit 1; fi; \
	done

clean:
	rm -rf $(BUILD)
