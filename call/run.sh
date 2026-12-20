#!/system/bin/sh
set -eu
umask 077
cd /data/adb/noise-call
export CLASSPATH=$PWD/classes.dex
case "${1:-status}" in
    status|selftest|silent|uplink|offline|reset|bridge|personal|record|files|forget) ;;
    import|checkfile) case "${2:-}" in ""|*[!A-Za-z0-9_-]*) exit 2;; esac ;;
    *) exit 2 ;;
esac
case "${1:-status}" in
  record|import|forget|personal|bridge)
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
    ;;
esac
limit=22
if [ "${1:-}" = record ]; then limit=35; fi
timeout -k 2 "$limit" app_process /system/bin CallProbe "${1:-status}" "${2:-}"
