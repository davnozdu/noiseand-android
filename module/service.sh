#!/system/bin/sh
MODDIR=/data/adb/modules/noiseand
[ "$(getprop ro.product.model)" = CPH2745 ] || exit 0
cd /data/adb/noise-call || exit 1
umask 077
exec 0<>watch.lock
flock -n 0 || exit 0
while [ "$(getprop sys.boot_completed)" != 1 ]; do sleep 3; done
export CLASSPATH=$PWD/classes.dex
while [ -f "$MODDIR/module.prop" ] && [ ! -e "$MODDIR/disable" ]; do
    rm -f auto.live
    app_process /system/bin CallProbe watch >watch.log 2>&1
    sleep 10
done
