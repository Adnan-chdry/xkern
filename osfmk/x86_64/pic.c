#include "pic.h"
#include "io.h"
#include "smp.h"
#include "klog.h"

#define IMCR_INDEX    0x22
#define IMCR_DATA     0x23
#define IMCR_SELECT   0x70
#define IMCR_PIC_MODE 0x01

#define PIC1_CMD 0x20
#define PIC1_DATA 0x21
#define PIC2_CMD 0xA0
#define PIC2_DATA 0xA1

void pic_remap(u8 master_offset, u8 slave_offset) {
    u8 a1, a2;

    a1 = inb(PIC1_DATA);
    a2 = inb(PIC2_DATA);

    outb(PIC1_CMD, 0x11);
    outb(PIC2_CMD, 0x11);
    outb(PIC1_DATA, master_offset);
    outb(PIC2_DATA, slave_offset);
    outb(PIC1_DATA, 0x04);
    outb(PIC2_DATA, 0x02);
    outb(PIC1_DATA, 0x01);
    outb(PIC2_DATA, 0x01);

    outb(PIC1_DATA, a1);
    outb(PIC2_DATA, a2);
}

/* Unmask on both interrupt controllers.  Modern firmware frequently leaves
 * legacy IRQs routed through the I/O APIC; touching only the 8259 makes
 * pic_enable_irq(0) log successfully while the PIT still never reaches the
 * CPU.  ioapic_enable_irq() is a no-op until smp_init() has set the APIC up. */
void pic_enable_irq(u8 irq) {
    if (irq < 8) {
        outb(PIC1_DATA, inb(PIC1_DATA) & ~(1 << irq));
    } else {
        outb(PIC2_DATA, inb(PIC2_DATA) & ~(1 << (irq - 8)));
    }
    ioapic_enable_irq(irq);
}

void pic_disable_irq(u8 irq) {
    u16 port;
    u8 mask;

    if (irq <8){
        port =PIC1_DATA;
    }else {
        port = PIC2_DATA;
        irq -= 8;
    }
    mask = inb(port);
    mask |=(1 << irq);
    outb(port, mask);
}

void pic_send_eoi(u8 irq) {
    if (irq >= 8) {
        outb(PIC2_CMD, 0x20);
    }
    outb(PIC1_CMD, 0x20);
}

/* If the optional Interrupt Mode Configuration Register is present, force
 * legacy PIC delivery.  Our IDT/PIC/EOI model is 8259-based; leaving IMCR in
 * APIC mode means the 8259 unmask has no effect on the CPU. */
static void pic_force_legacy_mode(void)
{
    outb(IMCR_INDEX, IMCR_SELECT);
    outb(IMCR_DATA, IMCR_PIC_MODE);
}

void pic_init(void) {
    pic_force_legacy_mode();
    pic_remap(0x20, 0x28);
    outb(PIC1_DATA, 0xFD);   /* IRQ1 (keyboard) enabled, IRQ0 enabled below */
    outb(PIC2_DATA, 0xFF);
    klog("pic", "legacy PIC mode forced (IMCR select/data 0x22/0x23)");
}