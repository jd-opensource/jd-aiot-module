idf_component_register(SRCS "esp_lcd_co5300.c" "esp_lcd_co5300_spi.c" "esp_lcd_co5300_mipi.c"
                       INCLUDE_DIRS "include"
                       PRIV_INCLUDE_DIRS "priv_include"
                       REQUIRES "esp_lcd" "driver")

# 上游用 cmake_utilities 的 cu_pkg_define_version 注入版本宏；本工程把组件
# 直接拷进 components/ 不带该依赖，故在此手动定义这三个宏（仅用于一条日志）。
# 版本对应 espressif/esp_lcd_co5300 v2.0.3。
target_compile_definitions(${COMPONENT_LIB} PRIVATE
    ESP_LCD_CO5300_VER_MAJOR=2
    ESP_LCD_CO5300_VER_MINOR=0
    ESP_LCD_CO5300_VER_PATCH=3)
