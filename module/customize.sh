#!/system/bin/sh
ui_print "NoiseAnd 0.7.0-beta: шумоподавление микрофона"
ui_print "Нужен Zygisk. Перезагрузите телефон, затем откройте"
ui_print "страницу модуля и запишите образец голоса."
if [ "$ARCH" != "arm64" ]; then
    abort "Only arm64 is supported."
fi
set_perm_recursive "$MODPATH" 0 0 0755 0644
set_perm "$MODPATH/post-fs-data.sh" 0 0 0755
set_perm "$MODPATH/customize.sh" 0 0 0755
set_perm "$MODPATH/uninstall.sh" 0 0 0755
set_perm "$MODPATH/service.sh" 0 0 0755
