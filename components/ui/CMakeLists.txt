# 屏幕(CO5300)关闭时,UI 不编译任何源文件(图片等不进固件,不占 flash/RAM)。
# 注意:REQUIRES 在早期组件展开阶段收集,此时 Kconfig 尚未生效,不能条件化;
#       只能条件化 SRCS(与 main/CMakeLists.txt 同一套路)。lvgl 关屏时无人引用,
#       链接期 --gc-sections 会整体剔除。
set(_ui_srcs "")
if (CONFIG_JOYINSIDE_LCD_CO5300_ENABLE)
    set(_ui_srcs
        "ui.c"
        "ui_helpers.c"
        "screens/ui_WinMain.c"
        "screens/ui_WinSub.c"
        "components/ui_comp_hook.c"
        "images/ui_img_baby_noalpha_png.c"
        "images/ui_img_baby2_noalpha_png.c")
endif()

idf_component_register(
    SRCS ${_ui_srcs}
    INCLUDE_DIRS "." "lv_compat"
    REQUIRES lvgl
)
