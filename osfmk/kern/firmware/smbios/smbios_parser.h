@pragma once

#include <stdint.h>
#include <stddef.h>
#include "types.h"

typedef struct __attribute__((packed)){
    u8 type;
    u8 length;
    u16 handle;
} smbios_header_t;

typedef enum{
    SMBIOS_OK =0,
    SMBIOS_INVALID_ARGUMENT,
    SMBIOS_INVALID_STRUCTER,
    SMBIOS_MISSING_END_MARKER
} smbios_status_t;
