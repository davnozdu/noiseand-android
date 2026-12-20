#!/system/bin/sh
ui_print "NoiseAnd 0.1.0-alpha: ARM64 Java AudioRecord processing"
ui_print "Requires Zygisk. MediaRecorder, native AAudio and cellular calls are not covered."
if [ "$ARCH" != "arm64" ]; then
    abort "Only arm64 is supported."
fi
set_perm_recursive "$MODPATH" 0 0 0755 0644
set_perm "$MODPATH/post-fs-data.sh" 0 0 0755
set_perm "$MODPATH/customize.sh" 0 0 0755
