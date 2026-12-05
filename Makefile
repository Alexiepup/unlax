# SPDX-License-Identifier: GPL-2.0-or-later
#
# unlax build.  The kernel is in sys/, the userspace runtime in usr/, bolts in
# bolts/, and example and test programs in examples/.
#
#   make        build build/kernel.elf and build/initrd.img
#   make run    boot under QEMU (serial console on this terminal)
#   make check  boot under QEMU and verify the boot log
#   make clean  remove build/

CC    ?= gcc
LD    ?= ld
PY    ?= python3
QEMU  ?= qemu-system-x86_64
BUILD := build

CWARN := -Wall -Wextra -Wno-unused-parameter

# common flags: freestanding, no SSE (the kernel never enables it), no PIC
COMMON := -std=gnu11 -O2 -g -ffreestanding -fno-stack-protector \
          -fno-pic -fno-pie -fno-common -fno-asynchronous-unwind-tables \
          -fno-tree-loop-distribute-patterns -mgeneral-regs-only \
          -MMD -MP $(CWARN)

KFLAGS := $(COMMON) -mcmodel=kernel -mno-red-zone -I sys/include -I laxfs/include
UFLAGS := $(COMMON) -mcmodel=small -I sys/include -I usr/lib

KERNEL_C  := $(shell find sys/kern sys/arch sys/lib -name '*.c')
KERNEL_S  := sys/arch/x86_64/boot.S sys/arch/x86_64/isr.S
# The LaxFS core (laxfs/) is linked into the kernel, so that its volume API
# can be exported to modules; sys/kern/volume.c is the glue.
LAXFS_CORE_SRC := laxfs/src/crc32c.c laxfs/src/format.c laxfs/src/tree.c laxfs/src/fs.c
LAXFS_CORE_OBJ := $(addprefix $(BUILD)/,$(LAXFS_CORE_SRC:.c=.c.o))
KERNEL_OBJ := $(addprefix $(BUILD)/,$(KERNEL_C:=.o) $(KERNEL_S:=.o)) $(LAXFS_CORE_OBJ)

# kernel extensions: relocatable objects, loaded from the initrd
BOLT_OBJ   := $(BUILD)/examples/kernel/hello/hello.c.o
COMPAT_BOLT_OBJ := $(BUILD)/examples/kernel/compat-demo/compat-demo.c.o
# The Linux compatibility bolt (bolts/linux) is several sources.  They are
# linked into one relocatable object, which is what the module loader takes.
LINUX_BOLT_SRC := $(wildcard bolts/linux/*.c)
LINUX_BOLT_OBJ := $(BUILD)/bolts/linux.o
DRIVER_OBJ := $(BUILD)/examples/kernel/cmos/cmos.c.o
# The NVMe host driver (drivers/nvme) is several sources linked into one object.
NVME_SRC := $(wildcard drivers/nvme/*.c)
NVME_OBJ := $(BUILD)/drivers/nvme.o
BLOCKCHECK_OBJ := $(BUILD)/examples/kernel/blockcheck/blockcheck.c.o
LAXCHECK_OBJ := $(BUILD)/examples/kernel/laxcheck/laxcheck.c.o
# Test disks for the NVMe controllers: a GPT disk and an MBR disk.
# `make check` regenerates them, since the checks write into them.
DISK  := $(BUILD)/disk.img
DISK1 := $(BUILD)/mbr.img
DISKS := $(DISK) $(DISK1)
# A LaxFS volume, built from examples/laxfs/root by the host tool in laxfs/.
# The kernel only reads it, and it is attached to the third controller.
LAXFS_MKFS := laxfs/build/laxfs-mkfs
LAXFS_ROOT_FILES := $(shell find examples/laxfs/root -type f)
LAX_IMG := $(BUILD)/laxfs.img

# userspace
USER_LIB_OBJ := $(BUILD)/usr/lib/start.S.o $(BUILD)/usr/lib/ulx.c.o
BIN := $(BUILD)/bin
PROGS := init uart ticker lapic probe compat
PROG_SRC := init=examples/user/init/init.c uart=examples/user/uart/uart.c \
            ticker=examples/user/ticker/ticker.c lapic=examples/user/lapic/lapic.c \
            probe=examples/user/probe/probe.c compat=examples/user/compat/compat.c

.PHONY: all run check clean
all: $(BUILD)/kernel.elf $(BUILD)/initrd.img $(BUILD)/unlax.iso $(DISKS) $(LAX_IMG)

# ---- kernel ----

$(BUILD)/kernel.elf: $(KERNEL_OBJ) sys/linker.ld
	$(LD) -T sys/linker.ld -nostdlib -z max-page-size=4096 -z noexecstack -z separate-code -o $@ $(KERNEL_OBJ)

$(BUILD)/sys/%.c.o: sys/%.c
	@mkdir -p $(dir $@)
	$(CC) $(KFLAGS) -c $< -o $@

$(BUILD)/sys/%.S.o: sys/%.S
	@mkdir -p $(dir $@)
	$(CC) $(KFLAGS) -c $< -o $@

# ---- examples: kernel-side ones are compiled like kernel code, the rest
#      like userspace programs.  See examples/. ----

$(BUILD)/examples/kernel/%.c.o: examples/kernel/%.c
	@mkdir -p $(dir $@)
	$(CC) $(KFLAGS) -c $< -o $@

$(BUILD)/examples/user/%.c.o: examples/user/%.c
	@mkdir -p $(dir $@)
	$(CC) $(UFLAGS) -c $< -o $@

$(BUILD)/examples/linux/%.c.o: examples/linux/%.c
	@mkdir -p $(dir $@)
	$(CC) $(UFLAGS) -c $< -o $@

# ---- drivers outside the kernel tree: compiled like kernel code, then linked ----

$(BUILD)/drivers/%.c.o: drivers/%.c
	@mkdir -p $(dir $@)
	$(CC) $(KFLAGS) -c $< -o $@

$(NVME_OBJ): $(patsubst drivers/%.c,$(BUILD)/drivers/%.c.o,$(NVME_SRC))
	@mkdir -p $(dir $@)
	$(LD) -r -o $@ $^

$(DISK): sys/tools/mkdisk.py
	@mkdir -p $(dir $@)
	$(PY) sys/tools/mkdisk.py gpt $@ 32768

$(DISK1): sys/tools/mkdisk.py
	@mkdir -p $(dir $@)
	$(PY) sys/tools/mkdisk.py mbr $@ 32768

# ---- LaxFS: the core is kernel code (it needs no libc); the volume image is
#      built by the host tool, which has its own makefile in laxfs/ ----

$(BUILD)/laxfs/src/%.c.o: laxfs/src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(KFLAGS) -I laxfs/include -c $< -o $@

.PHONY: laxfs-tools
laxfs-tools:
	$(MAKE) --no-print-directory -C laxfs tools

$(LAXFS_MKFS): laxfs-tools

MUSL_CC ?= musl-gcc

# Mesa (optional).  `make mesa` builds the software renderer from the clone
# in mesa/ and the triangle test that uses it, in podman, so it runs on the
# host.  Its output lives in build/mesa, which make clean keeps: the build
# takes a long time.  Without it, the mesa rule is skipped and the mesa check
# lines are not expected.
MESA_SRC   := mesa
MESA_IMAGE ?= localhost/unlax-mesa-build:1
MESA_DIR   := $(BUILD)/mesa
MESA_ELF   := $(MESA_DIR)/linux-mesa.elf
MESA_ROOT  := $(MESA_DIR)/root
# The volume's root: the example files, plus the dynamic linker that the
# dynamically linked test programs use.  musl's shared libc.so is its own
# dynamic linker, so one file is enough.
# musl's own shared libc, not glibc's: musl-gcc's search path finds the glibc
# linker script first, so the musl sysroot's file is named here.
MUSL_LIBC_SO ?= /usr/x86_64-linux-musl/lib64/libc.so
LAX_ROOT := $(BUILD)/laxfs-root
$(LAX_IMG): $(LAXFS_MKFS) $(LAXFS_ROOT_FILES) $(MUSL_LIBC_SO) $(wildcard $(MESA_ROOT)/lib64/*)
	@mkdir -p $(dir $@)
	@rm -rf $(LAX_ROOT) && mkdir -p $(LAX_ROOT)
	cp -r examples/laxfs/root/. $(LAX_ROOT)/
	cp $(MUSL_LIBC_SO) $(LAX_ROOT)/lib/ld-musl-x86_64.so.1
	$(if $(wildcard $(MESA_ROOT)/lib64),cp -r $(MESA_ROOT)/. $(LAX_ROOT)/)
	$(LAXFS_MKFS) $(LAX_ROOT) $@ unlax-test

# ---- bolts outside the kernel tree: compiled like kernel code, then linked ----

$(BUILD)/bolts/%.c.o: bolts/%.c
	@mkdir -p $(dir $@)
	$(CC) $(KFLAGS) -c $< -o $@

$(LINUX_BOLT_OBJ): $(patsubst bolts/%.c,$(BUILD)/bolts/%.c.o,$(LINUX_BOLT_SRC))
	@mkdir -p $(dir $@)
	$(LD) -r -o $@ $^

# The threads bolt (bolts/threads) extends the linux mode.  Several sources.
THREADS_BOLT_SRC := $(wildcard bolts/threads/*.c)
THREADS_BOLT_OBJ := $(BUILD)/bolts/threads.o
$(THREADS_BOLT_OBJ): $(patsubst bolts/%.c,$(BUILD)/bolts/%.c.o,$(THREADS_BOLT_SRC))
	@mkdir -p $(dir $@)
	$(LD) -r -o $@ $^

# ---- userspace ----

$(BUILD)/usr/%.c.o: usr/%.c
	@mkdir -p $(dir $@)
	$(CC) $(UFLAGS) -c $< -o $@

$(BUILD)/usr/%.S.o: usr/%.S
	@mkdir -p $(dir $@)
	$(CC) $(UFLAGS) -c $< -o $@

# A real Linux program: an ordinary C program built with musl (static).
LINUX_MUSL_BIN := $(BIN)/linux-musl.elf
$(LINUX_MUSL_BIN): examples/linux/musl-hello.c
	@mkdir -p $(dir $@)
	$(MUSL_CC) -static -no-pie -O2 -Wall -o $@ $<

# The same, reading files from the LaxFS volume on nvme2.
LINUX_VOLUME_BIN := $(BIN)/linux-volume.elf
$(LINUX_VOLUME_BIN): examples/linux/volume.c
	@mkdir -p $(dir $@)
	$(MUSL_CC) -static -no-pie -O2 -Wall -o $@ $<

# A dynamically linked program: its interpreter comes from the volume.
LINUX_DYNAMIC_BIN := $(BIN)/linux-dynamic.elf
$(LINUX_DYNAMIC_BIN): examples/linux/dynamic.c
	@mkdir -p $(dir $@)
	$(MUSL_CC) -no-pie -O2 -Wall -o $@ $<

# getrandom: the kernel's generator, checked from a program.
LINUX_RANDOM_BIN := $(BIN)/linux-random.elf
$(LINUX_RANDOM_BIN): examples/linux/random.c
	@mkdir -p $(dir $@)
	$(MUSL_CC) -static -no-pie -O2 -Wall -o $@ $<
# File descriptors of every kind: pipes, eventfd, timerfd, epoll, sockets, queues.
LINUX_FDS_BIN := $(BIN)/linux-fds.elf
$(LINUX_FDS_BIN): examples/linux/fds.c
	@mkdir -p $(dir $@)
	$(MUSL_CC) -static -no-pie -O2 -Wall -pthread -o $@ $<

# POSIX threads: mutexes, condition variables, joins, shared memory and files.
LINUX_THREADS_BIN := $(BIN)/linux-threads.elf
$(LINUX_THREADS_BIN): examples/linux/threads.c
	@mkdir -p $(dir $@)
	$(MUSL_CC) -static -no-pie -O2 -Wall -pthread -o $@ $<

# Optional: a real Lua 5.5 interpreter library, built with musl.  Give the
# Lua source tree with LUA_SRC=/path/to/lua-5.5.1 and the build adds a
# Lua-running program to the initrd and checks its output.
LUA_SRC ?=
LUA_BIN := $(BIN)/linux-lua.elf
ifneq ($(LUA_SRC),)
$(LUA_SRC)/src/liblua.a:
	$(MAKE) -C $(LUA_SRC) posix CC=$(MUSL_CC) MYLDFLAGS=-static
$(LUA_BIN): examples/linux/lua-run.c $(LUA_SRC)/src/liblua.a
	@mkdir -p $(dir $@)
	$(MUSL_CC) -static -no-pie -O2 -Wall -I $(LUA_SRC)/src -o $@ \
	    examples/linux/lua-run.c $(LUA_SRC)/src/liblua.a -lm
endif

# A Linux-ABI program has its own _start and no unlax runtime, so it links alone.
LINUX_BIN := $(BIN)/linux-hello.elf
$(LINUX_BIN): $(BUILD)/examples/linux/hello.c.o usr/lib/user.ld
	@mkdir -p $(dir $@)
	$(LD) -T usr/lib/user.ld -nostdlib -static -z max-page-size=4096 -z noexecstack \
	      -o $@ $<

define PROG_RULE
$(BIN)/$(1).elf: $(BUILD)/$(patsubst $(1)=%,%,$(filter $(1)=%,$(PROG_SRC))).o $(USER_LIB_OBJ) usr/lib/user.ld
	@mkdir -p $$(dir $$@)
	$(LD) -T usr/lib/user.ld -nostdlib -static -z max-page-size=4096 -z noexecstack \
	      -o $$@ $$< $(USER_LIB_OBJ)
endef
$(foreach p,$(PROGS),$(eval $(call PROG_RULE,$(p))))

# ---- initrd: userspace drivers, then kernel extensions, then init ----

# Grant lists (after "@") are documented in sys/include/ulx/abi.h.
$(BUILD)/initrd.img: sys/tools/mkinitrd.py $(BIN)/uart.elf $(BIN)/ticker.elf \
                     $(BIN)/lapic.elf $(BIN)/probe.elf $(BIN)/compat.elf \
                     $(BIN)/init.elf $(LINUX_BIN) $(LINUX_MUSL_BIN) $(LINUX_VOLUME_BIN) $(LINUX_THREADS_BIN) $(LINUX_DYNAMIC_BIN) $(LINUX_RANDOM_BIN) $(LINUX_FDS_BIN) $(BOLT_OBJ) $(COMPAT_BOLT_OBJ) \
                     $(LINUX_BOLT_OBJ) $(THREADS_BOLT_OBJ) $(DRIVER_OBJ) $(NVME_OBJ) $(BLOCKCHECK_OBJ) \
                     $(LAXCHECK_OBJ) \
                     $(if $(LUA_SRC),$(LUA_BIN)) $(wildcard $(MESA_ELF))
	$(PY) sys/tools/mkinitrd.py $@ \
	    userdrv:uart@io=3f8-3ff=$(BIN)/uart.elf \
	    userdrv:ticker@irq=0=$(BIN)/ticker.elf \
	    userdrv:lapic@mem=fee00000-fee00fff=$(BIN)/lapic.elf \
	    bolt:hello=$(BOLT_OBJ) \
	    bolt:compat-demo=$(COMPAT_BOLT_OBJ) \
	    bolt:linux-compat=$(LINUX_BOLT_OBJ) \
	    bolt:threads=$(THREADS_BOLT_OBJ) \
	    driver:cmos-rtc=$(DRIVER_OBJ) \
	    driver:nvme=$(NVME_OBJ) \
	    driver:blockcheck=$(BLOCKCHECK_OBJ) \
	    driver:laxcheck=$(LAXCHECK_OBJ) \
	    init:probe=$(BIN)/probe.elf \
	    init:compat@compat=demo=$(BIN)/compat.elf \
	    init:probe@compat=nope=$(BIN)/probe.elf \
	    init:linux-hello@compat=linux=$(LINUX_BIN) \
	    init:linux-musl@compat=linux=$(LINUX_MUSL_BIN) \
	    init:linux-volume@compat=linux=$(LINUX_VOLUME_BIN) \
	    init:linux-threads@compat=linux=$(LINUX_THREADS_BIN) \
	    init:linux-dynamic@compat=linux=$(LINUX_DYNAMIC_BIN) \
	    init:linux-random@compat=linux=$(LINUX_RANDOM_BIN) \
	    init:linux-fds@compat=linux=$(LINUX_FDS_BIN) \
	    $(if $(wildcard $(MESA_ELF)),init:linux-mesa@compat=linux=$(MESA_ELF)) \
	    $(if $(LUA_SRC),init:linux-lua@compat=linux=$(LUA_BIN)) \
	    init:init=$(BIN)/init.elf

# ---- bootable image: GRUB loads kernel.elf (Multiboot 2) and the initrd ----

GRUB_MKRESCUE ?= $(or $(shell command -v grub2-mkrescue),$(shell command -v grub-mkrescue))

$(BUILD)/unlax.iso: $(BUILD)/kernel.elf $(BUILD)/initrd.img sys/grub/grub.cfg
	rm -rf $(BUILD)/iso
	mkdir -p $(BUILD)/iso/boot/grub
	cp $(BUILD)/kernel.elf $(BUILD)/iso/boot/kernel.elf
	cp $(BUILD)/initrd.img $(BUILD)/iso/boot/initrd.img
	cp sys/grub/grub.cfg $(BUILD)/iso/boot/grub/grub.cfg
	$(GRUB_MKRESCUE) -o $@ $(BUILD)/iso

# ---- running ----

QEMU_ARGS := -cpu max -m 512M -no-reboot -display none \
             -device isa-debug-exit,iobase=0xf4,iosize=0x04 \
             -drive file=$(DISK),format=raw,if=none,id=disk0 \
             -device nvme,serial=unlax0,drive=disk0 \
             -drive file=$(DISK1),format=raw,if=none,id=disk1 \
             -device nvme,serial=unlax1,drive=disk1 \
             -drive file=$(LAX_IMG),format=raw,if=none,id=disk2,readonly=on \
             -device nvme,serial=unlax2,drive=disk2 \
             -cdrom $(BUILD)/unlax.iso -boot d

run: all
	$(QEMU) $(QEMU_ARGS) -serial stdio

# Lua output, checked only when LUA_SRC is given.
# The Mesa test, when build/mesa has been built by `make mesa`.
MESA_CHECK = $(if $(wildcard $(MESA_ELF)),"started linux-mesa (pid [0-9]*, compat linux)" \
	  "mesa: EGL 1\." \
	  "mesa: green pixels" \
	  "linux-mesa (pid [0-9]*) exited with status 0" \
	)
LUA_CHECK = $(if $(LUA_SRC),"started linux-lua (pid [0-9]*, compat linux)" \
	  "Lua 5.5: fib(20) = 6765" "primes below 10000: 1229" \
	  "sorted: 2000 values" "pi to 2 places:" "ABABAB" \
	  "linux-lua (pid [0-9]*) exited with status 0")

# The kernel powers off through isa-debug-exit with code 0, which QEMU
# reports as exit status 1.  Anything else is a failure.
check: all
	@set -e; rc=0; \
	rm -f $(DISKS); $(MAKE) --no-print-directory $(DISKS); \
	timeout 120 $(QEMU) $(QEMU_ARGS) -serial file:$(BUILD)/serial.log || rc=$$?; \
	if [ $$rc -ne 1 ]; then cat $(BUILD)/serial.log; echo "check: QEMU exit $$rc"; exit 1; fi; \
	fail=0; \
	for pat in \
	  "unlax kernel starting" \
	  "started uart (pid 1, driver)" \
	  "userspace driver owns COM1" \
	  "loaded bolt 'hello'" \
	  "loaded driver 'cmos-rtc'" \
	  "rtc: " \
	  "pci: [0-9]* functions" \
	  "loaded driver 'nvme'" \
	  "nvme0: QEMU NVMe Ctrl" \
	  "block: registered 'nvme0'" \
	  "loaded driver 'blockcheck'" \
	  "blockcheck: nvme0 round trip ok" \
	  "part: nvme0p1 (GPT) starts at sector 2048, 1024 sectors, EFI System" \
	  "part: nvme0p2 (GPT) starts at sector 16384, 4096 sectors, unlax data" \
	  "part: nvme1p1 (MBR) starts at sector 2048" \
	  "part: nvme1p5 (MBR) starts at sector 10240" \
	  "part: nvme1p6 (MBR) starts at sector 14336" \
	  "blockcheck: nvme1p6 round trip ok" \
	  "loaded driver 'laxcheck'" \
	  "volume: mounted nvme2, label 'unlax-test'" \
	  "laxcheck: /hello.txt ok (25 bytes)" \
	  "laxcheck: /dir/sub/note.txt ok (6 bytes)" \
	  "laxcheck: /lib/numbers.txt ok (10000 bytes)" \
	  "laxcheck: reads past the end return nothing" \
	  "laxcheck: all checks passed" \
	  "\[bolt:hello\] called with 41" \
	  "\[init\] bolt syscall returned 42" \
	  "\[ticker\] tick 3" \
	  "\[init\] ticker finished" \
	  "unloaded bolt 'hello'" \
	  "\[init\] after unload, bolt syscall returned -38" \
	  "loaded bolt 'compat-demo'" \
	  "compat mode 'demo' registered" \
	  "started compat (pid [0-9]*, compat demo)" \
	  "\[demo\] hello through the demo table" \
	  "\[demo\] getpid answered by the mode: 4242" \
	  "\[demo\] core getpid refused" \
	  "\[demo\] data page ok" \
	  "compat (pid [0-9]*) exited with status 0" \
	  "compat mode 'nope' is not loaded" \
	  "loaded bolt 'linux-compat'" \
	  "loaded bolt 'threads'" \
	  "threads: extended mode 'linux' with 13 calls" \
	  "compat mode 'linux' registered" \
	  "started linux-hello (pid [0-9]*, compat linux)" \
	  "hello from a Linux x86_64 binary" \
	  "getpid ok" \
	  "uname: Linux" \
	  "ENOSYS for unknown call" \
	  "linux-hello (pid [0-9]*) exited with status 0" \
	  "started linux-musl (pid [0-9]*, compat linux)" \
	  "hello from a real Linux program (musl, static)" \
	  "heap works" \
	  "uname: Linux, pid ok: 1" \
	  "linux-musl (pid [0-9]*) exited with status 3" \
	  "started linux-volume (pid [0-9]*, compat linux)" \
	  "volume: /hello.txt: hello from a LaxFS volume" \
	  "volume: /lib/numbers.txt verified (10000 bytes)" \
	  "volume: pread and mmap of /lib/numbers.txt verified" \
	  "volume: root lists the expected entries" \
	  "volume: /nope: missing file refused" \
	  "volume: write refused, read-only" \
	  "volume: all checks passed" \
	  "linux-volume (pid [0-9]*) exited with status 0" \
	  "started linux-threads (pid [0-9]*, compat linux)" \
	  "threads: mutex counter reached 40000 ok" \
	  "threads: each thread's buffer kept its own bytes ok" \
	  "threads: threads report the process pid ok" \
	  "threads: each thread has its own tid ok" \
	  "threads: threads share the file main opened ok" \
	  "threads: condition variable woke the waiter ok" \
	  "threads: timed wait expired after its deadline ok" \
	  "threads: join returned the thread's value ok" \
	  "threads: all checks passed" \
	  "linux-threads (pid [0-9]*) exited with status 0" \
	  "started linux-dynamic (pid [0-9]*, compat linux)" \
	  "dynamic: hello from a dynamically linked program (39 bytes)" \
	  "linux-dynamic (pid [0-9]*) exited with status 0" \
	  "started linux-random (pid [0-9]*, compat linux)" \
	  "random: getrandom returned 32 bytes ok" \
	  "random: two draws differ ok" \
	  "random: bits are not constant ok" \
	  "random: all checks passed" \
	  "linux-random (pid [0-9]*) exited with status 0" \
	  "fds: all checks passed" \
	  "linux-fds (pid [0-9]*) exited with status 0" \
	  "random: seeded from RDSEED" \
	  $(LUA_CHECK) \
	  $(MESA_CHECK) \
	  "\[lapic\] version 0x" \
	  "general protection in probe" \
	  "reaped probe" \
	  "powering off"; do \
	    if ! grep -q -- "$$pat" $(BUILD)/serial.log; then \
	      echo "check: missing: $$pat"; fail=1; \
	    fi; \
	done; \
	if [ $$fail -ne 0 ]; then cat $(BUILD)/serial.log; exit 1; fi; \
	if ! grep -a -q "unlax blockcheck" $(DISK); then \
	  echo "check: the marker did not reach $(DISK)"; exit 1; fi; \
	if ! dd if=$(DISK1) bs=512 skip=14336 count=1 2>/dev/null | grep -a -q "unlax partition"; then \
	  echo "check: the partition marker is not at sector 14336 of $(DISK1)"; exit 1; fi; \
	echo "check: boot log OK"

# Build Mesa's software renderer and the triangle test (host only: uses podman).
.PHONY: mesa
mesa:
	mkdir -p $(MESA_DIR)
	podman run --rm -v $(CURDIR):/work:Z -v $(CURDIR)/$(MESA_SRC):/src:ro,Z \
	    -v $(CURDIR)/$(MESA_DIR):/out:Z -w /work $(MESA_IMAGE) sh /work/tools/mesa/build.sh
	podman run --rm -v $(CURDIR):/work:Z -v $(CURDIR)/$(MESA_DIR):/out:Z \
	    -w /work $(MESA_IMAGE) sh /work/tools/mesa/stage.sh

clean:
	@if [ -d $(BUILD) ]; then find $(BUILD) -mindepth 1 -maxdepth 1 ! -name mesa -exec rm -rf {} +; fi
	$(MAKE) --no-print-directory -C laxfs clean

-include $(shell find $(BUILD) -name '*.d' -type f 2>/dev/null)
