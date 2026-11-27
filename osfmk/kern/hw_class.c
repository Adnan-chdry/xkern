#include <xkern/libkern/libkern/klibc.h>
#include <xkern/libkern/libkern/klog.h>
#include "./hw_class.h"
#include "kernel.config"

static const struct hw_class hw={
    .name="unknown",
    .ver="26",
    .type="desktop",
    .os_ver="2618.0.1"
};

void HW_INF(){
    klog("hw_name","hardware and os table:");
    klibc.printf("{\n");
    klibc.printf("  .name=%s\n",hw.name);
    klibc.printf("  .type=%s\n",hw.type);
    klibc.printf("  .os-ver=%s\n",hw.os_ver);
    klibc.printf("  .kernel-maj-ver=%s\n",hw.ver);
    klibc.printf("}\n");
}
