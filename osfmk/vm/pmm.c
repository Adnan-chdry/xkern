#include "pmm.h"
#include "e820.h"
#include "klog.h"
#include "multiboot.h"

/*
 * Stack-based physical frame allocator.  Frames are tracked as full
 * 64-bit physical addresses; the identity map covers everything below
 * 4 GiB, and page-table pages above that are reached through a scratch
 * window by the paging layer.
 */
#define PMM_STACK_SIZE 65536
#define PMM_MAX_ADDR   0x0000C0000000ULL   /* collect frames below 3 GiB */
/* Never serve frames from the top 16 MiB of a range: firmware often
 * marks TSEG/SMRAM or stolen graphics memory as AVAILABLE up to the
 * very end of RAM.  Zeroing such a frame kills the machine silently
 * on the next SMI. */
#define PMM_TOP_GUARD  ((u64)16 << 20)

static u64 pmm_stack[PMM_STACK_SIZE];
static u32 pmm_stack_top;
static u64 pmm_total_memory;
static int pmm_initialized;

extern char _kernel_start;
extern char _kernel_end;

void pmm_free(u64 addr)
{
    if (addr == 0)
        return;
    if (pmm_stack_top >= PMM_STACK_SIZE)
        return;

    if (!pmm_initialized) {
        pmm_stack[pmm_stack_top++] = addr;
        return;
    }

    u32 low = 0;
    u32 high = pmm_stack_top;
    while (low < high) {
        u32 mid = low + (high - low) / 2;
        if (pmm_stack[mid] < addr)
            low = mid + 1;
        else
            high = mid;
    }
    if (low < pmm_stack_top && pmm_stack[low] == addr)
        return;
    for (u32 i = pmm_stack_top; i > low; --i)
        pmm_stack[i] = pmm_stack[i - 1];
    pmm_stack[low] = addr;
    ++pmm_stack_top;
}

u64 pmm_alloc(void)
{
    if (pmm_stack_top == 0)
        return 0;
    return pmm_stack[--pmm_stack_top];
}

u64 pmm_alloc_contiguous(u32 page_count, u64 alignment)
{
    if (page_count == 0 || page_count > pmm_stack_top)
        return 0;
    if (alignment < PAGE_SIZE)
        alignment = PAGE_SIZE;
    if ((alignment & (alignment - 1)) != 0)
        return 0;

    for (u32 start = 0; start + page_count <= pmm_stack_top; ++start) {
        u64 base = pmm_stack[start];
        if ((base & (alignment - 1)) != 0)
            continue;

        u32 run = 1;
        while (run < page_count &&
               pmm_stack[start + run] == base + (u64)run * PAGE_SIZE)
            ++run;
        if (run != page_count)
            continue;

        u32 remaining = pmm_stack_top - start - page_count;
        for (u32 i = 0; i < remaining; ++i)
            pmm_stack[start + i] = pmm_stack[start + page_count + i];
        pmm_stack_top -= page_count;
        return base;
    }
    return 0;
}

void pmm_reserve(u64 addr, u64 size)
{
    u64 start = addr & ~(PAGE_SIZE - 1);
    u64 end = addr + size;
    if (end < addr)
        end = ~(u64)0;

    u32 write = 0;
    for (u32 read = 0; read < pmm_stack_top; ++read) {
        u64 frame = pmm_stack[read];
        if (frame >= start && frame < end)
            continue;
        pmm_stack[write++] = frame;
    }
    pmm_stack_top = write;
}

static void pmm_sift_down(u32 root, u32 count)
{
    for (;;) {
        u32 child = root * 2 + 1;
        if (child >= count)
            return;
        if (child + 1 < count && pmm_stack[child] < pmm_stack[child + 1])
            ++child;
        if (pmm_stack[root] >= pmm_stack[child])
            return;
        u64 tmp = pmm_stack[root];
        pmm_stack[root] = pmm_stack[child];
        pmm_stack[child] = tmp;
        root = child;
    }
}

static void pmm_sort_free_frames(void)
{
    for (u32 start = pmm_stack_top / 2; start > 0; --start)
        pmm_sift_down(start - 1, pmm_stack_top);
    for (u32 end = pmm_stack_top; end > 1; --end) {
        u64 tmp = pmm_stack[0];
        pmm_stack[0] = pmm_stack[end - 1];
        pmm_stack[end - 1] = tmp;
        pmm_sift_down(0, end - 1);
    }
}

static int pmm_is_kernel_region(u64 addr)
{
    u64 ks = (u64)&_kernel_start;
    u64 ke = (u64)&_kernel_end;
    return (addr >= ks && addr < ke);
}

void pmm_init(struct e820_entry *map, u32 count)
{
    pmm_initialized = 0;
    pmm_stack_top = 0;
    pmm_total_memory = 0;

    for (u32 i = 0; i < count; i++)
    {
        uint64_t base = map[i].base;
        uint64_t length = map[i].length;
        uint64_t end;

        if (base >= PMM_MAX_ADDR)
            continue;
        if (base + length > PMM_MAX_ADDR)
            length = PMM_MAX_ADDR - base;

        end = base + length;

        if (map[i].type == MULTIBOOT_MEMORY_AVAILABLE)
        {
            u64 start = (base + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
            u64 stop = end & ~(PAGE_SIZE - 1);

            /* shrink the range away from its top edge */
            if (stop - start > PMM_TOP_GUARD * 2)
                stop -= PMM_TOP_GUARD;

            for (u64 addr = start; addr < stop; addr += PAGE_SIZE)
            {
                if (!pmm_is_kernel_region(addr))
                    pmm_free(addr);
            }

            pmm_total_memory += length;
        }
    }

    pmm_sort_free_frames();
    pmm_initialized = 1;
    klog("pmm", "init done");
}

u64 pmm_get_total_memory(void)
{
    return pmm_total_memory;
}

u32 pmm_get_free_pages(void)
{
    return pmm_stack_top;
}
