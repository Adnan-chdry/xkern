#include "klog.h"
#include "klibc.h"
#include <stdexcept>

#define SMBIOS_END_OF_TABLE 127

static void smbios_error(void)
{
    klog("smbios","err");
}

smbios_status_t smbios_validate(const void *table,size_t table_length){
    if (!table||table_length<6){
        smbios_error();
        return SMBIOS_INVALID_ARGUMENT;
    }
    const u8 *base = table;
    size_t offset = 0;
    while (offset <= table_length-4){
        const u8 *s = base + offset;
        u8 type =s[0];
        u8 length = s[1];
        if (length <4 || length>table_length-offset){
            smbios_error();
            return SMBIOS_INVALID_STRUCTURE;
        }
        size_t strings_start = offset + length;
        size_t end = strings_start;
        while (end + 1 < table_length){
            if(base[end]==0 && base[end+1]==0)
                break;
            end++;
        }
        if (end + 1 >= table_length){
            smbios_error();
            return SMBIOS_INVALID_STRUCTURE;
        }
        if (type==SMBIOS_END_OF_TABLE){
            if(length != 4 || end != strings_start){
                smbios_error();
                return SMBIOS_INVALID_STRUCTURE;
            }
            return SMBIOS_OK;
        }
        offset = end + 2;
    }
    smbios_error();
    return SMBIOS_MISSING_END_MARKER;
}
