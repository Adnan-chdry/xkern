#!/bin/sh

OUT="osfmk/etc/hw_open_key.c"
OUTH="osfmk/etc/hw_open_key.h"

OPENT_CORE_CODE="0120x-29jkd-29923-sasd"
OART_CORE="xa20-opw-genf"
KERN_SEQ="sig-12-2029"

mkdir -p "$(dirname "$OUT")"


cat > "OUT" <<EOF
/*
    xkern signatures from current branch
*/

#include "types.h"

const char opent[] = "$OPENT_CORE_CODE"
const char oart[] = "$OART_CORE"
const char kernseq[] = "$KERN_SEQ"

EOF
