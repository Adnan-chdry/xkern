#include "heap.h"
#include "string.h"
#include "klibc.h"
#include "spinlock.h"

#define BLK_HDR   32u
#define BLK_ALIGN 16u
#define MIN_PAYLOAD 16u

struct osd_blk {
	u32  size;              /* payload bytes */
	u32  free;
	struct osd_blk *next;
	struct osd_blk *prev;
};

static u8 g_osd_arena[OSD_HEAP_SIZE] __attribute__((aligned(16)));
static struct osd_blk *g_free_head;
static u32 g_inited;
static spinlock_t g_heap_lock = SPINLOCK_INIT;

static void heap_init_unlocked(void)
{
	struct osd_blk *b;
	if (g_inited)
		return;
	b = (struct osd_blk *)g_osd_arena;
	b->size = OSD_HEAP_SIZE - BLK_HDR;
	b->free = 1;
	b->next = 0;
	b->prev = 0;
	g_free_head = b;
	g_inited = 1;
}

void osd_heap_init(void)
{
	spinlock_acquire(&g_heap_lock);
	heap_init_unlocked();
	spinlock_release(&g_heap_lock);
}

u32 osd_heap_free(void)
{
	u32 total = 0;
	struct osd_blk *b;

	spinlock_acquire(&g_heap_lock);
	heap_init_unlocked();
	for (b = g_free_head; b; b = b->next) {
		if (b->free)
			total += b->size;
	}
	spinlock_release(&g_heap_lock);
	return total;
}

void *malloc(usize requested)
{
	struct osd_blk *b, *nb;
	u32 size;

	if (requested == 0 || requested > (u32)-1 - (BLK_ALIGN - 1u))
		return 0;
	size = ((u32)requested + (BLK_ALIGN - 1u)) & ~(BLK_ALIGN - 1u);
	spinlock_acquire(&g_heap_lock);
	heap_init_unlocked();

	/* first fit */
	for (b = g_free_head; b; b = b->next) {
		if (b->free && b->size >= size)
			break;
	}
	if (!b) {
		spinlock_release(&g_heap_lock);
		return 0;
	}

	/* split: keep a usable tail */
	if (b->size >= size + BLK_HDR + MIN_PAYLOAD) {
		nb = (struct osd_blk *)((u8 *)b + BLK_HDR + size);
		nb->size = b->size - size - BLK_HDR;
		nb->free = 1;
		nb->next = b->next;
		nb->prev = b;
		if (nb->next)
			nb->next->prev = nb;
		b->next = nb;
		b->size = size;
	}

	b->free = 0;
	spinlock_release(&g_heap_lock);
	return (u8 *)b + BLK_HDR;
}

void free(void *ptr)
{
	struct osd_blk *b, *target = 0;
	u64 payload = (u64)ptr;

	if (!ptr)
		return;
	if (payload < (u64)g_osd_arena + BLK_HDR ||
	    payload >= (u64)g_osd_arena + OSD_HEAP_SIZE)
		return;

	spinlock_acquire(&g_heap_lock);
	heap_init_unlocked();
	for (b = g_free_head; b; b = b->next) {
		if ((u64)b + BLK_HDR == payload) {
			target = b;
			break;
		}
	}
	if (!target || target->free) {
		spinlock_release(&g_heap_lock);
		return;
	}
	target->free = 1;

	/* coalesce with next */
	if (target->next && target->next->free) {
		target->size += BLK_HDR + target->next->size;
		target->next = target->next->next;
		if (target->next)
			target->next->prev = target;
	}
	/* coalesce with prev */
	if (target->prev && target->prev->free) {
		target->prev->size += BLK_HDR + target->size;
		target->prev->next = target->next;
		if (target->next)
			target->next->prev = target->prev;
	}
	spinlock_release(&g_heap_lock);
}

void *calloc(usize count, usize size)
{
	if (size && count > (usize)0xFFFFFFFFU / size)
		return 0;
	usize total = count * size;
	void *p = malloc(total);

	if (p)
		memset(p, 0, (u32)total);
	return p;
}

void *osd_malloc(u32 size)
{
	void *p = malloc(size);
	if (!p && size)
		klibc.printf("osd: malloc(%u) failed\n", size);
	return p;
}

void *osd_calloc(u32 n, u32 size)
{
	return calloc(n, size);
}

void osd_free(void *ptr)
{
	free(ptr);
}
