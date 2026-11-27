#!/bin/sh
#
# build_test_initrd.sh - stage a standalone test rootfs in test/initrd and
# pack it as test/initrd.cpio.  Uses the same rootfs builder as `make iso`,
# but never touches the boot ISO.

set -e

ROOT="$(cd "$(dirname "$0")/.." && pwd)"

STAGE_DIR="$ROOT/test/initrd" \
INITRAMFS_OUT="$ROOT/test/initrd.cpio" \
    "$ROOT/scripts/build_initramfs.sh"

echo "build_test_initrd: $ROOT/test/initrd.cpio"
