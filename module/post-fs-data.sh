#!/system/bin/sh
MODDIR=${0%/*}
# Zygisk loads files before app specialization; no SELinux rules are relaxed.
chcon -R u:object_r:system_file:s0 "$MODDIR/lib" "$MODDIR/models" 2>/dev/null
chmod 755 "$MODDIR/lib" "$MODDIR/models"
chmod 644 "$MODDIR/lib/"* "$MODDIR/models/"*
