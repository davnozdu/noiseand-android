#!/system/bin/sh
ui_print "NoiseAnd 0.6.0: ARM64 Java AudioRecord processing"
ui_print "Requires Zygisk. Cellular auto mode is optional in KernelSU WebUI on CPH2745."
if [ "$ARCH" != "arm64" ]; then
    abort "Only arm64 is supported."
fi
set_perm_recursive "$MODPATH" 0 0 0755 0644
set_perm "$MODPATH/post-fs-data.sh" 0 0 0755
set_perm "$MODPATH/customize.sh" 0 0 0755
set_perm "$MODPATH/uninstall.sh" 0 0 0755
set_perm "$MODPATH/service.sh" 0 0 0755
