#!/bin/sh
#
# build_initramfs.sh - stage a macOS-style rootfs in init/ and pack it with
# GNU cpio into iso/boot/init.cpio.
#
# GRUB loads the archive as the first multiboot module.  It contains
# /etc/sysrc units, all XC example apps and the /init script that sysrc
# (PID 1) resumes after the unit graph is up.  Requires Python 3 and cpio.

set -e

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
STAGE="${STAGE_DIR:-$ROOT/init}"
OUT="${INITRAMFS_OUT:-$ROOT/iso/boot/init.cpio}"
APP_TOOL="$ROOT/tools/xc/xc-tool.py"
EXAMPLES="$ROOT/tools/xc/examples"
SYSRC="$ROOT/osfmk/sysrc"

build_app() {
    name="$1"
    source="$2"
    dest="$STAGE/Applications/$name.app"

    python3 "$APP_TOOL" new "$name" -o "$STAGE/Applications"
    cp "$source" "$dest/src/main.xc"
    python3 "$APP_TOOL" build "$dest"
}

rm -rf "$STAGE"

# macOS-style rootfs skeleton.  GNU cpio emits every directory below, so
# /Applications, /Bin, /Library, ... exist in the boot ramfs.
for dir in \
    Applications \
    Bin \
    Library \
    Library/XKERN \
    Library/XKERN/Apps \
    System \
    System/Library \
    System/Library/CoreServices \
    Users \
    Users/root \
    usr \
    usr/bin \
    usr/lib \
    usr/share \
    var \
    var/log \
    etc/loginct \
    dev \
    proc \
    tmp \
    etc \
    etc/sysrc \
    etc/sysrc/units
do
    mkdir -p "$STAGE/$dir"
done

# sysrc units, plugin policy and permission table.
cp "$SYSRC"/units/*.service "$STAGE/etc/sysrc/units/"
cp "$SYSRC/units.list" "$STAGE/etc/sysrc/units/"
cp "$SYSRC"/config/*.conf "$STAGE/etc/sysrc/"
cp "$SYSRC/config/plugins.list" "$STAGE/etc/sysrc/"
cp "$SYSRC/osperm.table" "$STAGE/etc/sysrc/osperm.table"
cp "$SYSRC/loginct/users.conf" "$STAGE/etc/loginct/users.conf"

cat > "$STAGE/etc/config.conf" <<'EOF'
header=/etc/osi.txt
EOF

if [ -f "$ROOT/kver" ]; then
    cp "$ROOT/kver" "$STAGE/etc/osi.txt"
else
    printf 'XKERN\n' > "$STAGE/etc/osi.txt"
fi

# Stage every enabled XC example as its own .app bundle.  init.app and
# second.app are always built because sysrc units reference them; the
# remaining choices come from osfmk/sysrc/initrd.apps (kmenuconfig edits it).
APP_LIST="$SYSRC/initrd.apps"
app_enabled() {
    name="$1"
    enabled=""
    if [ -f "$APP_LIST" ]; then
        enabled=$(sed -n "s/^$name=//p" "$APP_LIST" | head -1)
    fi
    [ -z "$enabled" ] && enabled=1
    [ "$enabled" != "0" ]
}

build_app init "$EXAMPLES/hello.xc"
build_app second "$EXAMPLES/math.xc"
for source in "$EXAMPLES"/*.xc; do
    [ -e "$source" ] || continue
    name="$(basename "$source" .xc)"
    app_enabled "$name" || continue
    build_app "$name" "$source"
done

# /init is resumed by sysrc once the service graph is complete.
cat > "$STAGE/init" <<'EOF'
echo sysrc service graph is active
echo starting login control as pid 2 on console 2
app /Applications/loginct.app
exit
EOF
chmod 0755 "$STAGE/init"
cp "$STAGE/init" "$STAGE/Bin/init"

mkdir -p "$(dirname "$OUT")"
(cd "$STAGE" && find . -print0 | LC_ALL=C sort -z | \
    cpio -o -H newc --null --quiet > "$OUT")

echo "build_initramfs: $OUT ($(wc -c < "$OUT") bytes)"
