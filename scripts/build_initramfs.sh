#!/bin/sh
#
# build_initramfs.sh - build the XKERN recovery initramfs.
#
# Stages the init script and XC/XVM hello-world app under initrd_stage/ and packs it as a newc cpio
# archive into iso/boot/init.cpio, which GRUB loads as a multiboot module
# (see iso/boot/grub/grub.cfg).
# Requires Python 3 and cpio.

set -e

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
STAGE="$ROOT/initrd_stage"
OUT="$ROOT/iso/boot/init.cpio"
STAGE_INIT="$STAGE/init"
APP_TOOL="$ROOT/tools/xc/xc-tool.py"
APP_SOURCE="$ROOT/tools/xc/examples/hello.xc"
SYSRC="$ROOT/osfmk/sysrc"

rm -rf "$STAGE"
mkdir -p "$STAGE/Applications"
mkdir -p "$STAGE/etc/systemd/system"
mkdir -p "$STAGE/etc/sysrc"

# sysrc units and policy, read directly out of the initramfs at boot.
cp "$SYSRC"/units/*.service "$STAGE/etc/systemd/system/"
cp "$SYSRC/units.list" "$STAGE/etc/systemd/system/"
cp "$SYSRC"/config/*.conf "$STAGE/etc/sysrc/"
cp "$SYSRC/config/plugins.list" "$STAGE/etc/sysrc/"

cat > "$STAGE/etc/config.conf" <<'EOF'
header=/etc/osi.txt
EOF

touch "$STAGE/etc/osi.txt"
cat "$ROOT/kver" | cat >> "$STAGE/etc/osi.txt"
python3 "$APP_TOOL" new init -o "$STAGE/Applications"
cp "$APP_SOURCE" "$STAGE/Applications/init.app/src/main.xc"
python3 "$APP_TOOL" build "$STAGE/Applications/init.app"
rm "$STAGE/Applications/init.app/src/main.xc"
rm "$STAGE/Applications/init.app/README.md"
python3 "$APP_TOOL" new second -o "$STAGE/Applications"
cp "$ROOT/tools/xc/examples/math.xc" "$STAGE/Applications/second.app/src/main.xc"
python3 "$APP_TOOL" build "$STAGE/Applications/second.app"


# sysrc starts the applications from init-app.service / second-app.service;
# /init only hands control to the getty once the service graph is up.
cat > "$STAGE_INIT" <<'EOF'
echo [init] sysrc service graph is active
exit
EOF

mkdir -p "$(dirname "$OUT")"
(cd "$STAGE" && find . -type f | sort | cpio -o -H newc > "$OUT")

echo "build_initramfs: $OUT ($(wc -c < "$OUT") bytes)"
