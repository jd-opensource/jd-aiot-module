# LVGL 显示 port(CO5300): DMA flush / TE 同步 / 双缓冲分配 / 触摸 indev。
# 屏幕(CO5300)关闭时不编译源文件(无人引用,链接期 --gc-sections 剔除)。
# 注意:REQUIRES 在早期组件展开阶段收集,Kconfig 尚未生效,不能条件化;只能条件化 SRCS。
set(_srcs "")
if (CONFIG_JOYINSIDE_LCD_CO5300_ENABLE)
    set(_srcs "lvgl_app.c" "screens_ui.c" "raw_img_decoder.c")
endif()

idf_component_register(
    SRCS ${_srcs}
    INCLUDE_DIRS "."
    REQUIRES lvgl esp_lcd esp_timer esp_driver_gpio spiffs
)
