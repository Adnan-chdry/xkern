#include <xkern/libkern/libkern/klibc.h>
#include <xkern/libkern/libkern/klog.h>
#include "./incs/sysrc.h"
#include "./osperm.table"
#include "types.h"

struct perm_t {
    u16 id;
    const char *title;
};

static const struct perm_t perm_id[] ={
};


int takeover(){
    console_log("proccess has started <sysrc>");
    console_ret(CON_GRANT);
}
