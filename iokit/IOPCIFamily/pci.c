#include "pci.h"
#include "io.h"
#include "stdio.h"
#include "klog.h"
#include "klibc.h"
#include <stddef.h>

static struct pci_device g_pci_devices[PCI_MAX_DETECTED];
static int g_pci_count;
static u8 g_scanned_buses[PCI_MAX_BUSES / 8];

struct pci_named_id {
    u16 id;
    const char *name;
};

struct pci_named_device {
    u16 vendor;
    u16 device;
    const char *name;
};

static const struct pci_named_id pci_vendors[] = {
    { 0x046D, "Logitech" },
    { 0x1002, "AMD/ATI" },
    { 0x1022, "AMD" },
    { 0x1028, "Dell" },
    { 0x1033, "NEC" },
    { 0x103C, "HP" },
    { 0x106B, "Apple" },
    { 0x10DE, "NVIDIA" },
    { 0x10EC, "Realtek" },
    { 0x1106, "VIA" },
    { 0x14E4, "Broadcom" },
    { 0x144D, "Samsung" },
    { 0x168C, "Qualcomm Atheros" },
    { 0x15AD, "VMware" },
    { 0x17AA, "Lenovo" },
    { 0x1912, "Renesas" },
    { 0x1AF4, "Virtio" },
    { 0x1B4B, "Marvell" },
    { 0x1B21, "ASMedia" },
    { 0x1B6F, "Etron" },
    { 0x1B73, "Fresco Logic" },
    { 0x8086, "Intel" },
    { 0x1234, "QEMU" },
};

static const struct pci_named_device pci_devices[] = {
    { 0x1002, 0x4386, "SBx00/SB7xx SATA controller" },
    { 0x1022, 0x145C, "AMD USB controller" },
    { 0x1022, 0x15E0, "AMD USB controller" },
    { 0x1022, 0x15E1, "AMD USB controller" },
    { 0x1033, 0x0194, "uPD720200 USB 3.0 controller" },
    { 0x10EC, 0x8139, "RTL-8139 Fast Ethernet controller" },
    { 0x10EC, 0x8168, "RTL8111/8168 Gigabit Ethernet controller" },
    { 0x1106, 0x3432, "VIA USB 3.0 controller" },
    { 0x1234, 0x1111, "QEMU virtual graphics adapter" },
    { 0x1B36, 0x000D, "QEMU xHCI controller" },
    { 0x15AD, 0x0405, "VMware SVGA II adapter" },
    { 0x1AF4, 0x1000, "Virtio network device" },
    { 0x1AF4, 0x1001, "Virtio block device" },
    { 0x1B21, 0x1042, "ASM1042 USB 3.0 controller" },
    { 0x1B21, 0x1142, "ASMedia USB 3.1 controller" },
    { 0x1B6F, 0x7023, "EJ168 USB 3.0 controller" },
    { 0x1B73, 0x1000, "Fresco Logic USB 3.0 controller" },
    { 0x8086, 0x1E31, "Panther Point xHCI controller" },
    { 0x8086, 0x8C2D, "Lynx Point EHCI controller" },
    { 0x8086, 0x8C31, "Lynx Point xHCI controller" },
    { 0x8086, 0x8C33, "Lynx Point USB controller" },
    { 0x8086, 0x8D31, "Lynx Point-EX xHCI controller" },
    { 0x8086, 0x9C31, "Lynx Point-LP xHCI controller" },
    { 0x8086, 0x9C33, "Lynx Point-LP USB controller" },
    { 0x8086, 0x9CB1, "Wildcat Point-LP xHCI controller" },
    { 0x8086, 0x9CB2, "Wildcat Point-LP USB controller" },
    { 0x8086, 0x9D2F, "Sunrise Point-LP xHCI controller" },
    { 0x8086, 0xA12F, "Sunrise Point-H xHCI controller" },
    { 0x8086, 0xA36D, "Intel xHCI controller" },
    { 0x8086, 0x8A13, "Ice Lake xHCI controller" },
    { 0x8086, 0x9A13, "Tiger Lake xHCI controller" },
    { 0x8086, 0x51ED, "Alder Lake-P xHCI controller" },
    { 0x8086, 0x54ED, "Alder Lake-N xHCI controller" },
};

static void pci_scan_bus(u8 bus);

u32 pci_config_read(u8 bus, u8 dev, u8 func, u8 offset) {
    u32 addr = (u32)((bus << 16) | (dev << 11) | (func << 8) | (offset & 0xFC) | 0x80000000);
    outl(PCI_CONFIG_ADDR, addr);
    return inl(PCI_CONFIG_DATA);
}

/* read a single byte lane from config space */
u8 pci_config_read_byte(u8 bus, u8 dev, u8 func, u8 offset) {
    return (pci_config_read(bus, dev, func, offset)
            >> ((offset & 3) * 8)) & 0xFF;
}

void pci_config_write(u8 bus, u8 dev, u8 func, u8 offset, u32 val) {
    u32 addr = (u32)((bus << 16) | (dev << 11) | (func << 8) | (offset & 0xFC) | 0x80000000);
    outl(PCI_CONFIG_ADDR, addr);
    outl(PCI_CONFIG_DATA, val);
}

void pci_config_write_word(u8 bus, u8 dev, u8 func, u8 offset, u16 val) {
    u32 addr = (u32)((bus << 16) | (dev << 11) | (func << 8) | (offset & 0xFC) | 0x80000000);
    outl(PCI_CONFIG_ADDR, addr);
    outw(PCI_CONFIG_DATA + (offset & 2), val);
}

static void pci_add_device(u8 bus, u8 dev, u8 func) {
    if (g_pci_count >= PCI_MAX_DETECTED)
        return;

    u32 id = pci_config_read(bus, dev, func, PCI_VENDOR_ID);
    u16 vendor = id & 0xFFFF;
    u16 device = (id >> 16) & 0xFFFF;

    u32 class_rev = pci_config_read(bus, dev, func, PCI_REVISION_ID);
    u8 class_code = (class_rev >> 24) & 0xFF;
    u8 subclass   = (class_rev >> 16) & 0xFF;
    u8 progif     = (class_rev >> 8) & 0xFF;

    u32 hdr = pci_config_read(bus, dev, func, PCI_HEADER_TYPE);
    u8 header_type = hdr & 0xFF;

    struct pci_device *pd = &g_pci_devices[g_pci_count];
    pd->bus = bus;
    pd->dev = dev;
    pd->func = func;
    pd->vendor_id = vendor;
    pd->device_id = device;
    pd->class_code = class_code;
    pd->subclass = subclass;
    pd->progif = progif;
    pd->header_type = header_type;
    pd->revision = class_rev & 0xFF;
    pd->subsystem_vendor_id = 0;
    pd->subsystem_device_id = 0;

    if ((header_type & 0x7F) == 0x00) {
        for (int i = 0; i < 6; i++)
            pd->bar[i] = pci_config_read(bus, dev, func, PCI_BAR0 + i * 4);

        u32 irq = pci_config_read(bus, dev, func, PCI_INTERRUPT_LINE);
        pd->irq_line = irq & 0xFF;
        u32 subsystem = pci_config_read(bus, dev, func, PCI_SUBSYSTEM_VENDOR);
        pd->subsystem_vendor_id = subsystem & 0xFFFF;
        pd->subsystem_device_id = subsystem >> 16;
    } else {
        for (int i = 0; i < 6; i++)
            pd->bar[i] = 0;
        pd->irq_line = 0;
    }

    pd->present = 1;
    g_pci_count++;
}

static void pci_check_function(u8 bus, u8 dev, u8 func) {
    u32 class_rev = pci_config_read(bus, dev, func, PCI_REVISION_ID);
    u8 class_code = (class_rev >> 24) & 0xFF;
    u8 subclass   = (class_rev >> 16) & 0xFF;

    pci_add_device(bus, dev, func);

    /* recurse through PCI-to-PCI bridges */
    if (class_code == PCI_CLASS_BRIDGE && subclass == PCI_SUBCLASS_PCI_BRIDGE) {
        u8 hdr = pci_config_read_byte(bus, dev, func, PCI_HEADER_TYPE);
        if ((hdr & 0x7F) == 0x01) {
            u8 secondary = pci_config_read_byte(bus, dev, func,
                                            PCI_SECONDARY_BUS);
            if (secondary)
                pci_scan_bus(secondary);
        }
    }
}

static void pci_check_device(u8 bus, u8 dev) {
    u32 id = pci_config_read(bus, dev, 0, PCI_VENDOR_ID);
    if (id == 0xFFFFFFFF)
        return;

    u32 hdr = pci_config_read(bus, dev, 0, PCI_HEADER_TYPE);
    int multifunc = (hdr & 0x80) != 0;

    /* enumerate each function exactly once */
    for (u8 func = 0; func < PCI_MAX_FUNCTIONS; func++) {
        id = pci_config_read(bus, dev, func, PCI_VENDOR_ID);
        if (id == 0xFFFFFFFF)
            continue;
        pci_check_function(bus, dev, func);
        if (!multifunc)
            break;
    }
}

static void pci_scan_bus(u8 bus) {
    if (g_scanned_buses[bus >> 3] & (1 << (bus & 7)))
        return;
    g_scanned_buses[bus >> 3] |= 1 << (bus & 7);

    for (u8 dev = 0; dev < PCI_MAX_DEVICES; dev++)
        pci_check_device(bus, dev);
}

int pci_scan(void) {
    g_pci_count = 0;
    klibc.memset(g_scanned_buses, 0, sizeof(g_scanned_buses));

    u32 hdr = pci_config_read(0, 0, 0, PCI_HEADER_TYPE);
    if ((hdr & 0x80) == 0) {
        pci_scan_bus(0);
    } else {
        for (int bus = 0; bus < PCI_MAX_BUSES; bus++)
            pci_scan_bus(bus);
    }

    klog("PCI", "%d devices found", g_pci_count);
    return g_pci_count;
}

int pci_find_class(u8 class, u8 subclass, u8 progif,
                   u8 *bus, u8 *dev, u8 *func) {
    if (!bus || !dev || !func)
        return -1;
    for (int i = 0; i < g_pci_count; i++) {
        struct pci_device *pd = &g_pci_devices[i];
        if (!pd->present)
            continue;
        if (pd->class_code == class && pd->subclass == subclass
            && (progif == 0xFF || pd->progif == progif)) {
            *bus = pd->bus;
            *dev = pd->dev;
            *func = pd->func;
            return 0;
        }
    }
    return -1;
}

struct pci_device *pci_find_vendev(u16 vendor, u16 device) {
    for (int i = 0; i < g_pci_count; i++) {
        struct pci_device *pd = &g_pci_devices[i];
        if (!pd->present)
            continue;
        if (pd->vendor_id == vendor && pd->device_id == device)
            return pd;
    }
    return NULL;
}

const char *pci_vendor_name(u16 vendor)
{
    for (u32 i = 0; i < sizeof(pci_vendors) / sizeof(pci_vendors[0]); i++)
        if (pci_vendors[i].id == vendor)
            return pci_vendors[i].name;
    return "Unknown vendor";
}

const char *pci_device_name(u16 vendor, u16 device)
{
    for (u32 i = 0; i < sizeof(pci_devices) / sizeof(pci_devices[0]); i++)
        if (pci_devices[i].vendor == vendor && pci_devices[i].device == device)
            return pci_devices[i].name;
    return "Unknown device";
}

const char *pci_class_name(u8 class_code, u8 subclass, u8 progif)
{
    if (class_code == 0x00) return "Unclassified";
    if (class_code == 0x01) {
        if (subclass == 0x00) return "SCSI storage";
        if (subclass == 0x01) return "IDE storage";
        if (subclass == 0x06) return "SATA storage";
        if (subclass == 0x08) return "NVMe storage";
        if (subclass == 0x04) return "RAID storage";
        return "Mass storage";
    }
    if (class_code == 0x02) {
        if (subclass == 0x00) return "Ethernet controller";
        if (subclass == 0x80) return "Other network controller";
        return "Network controller";
    }
    if (class_code == 0x03) {
        if (subclass == 0x00) return "VGA controller";
        if (subclass == 0x02) return "3D controller";
        return "Display controller";
    }
    if (class_code == 0x04) return "Multimedia controller";
    if (class_code == 0x05) return "Memory controller";
    if (class_code == 0x06) {
        if (subclass == 0x00) return "Host bridge";
        if (subclass == 0x01) return "ISA bridge";
        if (subclass == 0x04) return "PCI bridge";
        if (subclass == 0x07) return "CardBus bridge";
        if (subclass == 0x09) return "PCI-to-PCI bridge";
        return "Bridge";
    }
    if (class_code == 0x07) return "Communication controller";
    if (class_code == 0x08) return "System peripheral";
    if (class_code == 0x09) return "Input controller";
    if (class_code == 0x0A) return "Docking station";
    if (class_code == 0x0B) return "Processor";
    if (class_code == 0x0C) {
        if (subclass == 0x03) {
            if (progif == 0x00) return "USB UHCI controller";
            if (progif == 0x10) return "USB OHCI controller";
            if (progif == 0x20) return "USB EHCI controller";
            if (progif == 0x30) return "USB xHCI controller";
            return "USB controller";
        }
        if (subclass == 0x00) return "FireWire controller";
        if (subclass == 0x05) return "SMBus controller";
        return "Serial bus controller";
    }
    if (class_code == 0x0D) return "Wireless controller";
    if (class_code == 0x0E) return "Intelligent I/O controller";
    if (class_code == 0x0F) return "Satellite controller";
    if (class_code == 0x10) return "Encryption controller";
    if (class_code == 0x11) return "Signal processing controller";
    if (class_code == 0x12) return "Processing accelerator";
    if (class_code == 0x13) return "Non-essential instrumentation";
    return "Other controller";
}

void pci_list(void) {
    for (int i = 0; i < g_pci_count; i++) {
        struct pci_device *pd = &g_pci_devices[i];
        klog("PCI", "%02x:%02x.%u %04x:%04x %s %s (%s) rev=%02x",
             pd->bus, pd->dev, pd->func,
             pd->vendor_id, pd->device_id,
             pci_vendor_name(pd->vendor_id),
             pci_device_name(pd->vendor_id, pd->device_id),
             pci_class_name(pd->class_code, pd->subclass, pd->progif),
             pd->revision);
        if (pd->subsystem_vendor_id && pd->subsystem_vendor_id != 0xFFFF)
            klog("PCI", "  subsystem %04x:%04x (%s)",
                 pd->subsystem_vendor_id, pd->subsystem_device_id,
                 pci_vendor_name(pd->subsystem_vendor_id));
    }
}

struct pci_device *pci_get_device(int index) {
    if (index < 0 || index >= g_pci_count)
        return 0;
    return &g_pci_devices[index];
}

int pci_device_count(void) {
    return g_pci_count;
}
