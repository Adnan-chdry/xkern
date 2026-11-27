#ifndef MMIO_H
#define MMIO_H

#include "paging.h"
#include "pmm.h"

/*
 * MMIO is identity-mapped in the current kernel address layout. Map the
 * complete physical range as uncached and preserve the caller's byte offset.
 */
static inline volatile void *mmio_map_uc(u64 physical, u64 size)
{
    if (size == 0 || physical > ~(u64)0 - size)
        return (volatile void *)0;

    u64 page = physical & ~((u64)PAGE_SIZE - 1);
    u64 offset = physical - page;
    u64 span = size + offset;
    if (span > ~(u64)0 - (PAGE_SIZE - 1))
        return (volatile void *)0;
    span = (span + PAGE_SIZE - 1) & ~((u64)PAGE_SIZE - 1);

    paging_map_region(page, page, span,
                      PAGE_WRITE | PAGE_PCD | PAGE_PWT);
    return (volatile void *)(physical);
}

static inline u8 mmio_read8(const volatile void *base, u32 offset)
{
    u8 value = *(const volatile u8 *)((const volatile u8 *)base + offset);
    asm volatile ("" ::: "memory");
    return value;
}

static inline u16 mmio_read16(const volatile void *base, u32 offset)
{
    u16 value = *(const volatile u16 *)((const volatile u8 *)base + offset);
    asm volatile ("" ::: "memory");
    return value;
}

static inline u32 mmio_read32(const volatile void *base, u32 offset)
{
    u32 value = *(const volatile u32 *)((const volatile u8 *)base + offset);
    asm volatile ("" ::: "memory");
    return value;
}

static inline u64 mmio_read64(const volatile void *base, u32 offset)
{
    u64 value = *(const volatile u64 *)((const volatile u8 *)base + offset);
    asm volatile ("" ::: "memory");
    return value;
}

static inline void mmio_write8(volatile void *base, u32 offset, u8 value)
{
    asm volatile ("" ::: "memory");
    *(volatile u8 *)((volatile u8 *)base + offset) = value;
}

static inline void mmio_write16(volatile void *base, u32 offset, u16 value)
{
    asm volatile ("" ::: "memory");
    *(volatile u16 *)((volatile u8 *)base + offset) = value;
}

static inline void mmio_write32(volatile void *base, u32 offset, u32 value)
{
    asm volatile ("" ::: "memory");
    *(volatile u32 *)((volatile u8 *)base + offset) = value;
}

static inline void mmio_write64(volatile void *base, u32 offset, u64 value)
{
    asm volatile ("" ::: "memory");
    *(volatile u64 *)((volatile u8 *)base + offset) = value;
}

static inline void mmio_rmb(void)
{
    asm volatile ("lfence" ::: "memory");
}

static inline void mmio_wmb(void)
{
    asm volatile ("sfence" ::: "memory");
}

static inline void mmio_mb(void)
{
    asm volatile ("mfence" ::: "memory");
}

#endif