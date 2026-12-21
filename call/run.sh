#!/system/bin/sh
set -eu
umask 077
cd /data/adb/noise-call
export CLASSPATH=$PWD/classes.dex
mode=/data/adb/modules/noiseand/models/global.mode
write_mode() {
    printf %s "$1" | dd of="$mode" bs=1 count=1 conv=notrunc 2>/dev/null
}
case "${1:-}" in
    auto_on) touch auto.enabled; exit 0 ;;
    auto_off) rm -f auto.enabled auto.live; exit 0 ;;
    global_on)
        test "$(wc -c <profile.bin)" -eq 2048
        touch global.enabled
        write_mode 1
        exit 0 ;;
    global_off|forget)
        rm -f global.enabled
        write_mode 0
        if [ "$1" = global_off ]; then exit 0; fi ;;
esac
if [ -f auto.enabled ]; then echo auto=on; else echo auto=off; fi
if [ -f global.enabled ]; then echo global=on; else echo global=off; fi
case "${1:-status}" in
    auto|status|selftest|silent|uplink|offline|reset|bridge|personal|record|files|forget) ;;
    import|checkfile) case "${2:-}" in ""|*[!A-Za-z0-9_-]*) exit 2;; esac ;;
    *) exit 2 ;;
esac
case "${1:-status}" in
  record|import|forget|personal|bridge|auto)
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
# PAL needs the /data/local/tmp linker namespace; stage the incall-music writer there.
stage_music() {
    src=/data/adb/modules/noiseand/call/pal_music
    dst=/data/local/tmp/.noiseand_pal_music
    if [ ! -x "$dst" ] || ! cmp -s "$src" "$dst"; then
        cp -f "$src" "$dst.tmp" && chmod 755 "$dst.tmp" &&
            chcon u:object_r:shell_data_file:s0 "$dst.tmp" && mv -f "$dst.tmp" "$dst"
    fi
}
case "${1:-}" in auto|bridge|personal) stage_music ;; esac
limit=22
if [ "${1:-}" = record ]; then limit=35; fi
case "${1:-}" in
    auto)
        date >last-tx.log
        app_process /system/bin CallProbe auto >>last-tx.log 2>&1
        exit $? ;;
    personal|bridge)
        result=0
        timeout -k 2 "$limit" app_process /system/bin CallProbe "$1" >last-tx.log 2>&1 || result=$?
        cat last-tx.log
        exit "$result" ;;
esac
timeout -k 2 "$limit" app_process /system/bin CallProbe "${1:-status}" "${2:-}"
