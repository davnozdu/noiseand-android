#!/system/bin/sh
MODDIR=${0%/*}
if [ -f /data/adb/noise-call/global.enabled ] && [ -f /data/adb/noise-call/profile.bin ]; then
    printf 1 > "$MODDIR/models/global.mode"
else
    printf 0 > "$MODDIR/models/global.mode"
fi
# Zygisk loads files before app specialization; no SELinux rules are relaxed.
chcon -R u:object_r:system_file:s0 "$MODDIR/lib" "$MODDIR/models" 2>/dev/null
chmod 755 "$MODDIR/lib" "$MODDIR/models"
chmod 644 "$MODDIR/lib/"* "$MODDIR/models/"*
# Keep the private profile outside the module so that updates preserve it.
BASE=/data/adb/noise-call
mkdir -p "$BASE" || exit 1
chmod 700 "$BASE" || exit 1
for f in run.sh libnoise-call.so classes.dex fast_int8.onnx speaker.onnx; do
    ln -sfn "$MODDIR/call/$f" "$BASE/$f" || exit 1
done
# No diagnostic process can survive a reboot.
rm -f "$BASE/running/armed" "$BASE/profile.bin.tmp" "$BASE/yield"
rmdir "$BASE/running" 2>/dev/null || true
