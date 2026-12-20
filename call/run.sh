#!/system/bin/sh
set -eu
cd /data/adb/noise-call
export CLASSPATH=$PWD/classes.dex
case "${1:-status}" in
    status|selftest|silent|uplink|offline|reset|bridge) ;;
    *) exit 2 ;;
esac
if [ "${1:-status}" = bridge ]; then
    mkdir running || exit 1
    cleanup() {
        if [ -f running/armed ]; then
            timeout 5 app_process /system/bin CallProbe reset || return 1
            rm -f running/armed
        fi
        rmdir running
    }
    trap cleanup EXIT
    trap 'exit 1' HUP TERM INT
fi
timeout -k 2 22 app_process /system/bin CallProbe "${1:-status}"
