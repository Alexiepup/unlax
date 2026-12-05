/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * kern.h - internal interfaces between the kernel's subsystems.
 * Not visible to modules; see <ulx/module.h> for that.
 */
#ifndef ULX_KERN_H
#define ULX_KERN_H

#include <ulx/kernel.h>
#include <ulx/abi.h>
#include <ulx/arch.h>
#include <ulx/module.h>

/* ---- boot information (boot.c) ---- */
void boot_init(uint64_t info_phys);
int  boot_find_module(uint64_t *start, uint64_t *end);
void boot_each_available_range(void (*fn)(uint64_t base, uint64_t len));

/* ---- physical memory (pmm.c) ---- */
void     pmm_init(void);
void     ulx_random_init(void);   /* random.c: seeds the generator */
void     pmm_reserve(uint64_t start, uint64_t end);
uint64_t pmm_alloc(void);
uint64_t pmm_alloc_zeroed(void);
uint64_t pmm_alloc_contig(size_t n);
void     pmm_free(uint64_t pa);
size_t   pmm_free_pages(void);

/* ---- page table entry bits (x86_64) ---- */
#define PTE_P    (1ULL << 0)
#define PTE_W    (1ULL << 1)
#define PTE_U    (1ULL << 2)
#define PTE_PWT  (1ULL << 3)     /* write-through                          */
#define PTE_PCD  (1ULL << 4)     /* cache disable, for device memory        */
#define PTE_PS   (1ULL << 7)
#define PTE_DEV  (1ULL << 11)    /* software bit: frame is not RAM, never freed */
#define PTE_ADDR 0x000ffffffffff000ULL

/* ---- virtual memory (vm.c) ---- */
uint64_t vm_kernel_pml4(void);
int      vm_map(uint64_t pml4, uint64_t virt, uint64_t phys, uint64_t flags);
uint64_t vm_unmap(uint64_t pml4, uint64_t virt);       /* returns old phys, 0 if none */
uint64_t vm_translate(uint64_t pml4, uint64_t virt);   /* 0 if unmapped */
uint64_t vm_new_address_space(void);
void     vm_destroy(uint64_t pml4);                    /* frees all user memory in it */
int      vm_copy_user(uint64_t dst, uint64_t src);     /* copies every user page, see vm.c */
void     vm_switch(uint64_t pml4);
int      vm_map_user_page(uint64_t pml4, uint64_t virt, uint64_t *out_pa);
void    *vm_alloc_module_pages(size_t npages);
void    *vm_map_device(uint64_t phys, uint64_t len);   /* uncached, never freed */

/* ---- PCI (arch/x86_64/pci.c) ---- */
void pci_init(void);                       /* enumerate bus 0..255 once at boot */

/* ---- block devices (block.c) ---- */
int  block_insert(struct ulx_block_dev *dev, const void *owner);
const void *block_owner(const struct ulx_block_dev *dev);
int  block_owner_busy(const void *owner);  /* a device of this module exists */
void block_drop_owner(const void *owner);
void part_scan(struct ulx_block_dev *disk);   /* part.c: MBR or GPT partitions */

/* ---- architecture (arch/x86_64) ---- */
void tss_set_kernel_stack(uint64_t rsp0);
void arch_set_fs_base(uint64_t base);         /* the FS base MSR */
void sse_init(void);                         /* enable SSE for user code */
void tss_load_iomap(const uint8_t *bitmap);   /* IOMAP_BYTES, bit set = denied */
void gdt_init(void);
void idt_init(void);
void pic_init(void);
void pic_unmask(unsigned irq);
void pic_mask(unsigned irq);
void pic_eoi(unsigned irq);
void pit_init(unsigned hz);
void console_putc(char c);
void serial_init(void);
void switch_context(uint64_t *save_ksp, uint64_t next_ksp);
void call_on_stack(void *stack_top, void (*fn)(void));
extern char intr_return[];

/* ---- user address space layout (proc.c, syscall.c) ---- */
#define USER_LIMIT     0x0000800000000000ULL
#define USER_MMIO_BASE 0x0000100000000000ULL   /* device mappings grow up from here */

/* ---- processes and scheduling (proc.c) ---- */
#define MAX_PROCS      32
#define KSTACK_PAGES   4
#define IPC_QUEUE_LEN  8
#define IOMAP_BYTES    IO_BITMAP_BYTES
#define MAX_MEM_GRANTS 4

enum proc_state {
	PROC_UNUSED = 0,
	PROC_RUNNABLE,
	PROC_BLOCKED,
	PROC_ZOMBIE,
};

enum block_reason {
	BLOCK_NONE = 0,
	BLOCK_IPC_RECV,
	BLOCK_IRQ,
	BLOCK_WAIT,          /* keyed wait: proc_wait() / proc_wake_key() */
};

struct ipc_msg {
	int      src;
	uint16_t len;
	uint8_t  data[IPC_MSG_MAX];
};

struct mem_grant {
	uint64_t lo, hi;                 /* inclusive physical range */
};

struct proc {
	int                pid;
	int                ppid;        /* the process that forked this one; 0 if none */
	char               name[32];
	enum proc_state    state;
	enum block_reason  why;
	uint64_t           cr3;          /* address space (physical)        */
	uint64_t           ksp;          /* saved kernel stack pointer      */
	uint64_t           kstack_top;   /* virtual, direct-mapped          */
	uint64_t           kstack_pa;
	bool               driver;       /* may unload modules              */
	const struct ulx_compat *compat; /* manifest-selected mode, or NULL  */
	int                exit_status;

	/* capabilities, all set from the boot manifest (see abi.h) */
	uint8_t            iomap[IOMAP_BYTES + 1];   /* bit set = port denied; last byte 0xff */
	uint16_t           irq_mask;                 /* bit n: may wait on IRQ n */
	struct mem_grant   mem[MAX_MEM_GRANTS];      /* mappable with SYS_MMIO_MAP */
	unsigned           nmem;
	uint64_t           mmio_next;                /* next free user va for device maps */
	uint64_t           fs_base;                  /* thread pointer (arch_prctl), per process */
	uint64_t           cstate[4];                /* private to the process's compatibility mode */
	uint8_t            fpu[512] __attribute__((aligned(16)));  /* FXSAVE area: SSE state */

	struct ipc_msg     queue[IPC_QUEUE_LEN];
	unsigned           q_head, q_count;

	/* keyed wait (BLOCK_WAIT): the address space and address waited on,
	 * the tick at which to give up (0: never), and whether it expired */
	uint64_t           wait_va;
	uint64_t           wait_deadline;
	bool               wait_expired;
};

extern struct proc *cur_proc;
extern struct proc  procs[MAX_PROCS];

struct proc *proc_by_pid(int pid);
int  proc_create(const char *name, const void *elf, size_t len,
		 bool driver, const char *grants);
void proc_block(enum block_reason why);
void proc_wake(struct proc *p);
__noreturn void proc_exit(int status);
int  proc_user_live_count(void);
void sched_start(void);      /* never returns */
void sched_tick(void);       /* timer: maybe preempt */
void sched_yield(void);
extern uint64_t sched_ticks; /* PIT ticks since boot */
int  proc_clone_thread(uint64_t child_sp, uint64_t tls);
void proc_end_sharers(int status);
int  proc_wait(uint64_t va, uint64_t deadline);     /* 1 woken, 0 expired */
int  proc_wake_key(uint64_t va, int max);           /* returns the count */

struct trap_frame;
struct trap_frame *trap_syscall_frame(void);   /* trap.c: the current syscall */

/* ---- IPC (ipc.c) ---- */
int  ipc_send(int dst_pid, const void *buf, size_t len);
long ipc_recv(void *buf, size_t maxlen, int *src_pid);   /* blocks */
int  svc_register(const char *name);
int  svc_lookup(const char *name);
void svc_drop_pid(int pid);

/* ---- IRQ lines (irq.c) ---- */
void irq_dispatch(unsigned irq);
int  irq_wait_user(unsigned irq);
int  irq_kernel_attach(unsigned irq, ulx_irq_handler_fn fn, void *arg);
void irq_kernel_detach(unsigned irq);
void irq_enable_line(unsigned irq);

/* ---- syscalls (syscall.c) ---- */
void syscall_init(void);
void syscall_msr_init(void);        /* gdt.c: the `syscall` instruction */
long syscall_dispatch(unsigned nr, long a0, long a1, long a2,
		      long a3, long a4, long a5);
int  syscall_bolt_register(int nr, ulx_syscall_fn fn, const char *name);
void syscall_bolt_unregister(int nr);

/* ---- trap entry (trap.c) ---- */
void isr_dispatch(struct trap_frame *tf);

/* ---- programs and modules ---- */
int  proc_load_elf(uint64_t cr3, const void *image, size_t len, uint64_t *entry);
int  module_load(const char *name, const void *obj, size_t len, int want_kind);
int  module_unload(const char *name);
int  module_loading_kind(void);
const void *module_loading_owner(void);   /* the module whose init() runs */
void module_note_syscall(int nr);        /* while a module is being loaded */
void module_note_irq(unsigned irq);
uintptr_t ksym_lookup(const char *name);

/* ---- compatibility modes (compat.c) ---- */
const struct ulx_compat *compat_find(const char *name, size_t n);
void compat_drop_owner(const void *owner);
int  compat_owner_busy(const void *owner);
ulx_compat_ext_fn compat_extension(const struct ulx_compat *mode, long nr);

/* ---- initrd (initrd.c) ---- */
enum initrd_kind {
	INITRD_PROGRAM = 1,   /* ET_EXEC: normal user process         */
	INITRD_USERDRV = 2,   /* ET_EXEC: user process, driver flag  */
	INITRD_BOLT    = 3,   /* ET_REL: kernel extension (syscalls) */
	INITRD_DRIVER  = 4,   /* ET_REL: kernel driver               */
};

struct initrd_entry {
	uint32_t kind;
	const char *name;     /* may carry "@grants", see abi.h */
	const void *data;
	size_t size;
};

int initrd_open(uint64_t phys, uint64_t end);
int initrd_next(struct initrd_entry *e);   /* 1 = got one, 0 = end */

#endif /* ULX_KERN_H */
