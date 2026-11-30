// xHCI (USB3) host controller driver - ported from SeaBIOS usb-xhci.c.
//
// Uses the kernel's DMA pool (PMM-backed, < 4 GiB, cache-coherent) and
// TSC timers.  The event ring is drained by the polling loop in
// xhci_event_wait(); with USB_USE_INTERRUPTS the controller's hard IRQ
// also services it via the generic IRQ dispatch in core/usb_irq.c.
//
// Changes in this revision (control-transfer stall on config descriptor):
//  - Setup stage TRB no longer sets the Chain bit (reserved on Setup TRBs).
//  - Low-speed control transfers get a short turnaround gap; the speed is
//    read from the output Slot Context so no struct usb_pipe field is
//    assumed.
//  - Timeout path does a last event sweep and logs whether a late event
//    arrived, plus PORTSC/EP state, to tell "slow device" from "xHC still
//    NAK-retrying".

#include "xhci.h"
#include "IOPCIFamily/pci.h"
#include "paging.h"
#include "mmio.h"
#include "io.h"
#include "acpi/acpi.h"
#include "stdio.h"
#include "string.h"
#include "klog.h"
#include "usb_irq.h"
#include "idt.h"
#include "../core/usb.h"
#include "../hub/usbhub.h"
#include <stddef.h>
#include "klibc.h"

#define XHCI_PCI_CLASS    0x0C
#define XHCI_PCI_SUBCLASS 0x03
#define XHCI_PCI_PROGIF   0x30
#define PCI_INTEL_USB2PRM 0xD4
#define PCI_INTEL_USB3PRM 0xDC

#define XHCI_PORTSC_DEV_REMOVE (1u << 30)
#define XHCI_PORTSC_WPR       (1u << 31)
#define XHCI_PORTSC_WAKE_MASK  (7u << 25)
#define XHCI_PORTSC_CHANGE_MASK (XHCI_PORTSC_CSC | XHCI_PORTSC_PEC \
                                 | XHCI_PORTSC_WRC | XHCI_PORTSC_OCC \
                                 | XHCI_PORTSC_PRC | XHCI_PORTSC_PLC \
                                 | XHCI_PORTSC_CEC)

/* PORTSC registers are indexed from 0: pr[5] is hardware port 6.  The
 * enumeration code carries that zero-based index, so do NOT add one here.
 * The off-by-one seen in logs was in usb.c's printed port number, fixed
 * there instead; adding one to the register index makes us drive port 7
 * and Address Device fails with CC 4. */
#define XHCI_PORTSC(xhci, port) ((xhci)->pr[port].portsc)

/* PORTSC.PLS value for an Inactive USB3 link (local name: header-safe). */
#define XHCI_LOCAL_PLS_INACTIVE 6

/* Endpoint context states (EP Context DW0 bits 2:0). */
#define XHCI_LOCAL_EPS_DISABLED 0
#define XHCI_LOCAL_EPS_RUNNING  1
#define XHCI_LOCAL_EPS_HALTED   2
#define XHCI_LOCAL_EPS_STOPPED  3
#define XHCI_LOCAL_EPS_ERROR    4

/* xHCI Slot Context speed IDs (PORTSC Port Speed values). */
#define XHCI_LOCAL_SPEED_LOW    2

/* Turnaround gap before each control transfer to a low-speed device. */
#define XHCI_LS_CTRL_GAP_MS     5

static u32 xhci_portsc_neutral(u32 portsc)
{
    u32 ro = XHCI_PORTSC_CCS | XHCI_PORTSC_OCA
             | (XHCI_PORTSC_SPEED_MASK << XHCI_PORTSC_SPEED_SHIFT)
             | XHCI_PORTSC_DEV_REMOVE;
    u32 rw = (XHCI_PORTSC_PLS_MASK << XHCI_PORTSC_PLS_SHIFT)
             | XHCI_PORTSC_PP | XHCI_PORTSC_WAKE_MASK;
    return portsc & (ro | rw);
}

/* Ack the RW1C change bits (CSC/PEC/WRC/OCC/PRC/PLC/CEC) of one port.
 * PED is RW1C too (writing 1 disables the port) and is deliberately
 * not part of the neutral value. */
static void xhci_port_ack(struct usb_xhci_s *xhci, u32 port)
{
    u32 portsc = XHCI_PORTSC(xhci, port);
    u32 changes = portsc & XHCI_PORTSC_CHANGE_MASK;
    if (changes)
        XHCI_PORTSC(xhci, port) = xhci_portsc_neutral(portsc) | changes;
}


static int xhci_step(int n)
{
    return n;
    //klog("XHCI", "step %d", n);
}

/* Write a 64-bit bus address into a controller's split low/high pair. */
static void xhci_set_64(volatile u32 *low, volatile u32 *high, dma_addr_t a)
{
    *low  = (u32)a;
    *high = (u32)(a >> 32);
}


#ifdef USB_USE_INTERRUPTS
static int g_xhci_intr_en;
static struct usb_xhci_s *g_xhci;

static void xhci_irq_handler(void *arg)
{
    struct usb_xhci_s *xhci = arg;

    /* Single-consumer design: the ISR only acknowledges the controller.
     * All event-ring draining happens from xhci_event_wait() and
     * xhci_poll_intr(), so the IRQ can never race a half-updated ring or
     * process the same TRB twice.  Write only the RW1C bit we intend to
     * clear; a read-modify-write could acknowledge unrelated status. */
    xhci->op->usbsts = XHCI_STS_EINT;
    xhci->ir->iman  |= XHCI_IMAN_IP;
}

static void xhci_intr_enable(struct usb_xhci_s *xhci, u8 irq)
{
    /* Install and unmask the CPU-side handler before the controller is
     * allowed to assert its interrupt.  Otherwise an event arriving
     * between INTE being set and IDT setup is delivered to no handler. */
    if (usb_irq_register(irq, xhci_irq_handler, xhci) != 0) {
        klog("XHCI", "could not register IRQ %d handler", irq);
        return;
    }
    idt_set_gate(0x20 + irq, usb_irq_stub(irq), 0x08, 0x8E);
    usb_irq_enable(irq);

    g_xhci = xhci;
    g_xhci_intr_en = 1;

    xhci->ir->iman |= XHCI_IMAN_IE;
    xhci->op->usbcmd |= XHCI_CMD_INTE;
    klog("XHCI", "interrupts enabled on IRQ %d", irq);
}
#endif

/*
 * Intel PCH xHCIs whose USB2 ports are switchable between EHCI and
 * xHCI (Panther/Lynx/Wildcat Point era).  If firmware left ports on
 * EHCI, the xHCI controller runs fine but every port reads empty -
 * exactly the "works in QEMU, 0 devices on real hardware" symptom.
 * Route all switchable ports to xHCI before touching the controller.
 */
static const struct {
    u16 devid;
    const char *name;
    int switchover;
} intel_xhci_ids[] = {
    { 0x1E31, "Panther Point",    1 },
    { 0x8C31, "Lynx Point",       1 },
    { 0x8C33, "Lynx Point",       1 },
    { 0x8D31, "Lynx Point-EX",    1 },
    { 0x9C31, "Lynx Point-LP",    1 },
    { 0x9C33, "Lynx Point-LP",    1 },
    { 0x9CB1, "Wildcat Point-LP", 1 },
    { 0x9CB2, "Wildcat Point-LP", 1 },
    /* modern controllers: no EHCI to fight with */
    { 0xA12F, "Sunrise Point-H",  0 },
    { 0x9D2F, "Sunrise Point-LP", 0 },
    { 0xA36D, "Cannon Lake/Comet Lake", 0 },
    { 0x34ED, "Ice Lake-LP",      0 },
    { 0xA0ED, "Tiger Lake-LP",    0 },
};

static void intel_usb_port_switchover(u8 bus, u8 dev, u8 func,
                                      u16 devid)
{
    /* Only switchable Intel PCHs (Panther Point, Lynx Point, etc.) need this handoff. */
    int switchable = 0;
    for (u32 i = 0; i < sizeof(intel_xhci_ids) / sizeof(intel_xhci_ids[0]); i++) {
        if (intel_xhci_ids[i].devid == devid && intel_xhci_ids[i].switchover) {
            switchable = 1;
            break;
        }
    }
    if (!switchable) {
        klog("XHCI", "Intel %04x does not require port switchover", devid);
        return;
    }

    /* The two masks are independent: an unusable USB3PRM must not skip
     * USB2 routing, and EHCI companion visibility does not gate routing
     * (firmware may hide the EHCI function but leave ports on it). */
    klog("XHCI", "Intel route: switching ports to xHCI");

    /* Enable SuperSpeed terminations first. */
    u32 usb3_mask = pci_config_read(bus, dev, func, PCI_INTEL_USB3PRM);
    if (usb3_mask && usb3_mask != 0xFFFFFFFF) {
        pci_config_write(bus, dev, func, PCI_INTEL_PSSEN, usb3_mask);
        u32 pssen_rb = pci_config_read(bus, dev, func, PCI_INTEL_PSSEN);
        klog("XHCI", "Intel USB3 ports enabled: mask=%08x readback=%08x",
             usb3_mask, pssen_rb);
    } else {
        klog("XHCI", "Intel USB3PRM=%08x, skipping USB3 enable", usb3_mask);
    }

    /* Then hand the switchable USB2 ports to xHCI. */
    u32 usb2_mask = pci_config_read(bus, dev, func, PCI_INTEL_USB2PRM);
    if (usb2_mask && usb2_mask != 0xFFFFFFFF) {
        pci_config_write(bus, dev, func, PCI_INTEL_XUSB2PR, usb2_mask);
        u32 xusb2pr_rb = pci_config_read(bus, dev, func, PCI_INTEL_XUSB2PR);
        klog("XHCI", "Intel USB2 ports routed: mask=%08x readback=%08x",
             usb2_mask, xusb2pr_rb);
    } else {
        klog("XHCI", "Intel USB2PRM=%08x, skipping USB2 routing", usb2_mask);
    }

    //usb_msleep(20);
}

/*
 * Wake the function to D0 via its Power Management capability.
 * Firmware parks unused controllers in D3; MMIO access to a D3 PCH
 * internal device is undefined and can freeze the whole board.
 *
 * Call this BEFORE programming BARs / the command register: if the
 * PM capability reports NoSoftReset=0, the D3->D0 transition may reset
 * config space.
 */
static int pci_set_d0(u8 bus, u8 dev, u8 func)
{
    xhci_step(2);

    /* Status register is the high half of dword 0x04; bit 4 says the
     * function has a capabilities list at all. */
    u32 stcmd = pci_config_read(bus, dev, func, 0x04);
    if (stcmd == 0xFFFFFFFF)
        return -1;
    if (!((stcmd >> 16) & 0x10))
        return 0;                       /* no capability list, no PM cap */

    u8 cap_ptr = pci_config_read_byte(bus, dev, func, PCI_CAPABILITIES) & 0xFC;
    for (int guard = 0; guard < 48 && cap_ptr >= 0x40; guard++) {
        u8 cap_id = pci_config_read_byte(bus, dev, func, cap_ptr);
        if (cap_id == 0xFF)
            return -1;
        if (cap_id == 0x01) {
            xhci_step(3);
            u8 pmcsr_offset = cap_ptr + 4;
            u8 dword_offset = pmcsr_offset & 0xFC;
            u32 shift = (pmcsr_offset & 3) * 8;
            u32 value = pci_config_read(bus, dev, func, dword_offset);
            u16 pmcsr = (value >> shift) & 0xFFFF;
            u8 state = pmcsr & 0x03;
            klog("XHCI", "pm cap at %02x, power state D%d",
                 cap_ptr, state);
            if (state != 0) {
                pmcsr &= ~0x0003u;
                pmcsr &= ~0x8000u;      /* writing 0 leaves PME_Status alone */
                pci_config_write_word(bus, dev, func, pmcsr_offset, pmcsr);
                xhci_step(4);
                usb_msleep(20);     /* D3 -> D0 transition time */
                xhci_step(5);
                value = pci_config_read(bus, dev, func, dword_offset);
                pmcsr = (value >> shift) & 0xFFFF;
                if ((pmcsr & 0x03) != 0) {
                    klog("XHCI", "failed to enter D0, PMCSR=%04x", pmcsr);
                    return -1;
                }
                klog("XHCI", "woke controller from D%d to D0",
                     state);
                if (!(pmcsr & 0x0008))
                    klog("XHCI", "NoSoftReset clear: config space may have been reset");
            }
            return 0;
        }
        u8 next = pci_config_read_byte(bus, dev, func, cap_ptr + 1) & 0xFC;
        if (next < 0x40 || next == cap_ptr)
            break;
        cap_ptr = next;
    }
    return 0;
}

// Diagnostic: show whatever serial-bus controllers ARE present.
static void pci_dump_serial_bus(void)
{
    for (int i = 0; i < pci_device_count(); i++) {
        struct pci_device *pd = pci_get_device(i);
        if (!pd || !pd->present)
            continue;
        if (pd->class_code != 0x0C || pd->subclass != 0x03)
            continue;
        const char *kind = pd->progif == 0x30 ? "xHCI"
                         : pd->progif == 0x20 ? "EHCI"
                         : pd->progif == 0x10 ? "OHCI"
                         : pd->progif == 0x00 ? "UHCI"
                         : "other";
        klog("XHCI", "hint: %s controller at %d:%d.%d (%04x:%04x)",
             kind, pd->bus, pd->dev, pd->func,
             pd->vendor_id, pd->device_id);
    }
}

// Max time to wait for port power to stabilize and links to report a
// device.  Real hardware needs up to ~100ms USB2 debounce plus USB3 link
// training; QEMU reports CCS instantly.
#define XHCI_TIME_POSTPOWER 600
#define XHCI_PAGE_SIZE      4096
#define XHCI_MAX_PORTS      128
#define XHCI_PORT_SETTLE_ATTEMPTS 60   /* 60 x 10ms = XHCI_TIME_POSTPOWER */
#define XHCI_PORT_STABLE_ATTEMPTS 10   /* 10 x 10ms of unchanged port count */

/* Event TRBs carry a DMA bus address.  Resolve it through the controller's
 * registered rings instead of treating it as a CPU virtual address. */
static struct xhci_ring *xhci_ring_from_dma(struct usb_xhci_s *xhci,
                                             dma_addr_t dma, u32 *index)
{
    for (u32 i = 0; i < xhci->ring_count; i++) {
        struct xhci_ring_ref *ref = &xhci->rings[i];
        dma_addr_t end = ref->dma + XHCI_RING_SIZE;
        if (dma >= ref->dma && dma < end) {
            *index = (u32)((dma - ref->dma) / sizeof(struct xhci_trb));
            return ref->ring;
        }
    }
    return NULL;
}

static int xhci_ring_register(struct usb_xhci_s *xhci, struct xhci_ring *ring)
{
    if (xhci->ring_count >= XHCI_MAX_RINGS) {
        klog("XHCI", "ring registry full - cannot register %p", ring);
        return -1;
    }
    xhci->rings[xhci->ring_count].dma = usb_dma_to_bus(ring->ring);
    xhci->rings[xhci->ring_count].ring = ring;
    xhci->ring_count++;
    return 0;
}

static void xhci_ring_unregister(struct usb_xhci_s *xhci,
                                 struct xhci_ring *ring)
{
    for (u32 i = 0; i < xhci->ring_count; i++) {
        if (xhci->rings[i].ring != ring)
            continue;
        xhci->rings[i] = xhci->rings[xhci->ring_count - 1];
        xhci->ring_count--;
        return;
    }
}

static const int speed_from_xhci[16] = {
    [0] = -1,
    [1] = USB_FULLSPEED,
    [2] = USB_LOWSPEED,
    [3] = USB_HIGHSPEED,
    [4] = USB_SUPERSPEED,
    [5 ... 15] = -1,
};

static const int speed_to_xhci[] = {
    [USB_FULLSPEED]  = 1,
    [USB_LOWSPEED]   = 2,
    [USB_HIGHSPEED]  = 3,
    [USB_SUPERSPEED] = 4,
};

static int wait_bit(volatile u32 *reg, u32 mask, int value, u32 timeout)
{
    u32 end = usb_now_ms() + timeout;
    u32 polls = 0;

    while ((*reg & mask) != (u32)value) {
        /* Poll cap is only a backstop: timeout is in milliseconds, so a
         * pause-loop count could never approximate it on real hardware. */
        if ((s32)(usb_now_ms() - end) >= 0 || ++polls > 0x0FFFFFFFu) {
            klog("XHCI", "register timeout (mask 0x%x want %d got %08x polls=%u)",
                 mask, value, *reg, polls);
            return -1;
        }
        asm volatile ("pause");
    }
    return 0;
}

/* Local IRQ-safe critical section for the event ring.  No generic
 * spin_lock_irqsave exists in this kernel, so save EFLAGS, mask local
 * interrupts, take the driver's own lock, and restore in reverse order. */
static u64 xhci_irq_flags_save(void)
{
    u64 flags;
    asm volatile ("pushfq; popq %0; cli" : "=r"(flags) : : "memory");
    return flags;
}

static void xhci_irq_flags_restore(u64 flags)
{
    if (flags & 0x200)
        asm volatile ("sti" : : : "memory");
}

static void xhci_event_lock(struct usb_xhci_s *xhci)
{
    while (__sync_lock_test_and_set(&xhci->event_lock, 1))
        asm volatile ("pause");
}

static void xhci_event_unlock(struct usb_xhci_s *xhci)
{
    __sync_lock_release(&xhci->event_lock);
}

static int xhci_port_valid(struct usb_xhci_s *xhci, u32 port)
{
    return port < xhci->ports && port < XHCI_MAX_PORTS;
}

static int xhci_slot_valid(struct usb_xhci_s *xhci, u32 slotid)
{
    return slotid != 0 && slotid <= xhci->slots;
}

/* Read the hardware Endpoint State (EP Context DW0 bits 2:0) for diagnostics.
 * 0=disabled, 1=running, 2=halted, 3=stopped, 4=error. */
static int xhci_ep_state(struct usb_xhci_s *xhci, u32 slotid, u32 epid)
{
    if (!xhci_slot_valid(xhci, slotid) || epid == 0 || epid > 31)
        return -1;

    dma_addr_t dma = ((dma_addr_t)xhci->devs[slotid].ptr_high << 32)
                     | xhci->devs[slotid].ptr_low;
    if (!dma)
        return -1;
    u8 *base = (u8 *)usb_dma_to_va(dma);
    if (!base)
        return -1;
    struct xhci_epctx *ep = (void *)(base + (epid << (5 + xhci->context64)));
    usb_dma_invalidate(ep, sizeof(*ep));
    return (int)(ep->ctx[0] & 0x7);
}

/* Speed ID (Slot Context DW0 bits 23:20, same encoding as PORTSC.Speed) of
 * the device that owns this slot, read from the output Device Context.
 * Returns -1 when the context is unavailable.  Reading it from the context
 * avoids depending on how struct usb_pipe stores its speed. */
static int xhci_slot_speed_id(struct usb_xhci_s *xhci, u32 slotid)
{
    if (!xhci_slot_valid(xhci, slotid))
        return -1;

    dma_addr_t dma = ((dma_addr_t)xhci->devs[slotid].ptr_high << 32)
                     | xhci->devs[slotid].ptr_low;
    if (!dma)
        return -1;
    struct xhci_slotctx *slot = usb_dma_to_va(dma);
    if (!slot)
        return -1;
    usb_dma_invalidate(slot, sizeof(*slot));
    return (int)((slot->ctx[0] >> 20) & 0xf);
}

/****************************************************************
 * Root hub
 ****************************************************************/
static int xhci_port_connected(u32 portsc)
{
    u32 speed;

    /* An unimplemented or broken port register often reads all-ones.
     * CCS would then be set and the port would look like a live device,
     * causing an Enable Slot that never completes. */
    if (!(portsc & XHCI_PORTSC_CCS) || portsc == 0xffffffff)
        return 0;
    speed = xhci_get_field(portsc, XHCI_PORTSC_SPEED);
    return speed >= 1 && speed <= 4;
}

static int xhci_hub_detect(struct usbhub_s *hub, u32 port)
{
    struct usb_xhci_s *xhci = container_of(hub->cntl, struct usb_xhci_s, usb);
    if (!xhci_port_valid(xhci, port)) {
        klog("XHCI", "detect for invalid port %u", port + 1);
        return 0;
    }
    return xhci_port_connected(XHCI_PORTSC(xhci, port));
}

// Reset device on port
static int xhci_hub_reset(struct usbhub_s *hub, u32 port)
{
    struct usb_xhci_s *xhci = container_of(hub->cntl, struct usb_xhci_s, usb);
    if (!xhci_port_valid(xhci, port)) {
        klog("XHCI", "reset for invalid port %u", port + 1);
        return -1;
    }

    u32 portsc = XHCI_PORTSC(xhci, port);
    if (!xhci_port_connected(portsc))
        // Device no longer connected (or port register is unusable)?!
        return -1;

    u32 speed = xhci_get_field(portsc, XHCI_PORTSC_SPEED);
    u32 pls = xhci_get_field(portsc, XHCI_PORTSC_PLS);
    int wait_wpr = 0;
    if (speed == 4) {
        /* USB3 link training to U0 is not a device reset: firmware may have
         * left the device already addressed.  Address Device then fails with
         * CC 4 (USB transaction error).  Give a still-training link a short
         * time to settle, then always issue a Warm Port Reset so the device
         * is in Default state before we send SET_ADDRESS. */
        u32 link_end = usb_now_ms() + 100;
        while (pls != PLS_U0 && pls != XHCI_LOCAL_PLS_INACTIVE) {
            if ((s32)(usb_now_ms() - link_end) >= 0) {
                klog("XHCI", "port %u never reached U0 (PLS=%u)",
                     port + 1, pls);
                return -1;
            }
            usb_msleep(1);
            portsc = XHCI_PORTSC(xhci, port);
            if (!(portsc & XHCI_PORTSC_CCS))
                return -1;
            pls = xhci_get_field(portsc, XHCI_PORTSC_PLS);
        }
        klog("XHCI", "port %u: warm port reset (PLS=%u)", port + 1, pls);
        wait_wpr = 1;
        portsc = XHCI_PORTSC(xhci, port);
        XHCI_PORTSC(xhci, port) = xhci_portsc_neutral(portsc)
                    | XHCI_PORTSC_WPR;
    } else if (pls == PLS_POLLING) {
        // A USB2 port - perform device reset
        XHCI_PORTSC(xhci, port) = xhci_portsc_neutral(portsc)
                    | XHCI_PORTSC_PR;
    } else {
        klog("XHCI", "port %u: no reset for link state %u", port + 1, pls);
        return -1;
    }

    // Wait for device to complete reset and be enabled
    u32 end = usb_now_ms() + 200;
    for (;;) {
        portsc = XHCI_PORTSC(xhci, port);
        if (!(portsc & XHCI_PORTSC_CCS))
            // Device disconnected during reset
            return -1;
        if ((portsc & XHCI_PORTSC_PED)
            && (!wait_wpr || !(portsc & XHCI_PORTSC_WPR)))
            // Reset complete: PED is set and WPR has been cleared by HW.
            break;
        if ((s32)(usb_now_ms() - end) >= 0) {
            klog("XHCI", "port %u reset timeout (portsc=%08x)",
                 port + 1, portsc);
            return -1;
        }
        usb_msleep(1);
    }

    // Clear PRC/WRC/PEC/CSC/PLC left over from the reset.
    xhci_port_ack(xhci, port);

    int rc = speed_from_xhci[xhci_get_field(portsc, XHCI_PORTSC_SPEED)];
    if (rc < 0) {
        klog("XHCI", "port %u reset with invalid speed %u", port + 1,
             xhci_get_field(portsc, XHCI_PORTSC_SPEED));
        return -1;
    }
    klog("XHCI", "port %u enabled, speed %d", port + 1, rc);
    return rc;
}

static void xhci_hub_disconnect(struct usbhub_s *hub, u32 port)
{
    (void)hub;
    (void)port;
    // XXX - should turn the port power off.
}

static struct usbhub_op_s xhci_hub_ops = {
    .detect = xhci_hub_detect,
    .reset = xhci_hub_reset,
    .disconnect = xhci_hub_disconnect,
};

// Show raw port state so stuck bring-up is diagnosable on real boards.
static void xhci_dump_ports(struct usb_xhci_s *xhci)
{
    for (u32 i = 0; i < xhci->ports; i++) {
        u32 portsc = XHCI_PORTSC(xhci, i);
        klog("XHCI", "port %d: portsc=%08x", i + 1,
             portsc);
        if (portsc & XHCI_PORTSC_CCS)
            klog("XHCI", "port %d connected speed-id=%d link=%d%s",
                 i + 1,
                 xhci_get_field(portsc, XHCI_PORTSC_SPEED),
                 xhci_get_field(portsc, XHCI_PORTSC_PLS),
                 (portsc & XHCI_PORTSC_PED) ? " enabled" : " not-enabled");
    }
}

// Find any devices connected to the root hub.
static int xhci_check_ports(struct usb_xhci_s *xhci)
{
    klog("XHCI", "scanning %d ports", xhci->ports);

    /* Clear stale change bits (e.g. WRC left set by firmware) so they
     * cannot generate spurious port-change events later. */
    for (u32 i = 0; i < xhci->ports; i++)
        xhci_port_ack(xhci, i);

    /* Wait for port power to stabilize and links to settle.  Use a fixed
     * iteration count rather than a TSC deadline: if calibration or the
     * TSC is broken on real firmware, the time-based loop never exited
     * and the boot stopped right here with "scanning N ports".
     *
     * Do not stop at the first port that shows CCS: a fast USB2 device
     * would end the wait before slower USB3 links finish training.  Wait
     * until the connected-port count has been unchanged for a while. */
    int found = 0;
    int last_found = -1;
    u32 stable = 0;
    u32 attempt = 0;
    for (; attempt < XHCI_PORT_SETTLE_ATTEMPTS; attempt++) {
        found = 0;
        if ((attempt & 7) == 0)
            klog("XHCI", "port settle attempt %u of %u",
                 attempt, XHCI_PORT_SETTLE_ATTEMPTS);
        for (u32 i = 0; i < xhci->ports; i++) {
            u32 portsc;

            /* First pass logs each MMIO read so a controller that hangs
             * on one port register is identifiable from the serial log. */
            if (attempt == 0)
                klog("XHCI", "settle: reading port %u", i + 1);
            portsc = XHCI_PORTSC(xhci, i);
            if (attempt == 0)
                klog("XHCI", "settle: port %u PORTSC=%08x%s", i + 1,
                     portsc, xhci_port_connected(portsc) ? " connected" : "");
            if (xhci_port_connected(portsc))
                found++;
        }
        if (found && found == last_found) {
            if (++stable >= XHCI_PORT_STABLE_ATTEMPTS)
                break;
        } else {
            stable = 0;
        }
        last_found = found;
        usb_msleep(10);
    }
    klog("XHCI", "port settle done: attempt=%u found=%d", attempt, found);

    /* Enumeration gives each port a 200ms attach window.  On a 17-port
     * controller that means 3.4 seconds of empty-port polling, which on
     * real hardware looks like a stall.  Only hand usb_enumerate() the
     * ports that actually reported a connection. */
    u32 connected[XHCI_MAX_PORTS];
    u32 connected_count = 0;
    for (u32 i = 0; i < xhci->ports && connected_count < XHCI_MAX_PORTS; i++) {
        u32 portsc = XHCI_PORTSC(xhci, i);
        if (!xhci_port_connected(portsc))
            continue;
        connected[connected_count++] = i;
        klog("XHCI", "port %u connected: speed-id=%u link-state=%u%s",
             i + 1, xhci_get_field(portsc, XHCI_PORTSC_SPEED),
             xhci_get_field(portsc, XHCI_PORTSC_PLS),
             (portsc & XHCI_PORTSC_PED) ? " enabled" : "");
    }
    klog("XHCI", "%u of %u ports connected", connected_count,
         xhci->ports);

    struct usbhub_s hub;
    klibc.memset(&hub, 0, sizeof(hub));
    hub.cntl = &xhci->usb;
    hub.portcount = xhci->ports;
    hub.portlist = connected;
    hub.portlist_count = connected_count;
    hub.op = &xhci_hub_ops;
    usb_enumerate(&hub);
    klog("XHCI", "enumeration complete, devices=%u", hub.devcount);

    if (!hub.devcount) {
        klog("XHCI", "no devices - dumping raw port state:");
        xhci_dump_ports(xhci);
    }
    return hub.devcount;
}

/****************************************************************
 * Setup
 ****************************************************************/
#define XHCI_XECP_LEGSUP      1
#define XHCI_LEGSUP_BIOS_OWN  (1 << 16)
#define XHCI_LEGSUP_OS_OWN    (1 << 24)

/* USBLEGCTLSTS (legacy support capability, dword 1), xHCI spec 7.1.2 */
#define XHCI_LEGCTL_SMI_ENABLES ((1u << 0) | (1u << 4) | (1u << 13) \
                                 | (1u << 14) | (1u << 15))
#define XHCI_LEGCTL_RW1C_STS    ((1u << 20) | (7u << 29))
#define XHCI_LEGCTL_ACK_OWN_STS (7u << 29)   /* ownership/PCI cmd/BAR SMIs */

/*
 * Take controller ownership from the BIOS/SMI handler (xHCI spec 7.1).
 * QEMU has no legacy support capability; most real firmware does, and
 * while it owns the controller ports may never report a device.
 */
static void xhci_bios_handoff(struct usb_xhci_s *xhci)
{
    u32 off = (xhci->caps->hccparams >> 16) & 0xffff;
    klog("XHCI", "handoff: hccparams=%08x xecp_off=%04x",
         xhci->caps->hccparams, off);
    /* offsets are in 32-bit words from BAR0; stay inside our 64K map */
    if (!off || off >= 0x4000) {
        klog("XHCI", "no extended caps (no BIOS handoff needed)");
        return;
    }

    volatile u32 *base = (volatile u32 *)(unsigned long)xhci->caps;
    volatile u32 *cap = base + off;
    for (int guard = 0; guard < 32; guard++) {
        u32 woff = (u32)(cap - base);
        if (woff >= 0x4000)
            break;              /* ran past the mapped region */

        u32 id = cap[0] & 0xff;
        u32 next = (cap[0] >> 16) & 0xffff;
        klog("XHCI", "xecp id=%u at %04x next=%u", id, woff, next);

        if (id == XHCI_XECP_LEGSUP) {
            // Claim ownership and wait for BIOS to let go.
            klog("XHCI", "writing OS-owned semaphore");
            cap[0] |= XHCI_LEGSUP_OS_OWN;
            klog("XHCI", "waiting for BIOS to release");
            if (wait_bit(&cap[0], XHCI_LEGSUP_BIOS_OWN, 0, 2000))
                klog("XHCI", "warning: BIOS kept xHCI ownership");
            else
                klog("XHCI", "BIOS handoff complete");
            // Silence firmware SMI sources: read-modify-write so reserved
            // bits are preserved, clear only the SMI enables, and write 1
            // to the ownership/PCI-command/BAR status bits (RW1C) to ack
            // them.  Other RW1C bits are written as 0 (left untouched).
            u32 ctl = cap[1];
            ctl &= ~XHCI_LEGCTL_SMI_ENABLES;
            ctl &= ~XHCI_LEGCTL_RW1C_STS;
            ctl |= XHCI_LEGCTL_ACK_OWN_STS;
            cap[1] = ctl;
            klog("XHCI", "SMI enables cleared (legctl %08x -> %08x)",
                 ctl, cap[1]);
            return;
        }
        if (!next)
            break;
        cap += next;
    }
    klog("XHCI", "no legacy support capability found");
}

/*
 * Disarm USB legacy SMIs at the root clock generator.  This board's
 * firmware guards its device MMIO so aggressively that even READING
 * the EHCI legacy block freezes it - but the PCH PMC exposes SMI_EN
 * as plain I/O ports at ACPI PMBASE+0x30, with dedicated bits for
 * the legacy USB handlers (Intel PCH / ICH SMI_EN layout):
 *   bit 3 LEGACY_USB_EN, bit 17 LEGACY_USB2_EN, bit 18 INTEL_USB2_EN
 * (bits 13/14 are TCO_EN / PERIODIC_EN and must NOT be touched.)
 * PMBASE comes from the LPC bridge (D31:F0 @0x40).
 * Only the USB sources are cleared - global SMI stays enabled.
 *
 * NOTE: nothing in this file calls this function; it is kept for boards
 * where the firmware SMI handler still owns USB after the xHCI handoff.
 */
#define PCH_ACPI_CNTL           0x44
#define PCH_ACPI_EN             0x80        /* ACPI_CNTL bit 7 */
#define PCH_SMI_EN_LEGACY_USB   (1u << 3)
#define PCH_SMI_EN_LEGACY_USB2  (1u << 17)
#define PCH_SMI_EN_INTEL_USB2   (1u << 18)

static void __attribute__((unused)) pch_disable_usb_smi(void)
{
    /* The FADT's pm1a_cnt_blk can be stale on this board - trust the
     * LPC bridge (D31:F0) instead: PMBASE @0x40, ACPI_EN is bit 7 of
     * ACPI_CNTL @0x44 (bits 2:0 are SCI_IRQ_SEL and must not change). */
    u32 lpc_raw = pci_config_read(0, 31, 0, 0x40);
    u16 lpc_base = (u16)(lpc_raw & 0xFF80);
    u32 cntl_dw = pci_config_read(0, 31, 0, PCH_ACPI_CNTL);
    u8 cntl = (u8)(cntl_dw & 0xFF);

    u32 fadt_cnt = acpi_fadt ? acpi_fadt->pm1a_cnt_blk : 0;
    u16 fadt_base = fadt_cnt ? (u16)(fadt_cnt - 0x04) : 0;

    klog("XHCI", "lpc pmbase raw=%08x -> %04x, acpi_cntl=%02x | fadt=%04x",
         lpc_raw, lpc_base, cntl, fadt_base);

    u16 pmbase;
    int have_lpc = (lpc_raw != 0xFFFFFFFF && lpc_base != 0);

    if (!have_lpc) {
        /* no LPC bridge visible (e.g. QEMU): trust FADT instead */
        klog("XHCI", "LPC PMBASE unreadable - using fadt=%04x",
             fadt_base);
        pmbase = fadt_base;
    } else {
        if (!(cntl & PCH_ACPI_EN)) {
            klog("XHCI", "acpi io decode disabled - enabling");
            pci_config_write_word(0, 31, 0, PCH_ACPI_CNTL,
                                  (u16)((cntl_dw & 0xFFFF) | PCH_ACPI_EN));
        }
        pmbase = lpc_base;
    }
    if (!pmbase) {
        klog("XHCI", "no usable PMBASE - cannot disarm usb smis");
        return;
    }

    klog("XHCI", "reading smi_en");
    u32 en = inl(pmbase + 0x30);
    u32 usb_bits = PCH_SMI_EN_LEGACY_USB | PCH_SMI_EN_LEGACY_USB2
                   | PCH_SMI_EN_INTEL_USB2;
    klog("XHCI", "smi_en=%08x", en);

    if (!(en & usb_bits)) {
        /* nothing to disarm - and on some firmwares writing this PMC
         * register at all wedges the box, so leave it alone */
        klog("XHCI", "usb legacy smis already clear - not writing");
        return;
    }

    en &= ~usb_bits;
    klog("XHCI", "writing smi_en=%08x", en);
    outl(pmbase + 0x30, en);

    klog("XHCI", "smi_en readback");
    u32 rb = inl(pmbase + 0x30);
    klog("XHCI", "smi_en after=%08x%s", rb,
         (rb & usb_bits) ? " USB-BITS-STILL-SET" : "");

    /* SMI_STS USB bits mirror the underlying event and are read-only;
     * just log them. */
    u32 sts = inl(pmbase + 0x34);
    klog("XHCI", "smi_sts=%08x", sts);
}

#ifdef USB_EHCI_DISARM
/*
 * Optional direct EHCI legacy-block takeover. Some firmware freezes on EHCI
 * MMIO access, so use the PCH SMI_EN path by default and enable this only for
 * boards where direct EHCI access has been verified safe.
 */
static void ehci_disarm_legacy(void)
{
#ifdef USB_NO_EHCI_DISARM
    klog("XHCI", "skipping EHCI legacy disarm");
#else
    for (int i = 0; i < pci_device_count(); i++) {
        struct pci_device *pd = pci_get_device(i);
        if (!pd || !pd->present)
            continue;
        if (pd->class_code != 0x0C || pd->subclass != 0x03
            || pd->progif != 0x20)
            continue;

        u32 bar = pd->bar[0] & 0xFFFFFFF0;
        klog("XHCI", "ehci %02x:%02x.%d (%04x:%04x) bar=%08x",
             pd->bus, pd->dev, pd->func,
             pd->vendor_id, pd->device_id, bar);
        if (!bar)
            continue;

        /* same bring-up ritual as the xHCI side: D0 wake, then memory
         * decode - touching MMIO on a parked/disabled function is what
         * wedges boards */
        pci_set_d0(pd->bus, pd->dev, pd->func);
        u32 cmd = pci_config_read(pd->bus, pd->dev, pd->func,
                                  PCI_COMMAND);
        pci_config_write(pd->bus, pd->dev, pd->func, PCI_COMMAND,
                         (cmd & 0xFFFF) | 0x0002);
        klog("XHCI", "ehci: d0 + mem decode done");

        mmio_map_uc(bar, 0x1000);
        klog("XHCI", "ehci: mapped");

        volatile u32 *legsup = (volatile u32 *)
            ((unsigned long)bar + 0x60);
        volatile u32 *ctlsts = (volatile u32 *)
            ((unsigned long)bar + 0x64);
        u32 ls = *legsup;
        u32 cs = *ctlsts;
        klog("XHCI", "ehci legsup=%08x ctlsts=%08x", ls, cs);
        if (!ls || ls == 0xFFFFFFFF)
            continue;               /* no legacy block implemented */

        /* silence SMI sources first, then claim ownership */
        *ctlsts = 0;
        klog("XHCI", "ehci: smi sources cleared");
        *legsup |= (1 << 24);
        klog("XHCI", "ehci: os-owned set");
        if (wait_bit(legsup, (1 << 16), 0, 500))
            klog("XHCI", "ehci: BIOS kept ownership");
        else
            klog("XHCI", "ehci: legacy disarmed");
    }
#endif
}
#endif

static int configure_xhci(struct usb_xhci_s *xhci)
{
    u32 reg;
    int rc = -1;

    xhci_step(180);
    xhci->devs = usb_dma_alloc(sizeof(*xhci->devs) * (xhci->slots + 1));
    if (!xhci->devs) {
        klog("XHCI", "DMA allocation failed: device context table (%u pages free)",
             pmm_get_free_pages());
        goto fail;
    }
    xhci_step(181);
    xhci->eseg = usb_dma_alloc(sizeof(*xhci->eseg));
    if (!xhci->eseg) {
        klog("XHCI", "DMA allocation failed: event segment table (%u pages free)",
             pmm_get_free_pages());
        goto fail;
    }
    xhci_step(182);
    xhci->cmds = usb_dma_alloc(sizeof(*xhci->cmds));
    if (!xhci->cmds) {
        klog("XHCI", "DMA allocation failed: command ring (%u pages free)",
             pmm_get_free_pages());
        goto fail;
    }
    xhci_step(183);
    xhci->evts = usb_dma_alloc(sizeof(*xhci->evts));
    if (!xhci->evts) {
        klog("XHCI", "DMA allocation failed: event ring (%u pages free)",
             pmm_get_free_pages());
        goto fail;
    }
    xhci_step(184);

    reg = xhci->op->usbcmd;
    xhci_step(185);
    klog("XHCI", "usbcmd=%08x, halting controller", reg);
    if (reg & XHCI_CMD_RS) {
        reg &= ~XHCI_CMD_RS;
        xhci->op->usbcmd = reg;
    }
    if (wait_bit(&xhci->op->usbsts, XHCI_STS_HCH, XHCI_STS_HCH, 32) != 0) {
        klog("XHCI", "failed to halt controller before reset");
        goto fail;
    }
    xhci_step(186);

    xhci->op->usbcmd = XHCI_CMD_HCRST;
    if (wait_bit(&xhci->op->usbcmd, XHCI_CMD_HCRST, 0, 1000) != 0) {
        klog("XHCI", "HCRST timed out");
        goto fail;
    }
    xhci_step(187);
    if (wait_bit(&xhci->op->usbsts, XHCI_STS_CNR, 0, 1000) != 0) {
        klog("XHCI", "CNR never cleared after reset");
        goto fail;
    }
    xhci_step(188);

    // PORTSC.PP is writable only when HCCPARAMS1 advertises PPC.
    // Firmware normally leaves Lynx Point ports powered; avoid rewriting
    // PORTSC unless a port is explicitly found unpowered.
    u32 hccparams = xhci->caps->hccparams;
    klog("XHCI", "post-reset: hccparams=%08x ports=%u", hccparams,
         xhci->ports);
    xhci_step(189);
    int port_power_changed = 0;
    if (hccparams & XHCI_HCC_PPC) {
        for (u32 i = 0; i < xhci->ports; i++) {
            u32 portsc = XHCI_PORTSC(xhci, i);
            klog("XHCI", "post-reset: port %u portsc=<%08x>", i + 1,
                 portsc);
            if (!(portsc & XHCI_PORTSC_PP)) {
                klog("XHCI", "post-reset: powering port %u", i + 1);
                XHCI_PORTSC(xhci, i) = XHCI_PORTSC_PP;
                port_power_changed = 1;
            }
        }
    }
    klog("XHCI", "post-reset: port power pass complete");
    xhci_step(190);
    if (port_power_changed)
        usb_msleep(20);
    xhci_step(191);

    klog("XHCI", "controller reset, programming rings");

    /* MaxSlotsEn is reset to 0 by HCRST.  Without it the controller
     * rejects Enable Slot and enumeration stalls after the rings are
     * programmed. */
    xhci->op->config = xhci->slots;
    if ((xhci->op->config & 0xff) != xhci->slots) {
        klog("XHCI", "MaxSlotsEn write failed (got %u want %u)",
             xhci->op->config & 0xff, xhci->slots);
        goto fail;
    }
    klog("XHCI", "MaxSlotsEn=%u", xhci->slots);

    xhci_set_64(&xhci->op->dcbaap_low, &xhci->op->dcbaap_high,
                usb_dma_to_bus(xhci->devs));
    xhci_set_64(&xhci->op->crcr_low, &xhci->op->crcr_high,
                usb_dma_to_bus(xhci->cmds) | 1);
    xhci->cmds->cs = 1;
    if (xhci_ring_register(xhci, xhci->cmds) != 0)
        goto fail;
    usb_dma_flush(xhci->cmds->ring, XHCI_RING_SIZE);

    xhci->eseg->ptr_low = (u32)usb_dma_to_bus(xhci->evts);
    xhci->eseg->ptr_high = (u32)(usb_dma_to_bus(xhci->evts) >> 32);
    xhci->eseg->size = XHCI_RING_ITEMS;
    usb_dma_flush(xhci->eseg, sizeof(*xhci->eseg));
    xhci->evts->cs = 1;
    usb_dma_flush(xhci->evts->ring, XHCI_RING_SIZE);

    /* Spec order (4.9.4 / SeaBIOS): ERSTSZ, ERDP, then ERSTBA last -
     * writing ERSTBA is what starts the event ring state machine. */
    xhci->ir->erstsz = 1;
    xhci_set_64(&xhci->ir->erdp_low, &xhci->ir->erdp_high,
                usb_dma_to_bus(xhci->evts));
    xhci_set_64(&xhci->ir->erstba_low, &xhci->ir->erstba_high,
                usb_dma_to_bus(xhci->eseg));

    reg = xhci->caps->hcsparams2;
    u32 spb = (reg >> 21 & 0x1f) << 5 | reg >> 27;
    if (spb > 1024) {
        /* garbage readback means the BAR is not what we think it is */
        klog("XHCI", "implausible scratchpad count <%d> - aborting", spb);
        goto fail;
    }
    if (spb) {
        xhci->spba = usb_dma_alloc(sizeof(*xhci->spba) * spb);
        if (!xhci->spba) {
            klog("XHCI", "no memory for scratchpad buffers");
            goto fail;
        }
        xhci->spb = spb;
        for (u32 i = 0; i < spb; i++) {
            void *pad = usb_dma_alloc_aligned(XHCI_PAGE_SIZE,
                                              XHCI_PAGE_SIZE);
            if (!pad) {
                klog("XHCI", "no memory for scratchpad page %u/%u",
                     i + 1, spb);
                goto fail;
            }
            xhci->spba[i] = usb_dma_to_bus(pad);
        }
        usb_dma_flush(xhci->spba, sizeof(*xhci->spba) * spb);
        xhci_set_64(&xhci->devs[0].ptr_low, &xhci->devs[0].ptr_high,
                    usb_dma_to_bus(xhci->spba));
    }
    usb_dma_flush(xhci->devs, sizeof(*xhci->devs) * (xhci->slots + 1));
    xhci_step(192);

    klog("XHCI", "starting controller");
    reg = xhci->op->usbcmd;
    reg |= XHCI_CMD_RS;
    xhci->op->usbcmd = reg;
    if (wait_bit(&xhci->op->usbsts, XHCI_STS_HCH, 0, 100) != 0) {
        klog("XHCI", "controller failed to start (HCH stuck)");
        goto fail;
    }
    klog("XHCI", "controller running, %d ports %d slots",
         xhci->ports, xhci->slots);
    xhci_step(193);

    // Find devices
    int count = xhci_check_ports(xhci);
    if (count == 0)
        klog("XHCI", "controller running, no USB device(s) found or enumerated");
    else
        klog("XHCI", "enumeration done, devices <%d>", count);
    xhci_step(194);

    rc = 0;
    goto out;

fail:
    /* Stop controller DMA before releasing the buffers it can touch. */
    if (xhci->op) {
        reg = xhci->op->usbcmd;
        if (reg & XHCI_CMD_RS) {
            reg &= ~XHCI_CMD_RS;
            xhci->op->usbcmd = reg;
            if (wait_bit(&xhci->op->usbsts, XHCI_STS_HCH,
                         XHCI_STS_HCH, 100) != 0)
                klog("XHCI", "cleanup: controller did not halt");
        }
    }

    xhci_ring_unregister(xhci, xhci->cmds);
    xhci->ring_count = 0;

    if (xhci->spba) {
        for (u32 i = xhci->spb; i > 0; i--) {
            void *pad = usb_dma_to_va(xhci->spba[i - 1]);
            if (pad)
                usb_dma_free(pad, XHCI_PAGE_SIZE, XHCI_PAGE_SIZE);
        }
        usb_dma_free(xhci->spba, sizeof(*xhci->spba) * xhci->spb, 0);
        xhci->spba = NULL;
        xhci->spb = 0;
    }
    if (xhci->evts) {
        usb_dma_free(xhci->evts, sizeof(*xhci->evts), 0);
        xhci->evts = NULL;
    }
    if (xhci->cmds) {
        usb_dma_free(xhci->cmds, sizeof(*xhci->cmds), 0);
        xhci->cmds = NULL;
    }
    if (xhci->eseg) {
        usb_dma_free(xhci->eseg, sizeof(*xhci->eseg), 0);
        xhci->eseg = NULL;
    }
    if (xhci->devs) {
        usb_dma_free(xhci->devs,
                     sizeof(*xhci->devs) * (xhci->slots + 1), 0);
        xhci->devs = NULL;
    }

out:
    return rc;
}

int xhci_setup(void)
{
    u8 bus = 0, dev = 0, func = 0;

    // 1. strict class match (0C/03/30)
    int found = pci_find_class(XHCI_PCI_CLASS, XHCI_PCI_SUBCLASS,
                               XHCI_PCI_PROGIF, &bus, &dev, &func);
    // 2. any serial-USB progif (some firmware mislabels progif)
    if (found != 0) {
        found = pci_find_class(XHCI_PCI_CLASS, XHCI_PCI_SUBCLASS,
                               0xFF, &bus, &dev, &func);
        if (found == 0)
            klog("XHCI", "found xHCI with unusual progif 0x%02x",
                 pci_config_read(bus, dev, func, PCI_PROGIF) >> 8
                     & 0xff);
    }
    // 3. known Intel vendor/device IDs (class codes can be hidden)
    if (found != 0) {
        for (u32 i = 0;
             i < sizeof(intel_xhci_ids) / sizeof(intel_xhci_ids[0]); i++) {
            struct pci_device *pd =
                pci_find_vendev(PCI_VENDOR_INTEL, intel_xhci_ids[i].devid);
            if (!pd)
                continue;
            bus = pd->bus;
            dev = pd->dev;
            func = pd->func;
            found = 0;
            klog("XHCI", "matched Intel %s by device ID",
                 intel_xhci_ids[i].name);
            break;
        }
    }
    if (found != 0) {
        klog("XHCI", "no xHCI controller found");
        pci_dump_serial_bus();
        return -1;
    }

    u32 dv = pci_config_read(bus, dev, func, PCI_VENDOR_ID);
    u16 ven = dv & 0xFFFF;
    u16 devid = dv >> 16;
    klog("XHCI", "probing %04x:%04x at %d:%d.%d", ven, devid,
         bus, dev, func);
    xhci_step(1);

    // Firmware may have parked the controller in D3 - wake it first.
    if (pci_set_d0(bus, dev, func) != 0) {
        klog("XHCI", "could not power controller to D0");
        return -1;
    }
    xhci_step(6);

    /* BAR0 decode: bit 0 selects I/O (invalid for xHCI), bits 2:1 select
     * 32-bit memory, reserved, or 64-bit memory.  Only a 64-bit BAR has a
     * high half in BAR1; reading BAR1 unconditionally can turn a perfectly
     * valid 32-bit BAR into a false "above 4GB" failure. */
    u32 bar_raw = pci_config_read(bus, dev, func, PCI_BAR0);
    if (!bar_raw || bar_raw == 0xFFFFFFFF || (bar_raw & 1)) {
        klog("XHCI", "BAR0 invalid or I/O-mapped (%08x)", bar_raw);
        return -1;
    }
    u32 bar_type = (bar_raw >> 1) & 0x3;
    u64 mmio_phys = bar_raw & ~0xFull;
    if (bar_type == 0x2) {
        u32 bar_high = pci_config_read(bus, dev, func, PCI_BAR0 + 4);
        mmio_phys |= (u64)bar_high << 32;
        if (bar_high) {
            klog("XHCI", "BAR0 above 4GB (%08x%08x) unsupported",
                 bar_high, bar_raw & ~0xFull);
            return -1;
        }
    } else if (bar_type != 0x0) {
        klog("XHCI", "BAR0 has unsupported memory type %u (%08x)",
             bar_type, bar_raw);
        return -1;
    }
    u32 bar = (u32)mmio_phys;
    if (!bar || bar == 0xFFFFFFF0) {
        klog("XHCI", "BAR0 decoded to invalid address %08x", bar);
        return -1;
    }
    klog("XHCI", "BAR0 %08x (%s memory)", bar,
         bar_type == 0x2 ? "64-bit" : "32-bit");
    xhci_step(10);

    // Enable memory decode ONLY (SeaBIOS-style).  Bus mastering is
    // deferred until the register readback proves sane - flipping on
    // DMA access mid-handoff makes some firmware SMI handlers act up.
    // Upper 16 bits (status) are written as zero: status bits are
    // RW1C, echoing stale errors back would ack/clear them.
    u32 cmd = pci_config_read(bus, dev, func, PCI_COMMAND);
    klog("XHCI", "pci command=%08x", cmd);
    xhci_step(11);
    klog("XHCI", "enabling mem decode");
    pci_config_write(bus, dev, func, PCI_COMMAND,
                     (cmd & 0xFFFF) | 0x0002);
    xhci_step(12);

    klog("XHCI", "mapping mmio at %08x", bar);
    mmio_map_uc(bar, 0x10000);
    klog("XHCI", "mmio mapped");
    xhci_step(13); //passes on real hardware

    struct usb_xhci_s *xhci = usb_alloc(sizeof(*xhci));
    if (!xhci) {
        klog("XHCI", "no memory for controller state");
        return -1;
    }
    xhci_step(130);

    volatile struct xhci_caps *caps = (void *)(unsigned long)bar;
    xhci->caps = caps;

    /* Validate the basic capability block BEFORE walking extended
     * capabilities or claiming BIOS ownership.  A dead/unassigned BAR
     * reads as all-1s (or 0); deriving offsets from it can wedge a board. */
    klog("XHCI", "reading capability registers at BAR0=%08x", bar);
    u32 caplength = caps->caplength;
    u32 hciver    = caps->hciversion;
    u32 hcs1      = caps->hcsparams1;
    u32 hcc       = caps->hccparams;
    u32 dboff     = caps->dboff & ~3u;
    u32 rtsoff    = caps->rtsoff & ~3u;
    klog("XHCI", "caplength=%02x ver=%04x hcs1=%08x hcc=%08x "
         "dboff=%08x rtsoff=%08x", caplength, hciver, hcs1, hcc,
         dboff, rtsoff);
    xhci_step(14);

    if (caplength < 0x20 || caplength >= 0x100
        || hciver == 0 || hciver == 0xFFFF
        || hcc == 0xFFFFFFFF
        || !hcs1 || hcs1 == 0xFFFFFFFF) {
        klog("XHCI", "caps readback invalid "
             "(caplen=%02x ver=%04x hcs1=%08x hcc=%08x) - BAR unusable",
             caplength, hciver, hcs1, hcc);
        goto fail;
    }

    xhci->ports = (hcs1 >> 24) & 0xff;
    xhci->slots = hcs1 & 0xff;
    xhci->context64 = (hcc & 0x04) ? 1 : 0;
    xhci->usb.type = USB_TYPE_XHCI;

    if (!xhci->ports || !xhci->slots
        || xhci->ports > XHCI_MAX_PORTS || xhci->slots > 128) {
        klog("XHCI", "implausible ports/slots (%d/%d)",
             xhci->ports, xhci->slots);
        goto fail;
    }
    if (dboff < 0x100 || rtsoff < 0x100
        || dboff >= 0x10000 || rtsoff >= 0x10000) {
        klog("XHCI", "implausible dboff/rtsoff (%08x/%08x)",
             dboff, rtsoff);
        goto fail;
    }

    xhci->op = (void *)((unsigned long)caps + caplength);
    xhci->pr = (void *)((unsigned long)caps + caplength + 0x400);
    xhci->db = (void *)((unsigned long)caps + dboff);
    xhci->ir = (void *)((unsigned long)caps + rtsoff + 0x20);

    /* Now that the capability block is known-good, walk extended caps and
     * take ownership from the BIOS/SMI handler. */
    klog("XHCI", "starting xHCI BIOS handoff");
    xhci_bios_handoff(xhci);
    xhci_step(138);

    // Registers read back sane - now allow DMA.
    klog("XHCI", "enabling bus master");
    pci_config_write(bus, dev, func, PCI_COMMAND,
                     (cmd & 0xFFFF) | 0x0006);
    xhci_step(16);

    klog("XHCI", "controller %04x:%04x at PCI %d:%d.%d BAR0 0x%x (%d ports, %d slots, %d-byte ctx)",
         ven, devid, bus, dev, func, bar, xhci->ports, xhci->slots,
         xhci->context64 ? 64 : 32);
    xhci_step(17);

#ifdef USB_EHCI_DISARM
    ehci_disarm_legacy();
#endif

    // Keep the Intel route switch in the same stage as the BIOS handoff:
    // the board can stay EHCI-owned until we explicitly send it to xHCI,
    // and doing this later leaves the controller half-owned while we probe.
    if (ven == PCI_VENDOR_INTEL)
        intel_usb_port_switchover(bus, dev, func, devid);
    xhci_step(18);

    if (configure_xhci(xhci) != 0)
        goto fail;

#ifdef USB_USE_INTERRUPTS
    /* Route the controller's PCI interrupt line to our dispatcher and
     * let the hardware assert it.  The poll path keeps working as a
     * fallback: xhci_event_wait() sees the same ring state the ISR
     * updates, so completion is observed either way.  Only legacy PIC
     * lines (1..15) map onto the 0x20+irq gates installed below. */
    u8 irq = pci_config_read(bus, dev, func, PCI_INTERRUPT_LINE) & 0xff;
    if (irq && irq < 16) {
        /* Make sure INTx is not masked (command bit 10). */
        u32 c = pci_config_read(bus, dev, func, PCI_COMMAND);
        if (c & 0x0400)
            pci_config_write(bus, dev, func, PCI_COMMAND,
                             (c & 0xFFFF) & ~0x0400u);
        xhci_intr_enable(xhci, irq);
    } else {
        klog("XHCI", "no usable PCI interrupt line (%u) - staying poll-based",
             irq);
    }
#endif

    return 0;

fail:
#ifdef USB_USE_INTERRUPTS
    if (g_xhci == xhci) {
        g_xhci = NULL;
        g_xhci_intr_en = 0;
    }
#endif
    usb_dma_free(xhci, sizeof(*xhci), 0);
    return -1;
}

/****************************************************************
 * End point communication
 ****************************************************************/
// Signal the hardware to process events on a TRB ring
static void xhci_doorbell(struct usb_xhci_s *xhci, u32 slotid, u32 value)
{
    /* DCI lives in bits 7:0 and Stream ID in bits 31:16; no other bit is
     * defined.  A stray high bit has been observed to make real controllers
     * ignore the doorbell entirely. */
    value &= 0xffff;

    /* Order every TRB/context store the device must see ahead of the
     * doorbell write.  Without this fence a 32-bit controller can read
     * stale ring data off the bus. */
    usb_dma_wmb();
    mmio_wmb();

    xhci->db[slotid].doorbell = value;

    /* The write is posted on PCI.  A readback plus a second fence forces it
     * out to the controller before we start waiting for its event. */
    mmio_wmb();
    (void)xhci->db[slotid].doorbell;
    mmio_wmb();
}

// Dequeue events on the XHCI event ring
static void xhci_process_events(struct usb_xhci_s *xhci)
{
    struct xhci_ring *evts = xhci->evts;
    u64 flags = xhci_irq_flags_save();

    xhci_event_lock(xhci);

    /* Bound the drain: a port-status-change storm must not spin here
     * forever.  Callers can invoke us again on the next poll. */
    for (u32 drained = 0; drained < XHCI_RING_ITEMS; drained++) {
        /* check for event */
        u32 nidx = evts->nidx;
        u32 cs = evts->cs;
        struct xhci_trb *etrb = evts->ring + nidx;
        /* The device wrote this TRB straight to memory; drop any stale
         * CPU cache line so we read what the controller actually put
         * there (the cycle bit in particular must be fresh). */
        usb_dma_invalidate(etrb, sizeof(*etrb));
        u32 control = etrb->control;
        if ((control & TRB_C) != (cs ? 1 : 0))
            break;

        /* process event */
        u32 evt_type = TRB_TYPE(control);
        u32 evt_cc = (etrb->status >> 24) & 0xff;
        switch (evt_type) {
        case ER_TRANSFER:
        case ER_COMMAND_COMPLETE:
        {
            /* Event TRB pointers are 16-byte aligned TRB addresses.  Mask
             * the low bits defensively: a controller that sets DCS or other
             * flags here must not make us compute the wrong TRB index. */
            dma_addr_t trb_dma = (((dma_addr_t)etrb->ptr_high << 32)
                                  | etrb->ptr_low) & ~(dma_addr_t)0xf;
            u32 trb_index = 0;
            struct xhci_ring *ring =
                xhci_ring_from_dma(xhci, trb_dma, &trb_index);
            if (!ring || trb_index >= XHCI_RING_ITEMS) {
                klog("XHCI", "event pointer outside registered rings: "
                     "%08x%08x type=%d cc=%d", etrb->ptr_high,
                     etrb->ptr_low, evt_type, evt_cc);
                break;
            }
            klibc.memcpy(&ring->evt, etrb, sizeof(*etrb));
            ring->eidx = trb_index + 1;
            break;
        }
        case ER_PORT_STATUS_CHANGE:
        {
            u32 port = ((etrb->ptr_low >> 24) & 0xff) - 1;
            if (!xhci_port_valid(xhci, port)) {
                klog("XHCI", "port-change event for invalid port %u "
                     "(raw=%08x)", port + 1, etrb->ptr_low);
                break;
            }
            // Read status, and clear port status change bits
            xhci_port_ack(xhci, port);
            break;
        }
        default:
            klog("XHCI", "unknown event, type %d, cc %d", evt_type, evt_cc);
            break;
        }

        /* move ring index, notify xhci */
        nidx++;
        if (nidx == XHCI_RING_ITEMS) {
            nidx = 0;
            cs = cs ? 0 : 1;
            evts->cs = cs;
        }
        evts->nidx = nidx;
        dma_addr_t erdp = usb_dma_to_bus(evts->ring + nidx) | XHCI_IR_EHB;
        xhci_set_64(&xhci->ir->erdp_low, &xhci->ir->erdp_high, erdp);
    }

    /* RW1C: drop a pending event-interrupt after draining.  Leaving IP
     * set keeps the PCI line asserted on real controllers. */
    xhci->ir->iman |= XHCI_IMAN_IP;
    xhci_event_unlock(xhci);
    xhci_irq_flags_restore(flags);
}

static const char *xhci_cc_name(int cc)
{
    switch (cc) {
    case -1:                            return "timeout";
    case CC_SUCCESS:                    return "success";
    case CC_DATA_BUFFER_ERROR:          return "data buffer error";
    case CC_BABBLE_DETECTED:            return "babble";
    case CC_USB_TRANSACTION_ERROR:      return "usb transaction error";
    case CC_TRB_ERROR:                  return "trb error";
    case CC_STALL_ERROR:                return "stall";
    case CC_RESOURCE_ERROR:             return "resource error";
    case CC_BANDWIDTH_ERROR:            return "bandwidth";
    case CC_NO_SLOTS_ERROR:             return "no slots";
    case CC_SLOT_NOT_ENABLED_ERROR:     return "slot not enabled";
    case CC_EP_NOT_ENABLED_ERROR:       return "ep not enabled";
    case CC_SHORT_PACKET:               return "short packet";
    case CC_RING_UNDERRUN:              return "ring underrun";
    case CC_RING_OVERRUN:               return "ring overrun";
    case CC_PARAMETER_ERROR:            return "parameter error";
    case CC_CONTEXT_STATE_ERROR:        return "context state error";
    case CC_EVENT_RING_FULL_ERROR:      return "event ring full";
    case CC_INCOMPATIBLE_DEVICE_ERROR:  return "incompatible device";
    case CC_MISSED_SERVICE_ERROR:       return "missed service";
    case CC_COMMAND_RING_STOPPED:       return "command ring stopped";
    case CC_COMMAND_ABORTED:            return "command aborted";
    case CC_STOPPED:                    return "stopped";
    case CC_STOPPED_LENGTH_INVALID:     return "stopped length invalid";
    default:                            return "unknown/cc-invalid";
    }
}

static const char *xhci_cmd_name(u32 type)
{
    switch (type) {
    case CR_ENABLE_SLOT:                return "enable slot";
    case CR_DISABLE_SLOT:               return "disable slot";
    case CR_ADDRESS_DEVICE:             return "address device";
    case CR_CONFIGURE_ENDPOINT:         return "configure endpoint";
    case CR_EVALUATE_CONTEXT:           return "evaluate context";
    case CR_RESET_ENDPOINT:             return "reset endpoint";
    case CR_STOP_ENDPOINT:              return "stop endpoint";
    case CR_SET_TR_DEQUEUE:             return "set tr dequeue";
    case CR_RESET_DEVICE:               return "reset device";
    default:                            return "unknown command";
    }
}

// Check if a ring has any pending TRBs
static int xhci_ring_busy(struct xhci_ring *ring)
{
    u32 eidx = ring->eidx;
    u32 nidx = ring->nidx;
    return (eidx != nidx);
}

// Wait for a ring to empty (all TRBs processed by hardware)
static int xhci_event_wait(struct usb_xhci_s *xhci,
                           struct xhci_ring *ring,
                           u32 timeout)
{
    u32 end = usb_now_ms() + timeout;
    u32 polls = 0;

    for (;;) {
        xhci_process_events(xhci);
        if (!xhci_ring_busy(ring)) {
            u32 status = ring->evt.status;
            return (status >> 24) & 0xff;
        }
        if ((s32)(usb_now_ms() - end) >= 0 || ++polls > 0x0FFFFFFFu) {
            klog("XHCI", "event wait timeout (timeout=%u polls=%u) "
                 "ring eidx=%u nidx=%u cs=%u evt status=%08x control=%08x "
                 "ptr=%08x%08x", timeout, polls, ring->eidx, ring->nidx,
                 ring->cs, ring->evt.status, ring->evt.control,
                 ring->evt.ptr_high, ring->evt.ptr_low);
            return -1;
        }
        usb_msleep(1);
    }
}

// Add a TRB to the given ring
static void xhci_trb_fill(struct xhci_ring *ring,
                          void *data, dma_addr_t data_dma,
                          u32 xferlen, u32 flags)
{
    struct xhci_trb *dst = &ring->ring[ring->nidx];
    if (flags & TRB_TR_IDT) {
        klibc.memcpy(&dst->ptr_low, data, xferlen);
    } else {
        if (!data_dma && data)
            data_dma = usb_dma_to_bus(data);
        dst->ptr_low = (u32)data_dma;
        dst->ptr_high = (u32)(data_dma >> 32);
    }
    dst->status = xferlen;
    dst->control = flags | (ring->cs ? TRB_C : 0);
}

// Queue a TRB onto a ring, wrapping ring as needed
static void xhci_trb_queue(struct xhci_ring *ring,
                           void *data, u32 xferlen, u32 flags,
                           dma_addr_t data_dma)
{
    if (ring->nidx >= XHCI_RING_ITEMS - 1) {
        xhci_trb_fill(ring, ring->ring, 0, 0,
                      (TR_LINK << 10) | TRB_LK_TC);
        ring->nidx = 0;
        ring->cs ^= 1;
    }

    xhci_trb_fill(ring, data, data_dma, xferlen, flags);
    ring->nidx++;
    usb_dma_flush(ring->ring, XHCI_RING_SIZE);
}

/* Queue a command TRB with an explicit 64-bit parameter and wait for its
 * completion.  Keeping the raw parameter here lets the Set TR Dequeue Pointer
 * command pass a bus address with the DCS bit set. */
static int xhci_cmd_submit_dma(struct usb_xhci_s *xhci, dma_addr_t ptr,
                               u32 flags)
{
    u32 type = TRB_TYPE(flags);
    u32 slot = (flags >> TRB_CR_SLOTID_SHIFT) & TRB_CR_SLOTID_MASK;
    u32 epid = (flags >> TRB_CR_EPID_SHIFT) & TRB_CR_EPID_MASK;

    klog("XHCI", "cmd %s slot=%u ep=%u flags=%08x ptr=%08x%08x",
         xhci_cmd_name(type), slot, epid, flags, (u32)(ptr >> 32),
         (u32)ptr);

    xhci_trb_queue(xhci->cmds, NULL, 0, flags, ptr);
    xhci_doorbell(xhci, 0, 0);
    int rc = xhci_event_wait(xhci, xhci->cmds, 1000);

    klog("XHCI", "cmd %s done cc=%d %s status=%08x control=%08x "
         "ptr=%08x%08x", xhci_cmd_name(type), rc, xhci_cc_name(rc),
         xhci->cmds->evt.status, xhci->cmds->evt.control,
         xhci->cmds->evt.ptr_high, xhci->cmds->evt.ptr_low);
    return rc;
}

// Submit a command to the xhci controller ring
static int xhci_cmd_submit(struct usb_xhci_s *xhci, struct xhci_inctx *inctx,
                           u32 flags)
{
    dma_addr_t ptr = 0;

    if (inctx) {
        struct xhci_slotctx *slot = (void *)&inctx[1 << xhci->context64];
        u32 port = ((slot->ctx[1] >> 16) & 0xff) - 1;
        if (!xhci_port_valid(xhci, port)) {
            klog("XHCI", "command for invalid port %u", port + 1);
            return -1;
        }
        u32 portsc = XHCI_PORTSC(xhci, port);
        if (!(portsc & XHCI_PORTSC_CCS)) {
            // Device no longer connected?!
            klog("XHCI", "device on port %d disconnected during command",
                 port + 1);
            return -1;
        }
        u32 size = (sizeof(struct xhci_inctx) * 33) << xhci->context64;
        usb_dma_flush(inctx, size);
        ptr = usb_dma_to_bus(inctx);
    }

    return xhci_cmd_submit_dma(xhci, ptr, flags);
}

static int xhci_cmd_enable_slot(struct usb_xhci_s *xhci)
{
    int cc = xhci_cmd_submit(xhci, NULL, CR_ENABLE_SLOT << 10);
    if (cc != CC_SUCCESS)
        return -1;
    return (xhci->cmds->evt.control >> 24) & 0xff;
}

static int xhci_cmd_slot_op(struct usb_xhci_s *xhci, u32 slotid,
                            u32 type, struct xhci_inctx *inctx)
{
    if (!xhci_slot_valid(xhci, slotid)) {
        klog("XHCI", "command for invalid slot %u", slotid);
        return -1;
    }
    return xhci_cmd_submit(xhci, inctx,
                           (type << 10) | (slotid << 24));
}

static int xhci_cmd_endpoint_op(struct usb_xhci_s *xhci, u32 slotid,
                                u32 epid, u32 type, u32 extra)
{
    if (!xhci_slot_valid(xhci, slotid) || epid == 0 || epid > 31) {
        klog("XHCI", "endpoint command for invalid slot %u epid %u",
             slotid, epid);
        return -1;
    }
    return xhci_cmd_submit(xhci, NULL,
                           (type << 10) | (epid << TRB_CR_EPID_SHIFT)
                           | (slotid << 24) | extra);
}

static int xhci_cmd_set_tr_dequeue(struct usb_xhci_s *xhci, u32 slotid,
                                   u32 epid, struct xhci_ring *ring)
{
    if (!xhci_slot_valid(xhci, slotid) || epid == 0 || epid > 31)
        return -1;

    /* Never point the controller at the Link TRB: some xHCI implementations
     * reject Set TR Dequeue Pointer with a Context State Error when DCS
     * describes link.  Advance past it exactly as xhci_trb_queue() would. */
    if (ring->nidx >= XHCI_RING_ITEMS - 1) {
        ring->nidx = 0;
        ring->cs ^= 1;
    }

    /* DCS must describe the cycle bit of the TRB the controller will fetch
     * next.  nidx is our next free slot and cs is the cycle bit for it. */
    dma_addr_t deq = usb_dma_to_bus(&ring->ring[ring->nidx]);
    if (ring->cs)
        deq |= 1;
    return xhci_cmd_submit_dma(xhci, deq,
                               (CR_SET_TR_DEQUEUE << 10)
                               | (epid << TRB_CR_EPID_SHIFT)
                               | (slotid << 24));
}

static int xhci_cmd_disable_slot(struct usb_xhci_s *xhci, u32 slotid)
{
    return xhci_cmd_slot_op(xhci, slotid, CR_DISABLE_SLOT, NULL);
}

static int xhci_cmd_address_device(struct usb_xhci_s *xhci, u32 slotid,
                                   struct xhci_inctx *inctx)
{
    return xhci_cmd_slot_op(xhci, slotid, CR_ADDRESS_DEVICE, inctx);
}

static int xhci_cmd_configure_endpoint(struct usb_xhci_s *xhci, u32 slotid,
                                       struct xhci_inctx *inctx)
{
    return xhci_cmd_slot_op(xhci, slotid, CR_CONFIGURE_ENDPOINT, inctx);
}

static int xhci_cmd_evaluate_context(struct usb_xhci_s *xhci, u32 slotid,
                                     struct xhci_inctx *inctx)
{
    return xhci_cmd_slot_op(xhci, slotid, CR_EVALUATE_CONTEXT, inctx);
}

static int xhci_cmd_stop_endpoint(struct usb_xhci_s *xhci, u32 slotid,
                                  u32 epid)
{
    return xhci_cmd_endpoint_op(xhci, slotid, epid, CR_STOP_ENDPOINT, 0);
}

static int xhci_cmd_reset_endpoint(struct usb_xhci_s *xhci, u32 slotid,
                                   u32 epid, int preserve)
{
    return xhci_cmd_endpoint_op(xhci, slotid, epid, CR_RESET_ENDPOINT,
                                preserve ? TRB_CR_TSP : 0);
}

/* The root hub port a device's whole tree hangs off.  Slot Context
 * "Root Hub Port Number" must be this, not the device's port on an
 * intermediate hub.  For a device on the root hub it is its own port. */
static u32 xhci_root_port(struct usbdevice_s *usbdev)
{
    struct usbdevice_s *walk = usbdev;
    for (int guard = 0; guard < 8 && walk->hub && walk->hub->usbdev; guard++)
        walk = walk->hub->usbdev;
    return walk->port;
}

static struct xhci_inctx *xhci_alloc_inctx(struct usbdevice_s *usbdev,
                                           int maxepid)
{
    struct usb_xhci_s *xhci = container_of(usbdev->hub->cntl,
                                           struct usb_xhci_s, usb);
    int size = (sizeof(struct xhci_inctx) * 33) << xhci->context64;
    struct xhci_inctx *in = usb_dma_alloc(size);
    if (!in)
        return NULL;

    struct xhci_slotctx *slot = (void *)&in[1 << xhci->context64];
    slot->ctx[0] |= maxepid << 27; // context entries
    slot->ctx[0] |= speed_to_xhci[usbdev->speed] << 20;
    slot->ctx[1] |= (xhci_root_port(usbdev) + 1) << 16;

    /* A device behind an external hub needs Hub/TT and Route String fields
     * in its Input Slot Context.  Root-port devices leave them zero. */
    if (usbdev->hub && usbdev->hub->usbdev) {
        struct usbdevice_s *parent = usbdev->hub->usbdev;
        if (usbdev->speed == USB_LOWSPEED || usbdev->speed == USB_FULLSPEED) {
            if (parent->defpipe) {
                struct xhci_pipe *hpipe = container_of(parent->defpipe,
                                                       struct xhci_pipe, pipe);
                if (parent->speed == USB_HIGHSPEED) {
                    /* FS/LS device behind a HS hub uses that hub as TT. */
                    slot->ctx[2] |= hpipe->slotid;
                    slot->ctx[2] |= (usbdev->port + 1) << 8;
                } else if (xhci_slot_valid(xhci, hpipe->slotid)
                           && xhci->devs[hpipe->slotid].ptr_low) {
                    /* A SuperSpeed hub is its own TT: inherit its fields. */
                    dma_addr_t hdma =
                        ((dma_addr_t)xhci->devs[hpipe->slotid].ptr_high << 32)
                        | xhci->devs[hpipe->slotid].ptr_low;
                    struct xhci_slotctx *hslot = usb_dma_to_va(hdma);
                    if (hslot) {
                        usb_dma_invalidate(hslot, sizeof(*hslot));
                        slot->ctx[2] = hslot->ctx[2];
                    }
                }
            }
        }

        u32 route = 0;
        struct usbdevice_s *walk = usbdev;
        while (walk && walk->hub && walk->hub->usbdev) {
            route <<= 4;
            route |= (walk->port + 1) & 0xf;
            walk = walk->hub->usbdev;
        }
        slot->ctx[0] |= route;
    }

    return in;
}

/* Configure a hub's Slot Context (Hub=1, port count) before any device on
 * that hub is addressed.  Without this, Address Device / Configure Endpoint
 * return CC 19 (context state error) for hub-attached devices. */
static int xhci_config_hub(struct usbhub_s *hub)
{
    struct usb_xhci_s *xhci = container_of(hub->cntl, struct usb_xhci_s, usb);
    if (!hub->usbdev || !hub->usbdev->defpipe)
        return -1;

    struct xhci_pipe *pipe = container_of(hub->usbdev->defpipe,
                                          struct xhci_pipe, pipe);
    if (!xhci_slot_valid(xhci, pipe->slotid)
        || !xhci->devs[pipe->slotid].ptr_low)
        return -1;

    dma_addr_t hdma = ((dma_addr_t)xhci->devs[pipe->slotid].ptr_high << 32)
                      | xhci->devs[pipe->slotid].ptr_low;
    struct xhci_slotctx *hdslot = usb_dma_to_va(hdma);
    if (!hdslot)
        return -1;
    usb_dma_invalidate(hdslot, sizeof(*hdslot));
    if ((hdslot->ctx[3] >> 27) == 3)
        return 0; /* already configured */

    struct xhci_inctx *in = xhci_alloc_inctx(hub->usbdev, 1);
    if (!in)
        return -1;
    in->add = 0x01; /* A0 only: update the Slot Context */
    struct xhci_slotctx *slot = (void *)&in[1 << xhci->context64];
    slot->ctx[0] |= 1 << 26;                  /* Hub */
    slot->ctx[1] |= (hub->portcount & 0xff) << 24;

    int cc = xhci_cmd_configure_endpoint(xhci, pipe->slotid, in);
    usb_dma_free(in, (sizeof(struct xhci_inctx) * 33) << xhci->context64, 0);
    if (cc != CC_SUCCESS) {
        klog("XHCI", "configure hub slot %u failed (cc %d %s)",
             pipe->slotid, cc, xhci_cc_name(cc));
        return -1;
    }
    klog("XHCI", "hub slot %u configured (%u ports)", pipe->slotid,
         hub->portcount);
    return 0;
}

static struct usb_pipe *xhci_alloc_pipe(struct usbdevice_s *usbdev,
                                        struct usb_endpoint_descriptor *epdesc)
{
    u8 eptype = epdesc->bmAttributes & USB_ENDPOINT_XFERTYPE_MASK;
    struct usb_xhci_s *xhci = container_of(usbdev->hub->cntl,
                                           struct usb_xhci_s, usb);
    struct xhci_pipe *pipe;
    u32 epid;
    u32 in_size = (sizeof(struct xhci_inctx) * 33) << xhci->context64;
    u32 dev_size = (sizeof(struct xhci_slotctx) * 32) << xhci->context64;
    struct xhci_inctx *in = NULL;
    struct xhci_slotctx *dev = NULL;

    if (epdesc->bEndpointAddress == 0) {
        epid = 1;
    } else {
        epid = (epdesc->bEndpointAddress & 0x0f) * 2;
        epid += (epdesc->bEndpointAddress & USB_DIR_IN) ? 1 : 0;
    }

    pipe = usb_dma_alloc(sizeof(*pipe));
    if (!pipe)
        return NULL;

    usb_desc2pipe(&pipe->pipe, usbdev, epdesc);
    pipe->epid = epid;
    pipe->reqs.cs = 1;
    if (xhci_ring_register(xhci, &pipe->reqs) != 0)
        goto fail;
    if (eptype == USB_ENDPOINT_XFER_INT) {
        pipe->buf = usb_dma_alloc(pipe->pipe.maxpacket);
        if (!pipe->buf)
            goto fail;
    }

    // Allocate input context and initialize endpoint info.
    in = xhci_alloc_inctx(usbdev, epid);
    if (!in)
        goto fail;
    in->add = 0x01 | (1 << epid);
    struct xhci_epctx *ep = (void *)&in[(pipe->epid + 1) << xhci->context64];
    if (eptype == USB_ENDPOINT_XFER_INT) {
        /* Endpoint Context Interval is bits 31:16 and holds log2 of the
         * service interval in microframes - it is not in bits 15:12.  The
         * older shift wrote MaxPStreams/LSA and left Interval at zero, which
         * makes real controllers reject the periodic endpoint. */
        u32 interval;
        if (usbdev->speed == USB_SUPERSPEED
            || usbdev->speed == USB_HIGHSPEED) {
            // SS/HS bInterval is an exponent: period = 2^(bInterval-1)
            // microframes, which is exactly the Interval field + 1.
            interval = epdesc->bInterval ? epdesc->bInterval - 1 : 0;
        } else {
            // Full/low speed: bInterval is in frames.
            interval = epdesc->bInterval
                       ? (u32)__fls(epdesc->bInterval) + 3 : 0;
        }
        if (interval > 15)
            interval = 15;
        ep->ctx[0] = interval << 16;
        klog("XHCI", "int ep epid=%d speed=%d bInterval=%d interval=%d ctx0=%x",
             pipe->epid, usbdev->speed, epdesc->bInterval, interval,
             ep->ctx[0]);
    }
    ep->ctx[1] |= eptype << 3;
    if (epdesc->bEndpointAddress & USB_DIR_IN
        || eptype == USB_ENDPOINT_XFER_CONTROL)
        ep->ctx[1] |= 1 << 5;
    /* CErr is bits 2:1 of ep_info2 (ctx[1]), not bits 17:16 of ctx[0].
     * Three retries is the Linux/U-Boot value for non-isochronous endpoints;
     * zero retries makes marginal real hardware give up immediately. */
    if (eptype != USB_ENDPOINT_XFER_ISOC)
        ep->ctx[1] |= 3u << 1;
    ep->ctx[1] |= pipe->pipe.maxpacket << 16;
    xhci_set_64(&ep->deq_low, &ep->deq_high,
                usb_dma_to_bus(&pipe->reqs.ring[0]) | 1);   // dcs
    ep->length = pipe->pipe.maxpacket;
    klog("XHCI", "ep ctx epid=%d type=%d ctx0=%08x ctx1=%08x deq=%08x%08x",
         pipe->epid, eptype, ep->ctx[0], ep->ctx[1], ep->deq_high,
         ep->deq_low);
    {
        struct xhci_slotctx *slot = (void *)&in[1 << xhci->context64];
        klog("XHCI", "slot ctx epid=%u add=%08x ctx0=%08x ctx1=%08x "
             "ctx2=%08x ctx3=%08x", pipe->epid, in->add, slot->ctx[0],
             slot->ctx[1], slot->ctx[2], slot->ctx[3]);
    }

    if (pipe->epid == 1) {
        /* A hub must be configured before a device downstream of it can be
         * addressed; otherwise the xHC rejects the Slot Context with CC 19. */
        if (usbdev->hub && usbdev->hub->usbdev
            && xhci_config_hub(usbdev->hub) != 0)
            goto fail;
        // Enable slot.
        dev = usb_dma_alloc(dev_size);
        if (!dev)
            goto fail;
        int slotid = xhci_cmd_enable_slot(xhci);
        if (!xhci_slot_valid(xhci, (u32)slotid)) {
            klog("XHCI", "enable slot: invalid slot %d", slotid);
            goto fail;
        }
        xhci_set_64(&xhci->devs[slotid].ptr_low, &xhci->devs[slotid].ptr_high,
                    usb_dma_to_bus(dev));
        usb_dma_flush(&xhci->devs[slotid], sizeof(xhci->devs[slotid]));

        // Send set_address command.
        int cc = xhci_cmd_address_device(xhci, slotid, in);
        if (cc != CC_SUCCESS) {
            klog("XHCI", "address device: failed (cc %d)", cc);
            cc = xhci_cmd_disable_slot(xhci, slotid);
            if (cc != CC_SUCCESS)
                klog("XHCI", "disable slot failed (cc %d)", cc);
            xhci->devs[slotid].ptr_low = 0;
            goto fail;
        }
        pipe->slotid = slotid;
        klog("XHCI", "device on port %d addressed (slot %d)",
             usbdev->port + 1, slotid);
    } else {
        struct xhci_pipe *defpipe = container_of(usbdev->defpipe,
                                                 struct xhci_pipe, pipe);
        pipe->slotid = defpipe->slotid;
        // Send configure command.
        int cc = xhci_cmd_configure_endpoint(xhci, pipe->slotid, in);
        if (cc != CC_SUCCESS) {
            klog("XHCI", "configure endpoint: failed (cc %d)", cc);
            goto fail;
        }
    }
    /* The Input Context is only needed until the command completes. */
    usb_dma_free(in, in_size, 0);
    in = NULL;
    return &pipe->pipe;

fail:
    xhci_ring_unregister(xhci, &pipe->reqs);
    if (dev)
        usb_dma_free(dev, dev_size, 0);
    if (in)
        usb_dma_free(in, in_size, 0);
    if (pipe->buf)
        usb_dma_free(pipe->buf, pipe->pipe.maxpacket, 0);
    usb_dma_free(pipe, sizeof(*pipe), 0);
    return NULL;
}

/* Give the device slot back to the controller.  Called by usb.c when
 * enumeration of a device fails or the device is not used, BEFORE the
 * default pipe is freed.  It must not run for a device that stays attached:
 * the device's other endpoints share this slot. */
void xhci_release_slot(struct usb_pipe *upipe)
{
    if (!upipe)
        return;
    struct xhci_pipe *pipe = container_of(upipe, struct xhci_pipe, pipe);
    struct usb_xhci_s *xhci = container_of(pipe->pipe.cntl,
                                           struct usb_xhci_s, usb);
    if (pipe->epid != 1 || !xhci_slot_valid(xhci, pipe->slotid))
        return;
    if (!xhci->devs[pipe->slotid].ptr_low
        && !xhci->devs[pipe->slotid].ptr_high)
        return;                         /* already released */

    u32 slotid = pipe->slotid;
    int cc = xhci_cmd_disable_slot(xhci, slotid);
    if (cc != CC_SUCCESS)
        klog("XHCI", "release slot %u: disable failed (cc %d %s)",
             slotid, cc, xhci_cc_name(cc));

    /* Free the output Device Context we allocated in xhci_alloc_pipe(). */
    dma_addr_t dma = ((dma_addr_t)xhci->devs[slotid].ptr_high << 32)
                     | xhci->devs[slotid].ptr_low;
    void *ctx = dma ? usb_dma_to_va(dma) : NULL;
    xhci->devs[slotid].ptr_low = 0;
    xhci->devs[slotid].ptr_high = 0;
    usb_dma_flush(&xhci->devs[slotid], sizeof(xhci->devs[slotid]));
    if (ctx && cc == CC_SUCCESS)
        usb_dma_free(ctx,
                     (sizeof(struct xhci_slotctx) * 32) << xhci->context64,
                     0);
    pipe->slotid = 0;
}

struct usb_pipe *xhci_realloc_pipe(struct usbdevice_s *usbdev,
                                   struct usb_pipe *upipe,
                                   struct usb_endpoint_descriptor *epdesc)
{
    if (!epdesc) {
        struct xhci_pipe *pipe = container_of(upipe, struct xhci_pipe, pipe);
        struct usb_xhci_s *xhci = container_of(pipe->pipe.cntl,
                                               struct usb_xhci_s, usb);
        xhci_ring_unregister(xhci, &pipe->reqs);
        usb_add_freelist(upipe);
        return NULL;
    }
    if (!upipe)
        return xhci_alloc_pipe(usbdev, epdesc);
    u8 eptype = epdesc->bmAttributes & USB_ENDPOINT_XFERTYPE_MASK;
    int oldmaxpacket = upipe->maxpacket;
    usb_desc2pipe(upipe, usbdev, epdesc);
    struct xhci_pipe *pipe = container_of(upipe, struct xhci_pipe, pipe);
    struct usb_xhci_s *xhci = container_of(pipe->pipe.cntl,
                                           struct usb_xhci_s, usb);
    if (eptype != USB_ENDPOINT_XFER_CONTROL
        || upipe->maxpacket == oldmaxpacket)
        return upipe;

    // maxpacket has changed on control endpoint - update controller.
    klog("XHCI", "reconf ctl endpoint pkt size: %d -> %d",
         oldmaxpacket, pipe->pipe.maxpacket);
    struct xhci_inctx *in = xhci_alloc_inctx(usbdev, 1);
    if (!in)
        return upipe;
    in->add = (1 << 1);
    struct xhci_epctx *ep = (void *)&in[2 << xhci->context64];
    ep->ctx[1] |= 3u << 1;
    ep->ctx[1] |= (pipe->pipe.maxpacket << 16);
    int cc = xhci_cmd_evaluate_context(xhci, pipe->slotid, in);
    usb_dma_free(in, (sizeof(struct xhci_inctx) * 33) << xhci->context64, 0);
    if (cc != CC_SUCCESS)
        klog("XHCI", "reconf ctl endpoint: failed (cc %d)", cc);

    return upipe;
}

// Submit a USB "setup" message request to the pipe's ring
static void xhci_xfer_setup(struct xhci_pipe *pipe, int dir, void *cmd,
                            void *data, int datalen, dma_addr_t data_dma)
{
    struct usb_xhci_s *xhci = container_of(pipe->pipe.cntl,
                                           struct usb_xhci_s, usb);
    /* Setup Stage TRB: bit 4 (Chain) is reserved here, so it is not set.
     * Setup -> Data -> Status are tied together by the Data TRB's CH bit
     * and the Status TRB's IOC, as in Linux. */
    xhci_trb_queue(&pipe->reqs, cmd, USB_CONTROL_SETUP_SIZE,
                   (TR_SETUP << 10) | TRB_TR_IDT
                   | ((datalen ? (dir ? 3 : 2) : 0) << 16), 0);
    if (datalen)
        xhci_trb_queue(&pipe->reqs, data, datalen, (TR_DATA << 10)
                       | TRB_TR_CH | TRB_TR_ISP
                       | ((dir ? 1 : 0) << 16), data_dma);
    xhci_trb_queue(&pipe->reqs, NULL, 0, (TR_STATUS << 10) | TRB_TR_IOC
                   | ((dir ? 0 : 1) << 16), 0);
    xhci_doorbell(xhci, pipe->slotid, pipe->epid);
}

// Submit a USB transfer request to the pipe's ring
static void xhci_xfer_normal(struct xhci_pipe *pipe,
                             void *data, int datalen, dma_addr_t data_dma)
{
    struct usb_xhci_s *xhci = container_of(pipe->pipe.cntl,
                                           struct usb_xhci_s, usb);
    xhci_trb_queue(&pipe->reqs, data, datalen,
                   (TR_NORMAL << 10) | TRB_TR_IOC, data_dma);
    xhci_doorbell(xhci, pipe->slotid, pipe->epid);
}

/* Dump everything needed to tell WHY a transfer produced no event:
 * did the xHC consume the Setup TRB (EP dequeue pointer moved past it),
 * is the port still enabled, did the controller flag a host error, and
 * are the queued TRBs well formed (cycle bits, chain bits). */
static void xhci_dump_stall_state(struct usb_xhci_s *xhci,
                                  struct xhci_pipe *pipe)
{
    struct xhci_ring *ring = &pipe->reqs;
    u32 slotid = pipe->slotid;
    u32 epid = pipe->epid;

    klog("XHCI", "stall: usbcmd=%08x usbsts=%08x iman=%08x",
         xhci->op->usbcmd, xhci->op->usbsts, xhci->ir->iman);

    dma_addr_t dma = ((dma_addr_t)xhci->devs[slotid].ptr_high << 32)
                     | xhci->devs[slotid].ptr_low;
    u8 *base = dma ? (u8 *)usb_dma_to_va(dma) : NULL;
    if (base) {
        struct xhci_slotctx *slot = (void *)base;
        struct xhci_epctx *ep = (void *)(base
                                         + (epid << (5 + xhci->context64)));
        usb_dma_invalidate(slot, sizeof(*slot));
        usb_dma_invalidate(ep, sizeof(*ep));
        u32 rport = (slot->ctx[1] >> 16) & 0xff;
        u32 portsc = (rport && xhci_port_valid(xhci, rport - 1))
                     ? XHCI_PORTSC(xhci, rport - 1) : 0;
        klog("XHCI", "stall: slot state=%u root port=%u portsc=%08x",
             slot->ctx[3] >> 27, rport, portsc);
        klog("XHCI", "stall: ep state=%u ctx0=%08x ctx1=%08x deq=%08x%08x",
             ep->ctx[0] & 0x7, ep->ctx[0], ep->ctx[1], ep->deq_high,
             ep->deq_low);
    }

    klog("XHCI", "stall: ring base=%08x eidx=%u nidx=%u cs=%u",
         (u32)usb_dma_to_bus(ring->ring), ring->eidx, ring->nidx, ring->cs);
    u32 first = ring->nidx > 6 ? ring->nidx - 6 : 0;
    for (u32 i = first; i < ring->nidx && i < XHCI_RING_ITEMS; i++) {
        struct xhci_trb *t = &ring->ring[i];
        klog("XHCI", "stall: trb[%u] ptr=%08x%08x status=%08x control=%08x",
             i, t->ptr_high, t->ptr_low, t->status, t->control);
    }

    struct xhci_ring *evts = xhci->evts;
    struct xhci_trb *e = &evts->ring[evts->nidx];
    usb_dma_invalidate(e, sizeof(*e));
    klog("XHCI", "stall: next event idx=%u cs=%u control=%08x status=%08x",
         evts->nidx, evts->cs, e->control, e->status);
}

/* Bring an endpoint to a state in which Set TR Dequeue Pointer is legal
 * (Stopped, or Error).  The rules are:
 *   Running -> Stop Endpoint
 *   Halted  -> Reset Endpoint (valid ONLY from Halted: issuing it on a
 *              Stopped endpoint returns CC 19, Context State Error)
 *   Stopped -> nothing to do
 * The state is re-read from the output Device Context after each command.
 * Returns 0 once the controller no longer owns any TRB on the ring. */
static int xhci_ep_quiesce(struct usb_xhci_s *xhci, struct xhci_pipe *pipe)
{
    u32 slotid = pipe->slotid;
    u32 epid = pipe->epid;
    int state = xhci_ep_state(xhci, slotid, epid);
    klog("XHCI", "quiesce: slot=%u ep=%u state=%d", slotid, epid, state);

    if (state == XHCI_LOCAL_EPS_RUNNING) {
        int cc = xhci_cmd_stop_endpoint(xhci, slotid, epid);
        if (cc == -1) {
            /* Command never completed: the controller may still be
             * working on the TD, so its buffers must stay mapped. */
            klog("XHCI", "quiesce: stop endpoint timed out");
            return -1;
        }
        if (cc != CC_SUCCESS)
            klog("XHCI", "quiesce: stop endpoint cc %d %s (re-checking state)",
                 cc, xhci_cc_name(cc));
        /* Any Stopped transfer event precedes the command completion and
         * was consumed by xhci_event_wait() already; sweep once more. */
        xhci_process_events(xhci);
        state = xhci_ep_state(xhci, slotid, epid);
    }

    if (state == XHCI_LOCAL_EPS_HALTED) {
        int cc = xhci_cmd_reset_endpoint(xhci, slotid, epid, 0);
        if (cc != CC_SUCCESS) {
            klog("XHCI", "quiesce: reset endpoint failed (cc %d %s)",
                 cc, xhci_cc_name(cc));
            return -1;
        }
        state = xhci_ep_state(xhci, slotid, epid);
    }

    if (state != XHCI_LOCAL_EPS_STOPPED && state != XHCI_LOCAL_EPS_ERROR) {
        klog("XHCI", "quiesce: endpoint left in state %d", state);
        return -1;
    }
    return 0;
}

/* A failed transfer usually leaves the endpoint Halted (stall, babble,
 * transaction error).  A later doorbell on such an endpoint is a no-op and
 * shows up as CC 19 (context state error).  Recover immediately: quiesce
 * the endpoint (Reset Endpoint only if it is actually Halted), then Set TR
 * Dequeue Pointer skips the failed TD and puts the hardware consumer back
 * at our next free TRB.  The next doorbell moves a Stopped endpoint back to
 * Running. */
static int xhci_recover_endpoint(struct usb_xhci_s *xhci,
                                 struct xhci_pipe *pipe)
{
    if (xhci_ep_quiesce(xhci, pipe) != 0) {
        klog("XHCI", "recover: could not quiesce slot=%u ep=%u",
             pipe->slotid, pipe->epid);
        return -1;
    }

    int cc = xhci_cmd_set_tr_dequeue(xhci, pipe->slotid, pipe->epid,
                                     &pipe->reqs);
    if (cc != CC_SUCCESS) {
        klog("XHCI", "recover: set dequeue failed (cc %d %s) "
             "slot=%u ep=%u", cc, xhci_cc_name(cc), pipe->slotid,
             pipe->epid);
        return -1;
    }

    pipe->reqs.eidx = pipe->reqs.nidx;
    return 0;
}

/* A timed-out TD may still be owned by the controller.  Quiesce the
 * endpoint (Stop Endpoint if it is Running; Reset Endpoint only if it turns
 * out to be Halted), then Set TR Dequeue Pointer to skip the cancelled TRBs.
 * Return zero only when the endpoint is confirmed Stopped: callers must not
 * unmap a buffer that the controller may still be accessing.  A Stopped
 * endpoint no longer touches the ring or the data buffer, whether or not it
 * posted a Stopped transfer event for the cancelled TD. */
static int xhci_cancel_xfer(struct usb_xhci_s *xhci, struct xhci_pipe *pipe)
{
    if (xhci_ep_quiesce(xhci, pipe) != 0)
        return -1;

    int cc = xhci_cmd_set_tr_dequeue(xhci, pipe->slotid, pipe->epid,
                                     &pipe->reqs);
    if (cc != CC_SUCCESS) {
        klog("XHCI", "set dequeue failed during cancel (cc %d %s)",
             cc, xhci_cc_name(cc));
        return -1;
    }

    /* Whatever the controller did with the cancelled TRBs, our software
     * indices must agree before the ring is reused. */
    pipe->reqs.eidx = pipe->reqs.nidx;
    return 0;
}

int xhci_send_pipe(struct usb_pipe *p, int dir, const void *cmd,
                   void *data, int datalen)
{
    struct xhci_pipe *pipe = container_of(p, struct xhci_pipe, pipe);
    struct usb_xhci_s *xhci = container_of(pipe->pipe.cntl,
                                           struct usb_xhci_s, usb);
    struct usb_dma_map map;
    dma_addr_t data_dma = 0;
    int mapped = 0;
    int result = -1;
    int keep_xfer = 0;

    if (!xhci_slot_valid(xhci, pipe->slotid)
        || pipe->epid == 0 || pipe->epid > 31) {
        klog("XHCI", "transfer on invalid slot %u epid %u",
             pipe->slotid, pipe->epid);
        return -1;
    }
    if (__sync_lock_test_and_set(&pipe->xfer_active, 1)) {
        klog("XHCI", "transfer already active on slot %u epid %u",
             pipe->slotid, pipe->epid);
        return -1;
    }

    if (datalen < 0 || (datalen && !data))
        goto fail_no_map;
    if (datalen) {
        int dma_dir = dir ? USB_DMA_FROM_DEVICE : USB_DMA_TO_DEVICE;
        data_dma = usb_dma_map_single(data, datalen, dma_dir, &map);
        if (!data_dma) {
            klog("XHCI", "could not DMA-map transfer buffer");
            goto fail_no_map;
        }
        mapped = 1;
    }

    if (cmd) {
        const struct usb_ctrlrequest *req = cmd;
        if (req->bRequest == USB_REQ_SET_ADDRESS) {
            // Set address command sent during xhci_alloc_pipe.
            result = 0;
            goto done;
        }
        /* Low-speed devices are slow to turn around between control
         * requests.  A device that is not ready NAKs forever and the xHC
         * keeps retrying, which looks like a transfer with no event. */
        if (xhci_slot_speed_id(xhci, pipe->slotid) == XHCI_LOCAL_SPEED_LOW)
            usb_msleep(XHCI_LS_CTRL_GAP_MS);
        xhci_xfer_setup(pipe, dir, (void *)req, data, datalen, data_dma);
    } else {
        xhci_xfer_normal(pipe, data, datalen, data_dma);
    }

    int cc = xhci_event_wait(xhci, &pipe->reqs, usb_xfer_time(p, datalen));
    if (cc == -1) {
        klog("XHCI", "timeout: slot=%u epid=%u hw_ep_state=%d ring "
             "eidx=%u nidx=%u cs=%u", pipe->slotid, pipe->epid,
             xhci_ep_state(xhci, pipe->slotid, pipe->epid),
             pipe->reqs.eidx, pipe->reqs.nidx, pipe->reqs.cs);
        /* Capture controller/endpoint/ring state BEFORE cancelling, so the
         * log shows whether the xHC ever consumed the Setup TRB. */
        xhci_dump_stall_state(xhci, pipe);

        /* One last sweep: a late event means a slow device, no event means
         * the xHC is still NAK-retrying (or the device went silent). */
        xhci_process_events(xhci);
        if (!xhci_ring_busy(&pipe->reqs)) {
            cc = (int)((pipe->reqs.evt.status >> 24) & 0xff);
            klog("XHCI", "timeout: LATE event arrived cc=%d %s "
                 "(device slow, not dead)", cc, xhci_cc_name(cc));
        } else {
            u32 rport = (u32)-1;
            u32 portsc = 0;
            struct xhci_slotctx *sc = NULL;
            dma_addr_t sdma = ((dma_addr_t)xhci->devs[pipe->slotid].ptr_high
                               << 32) | xhci->devs[pipe->slotid].ptr_low;
            if (sdma)
                sc = usb_dma_to_va(sdma);
            if (sc) {
                usb_dma_invalidate(sc, sizeof(*sc));
                rport = (sc->ctx[1] >> 16) & 0xff;
            }
            if (rport && rport != (u32)-1 && xhci_port_valid(xhci, rport - 1))
                portsc = XHCI_PORTSC(xhci, rport - 1);
            klog("XHCI", "timeout: no late event; ep state=%d "
                 "portsc=%08x usbsts=%08x",
                 xhci_ep_state(xhci, pipe->slotid, pipe->epid),
                 portsc, xhci->op->usbsts);
        }
    }

    if (cc == -1) {
        if (xhci_cancel_xfer(xhci, pipe) != 0) {
            klog("XHCI", "slot %u epid %u not stopped after timeout: "
                 "buffer left mapped and endpoint quarantined",
                 pipe->slotid, pipe->epid);
            keep_xfer = 1;
            goto done;
        }
    }

    if (cc != CC_SUCCESS && cc != CC_SHORT_PACKET) {
        klog("XHCI", "xfer failed (cc %d %s) slot=%u epid=%u dir=%d "
             "cmd=%d len=%d ring eidx=%u nidx=%u cs=%u hw_ep_state=%d",
             cc, xhci_cc_name(cc), pipe->slotid, pipe->epid, dir,
             cmd ? 1 : 0, datalen, pipe->reqs.eidx, pipe->reqs.nidx,
             pipe->reqs.cs, xhci_ep_state(xhci, pipe->slotid, pipe->epid));
        klog("XHCI", "  transfer event: status=%08x control=%08x type=%d "
             "ptr=%08x%08x",
             pipe->reqs.evt.status, pipe->reqs.evt.control,
             TRB_TYPE(pipe->reqs.evt.control), pipe->reqs.evt.ptr_high,
             pipe->reqs.evt.ptr_low);
        if (cmd) {
            const struct usb_ctrlrequest *req = cmd;
            klog("XHCI", "  setup: bmRequestType=%02x bRequest=%02x "
                 "wValue=%04x wIndex=%04x wLength=%u",
                 req->bRequestType, req->bRequest, req->wValue,
                 req->wIndex, req->wLength);
        }
        if (cc != -1)
            xhci_recover_endpoint(xhci, pipe);
        goto done;
    }

    result = 0;

done:
    if (mapped && !keep_xfer)
        usb_dma_unmap_single(&map);
    if (!keep_xfer)
        __sync_lock_release(&pipe->xfer_active);
    return result;

fail_no_map:
    __sync_lock_release(&pipe->xfer_active);
    return -1;
}

int xhci_poll_intr(struct usb_pipe *p, void *data)
{
    struct xhci_pipe *pipe = container_of(p, struct xhci_pipe, pipe);
    struct usb_xhci_s *xhci = container_of(pipe->pipe.cntl,
                                           struct usb_xhci_s, usb);
    u32 len = pipe->pipe.maxpacket;
    void *buf = pipe->buf;

    if (!xhci_slot_valid(xhci, pipe->slotid)
        || pipe->epid == 0 || pipe->epid > 31 || !buf || !data)
        return -1;

    if (!pipe->bufused) {
        if (__sync_lock_test_and_set(&pipe->xfer_active, 1))
            return -1;
        xhci_xfer_normal(pipe, buf, len, 0);
        pipe->bufused = 1;
        return -1;
    }

    if (!pipe->xfer_active) {
        klog("XHCI", "interrupt poll without outstanding transfer "
             "(slot %u epid %u)", pipe->slotid, pipe->epid);
        return -1;
    }

    xhci_process_events(xhci);
    if (xhci_ring_busy(&pipe->reqs))
        return -1;

    int cc = (int)((pipe->reqs.evt.status >> 24) & 0xff);
    if (cc != CC_SUCCESS && cc != CC_SHORT_PACKET) {
        klog("XHCI", "interrupt xfer failed (cc %d %s) slot=%u epid=%u "
             "status=%08x control=%08x", cc, xhci_cc_name(cc),
             pipe->slotid, pipe->epid, pipe->reqs.evt.status,
             pipe->reqs.evt.control);
        if (xhci_recover_endpoint(xhci, pipe) != 0) {
            klog("XHCI", "interrupt endpoint not recovered; keeping it "
                 "quarantined (slot %u epid %u)",
                 pipe->slotid, pipe->epid);
            return -1;
        }
        pipe->bufused = 0;
        __sync_lock_release(&pipe->xfer_active);
        return -1;
    }

    usb_dma_invalidate(buf, len);
    klibc.memcpy(data, buf, len);
    /* Immediately re-arm the same ring.  xfer_active stays set because the
     * new TD is outstanding until the next poll observes its event. */
    xhci_xfer_normal(pipe, buf, len, 0);
    return 0;
}
