# 仓库内维护的 esp_cron：调度逻辑沿用上游 esp_cron 0.0.8，表达式引擎换成 supertinycron 的
# ccronexpr 副本（支持 6/7 段、第 7 段年、? L W # 与月/周英文名）。两者都是仓库内代码，不引入托管依赖。
idf_component_register(SRCS "esp_cron.c" "library/jobs/jobs.c" "library/ccronexpr/ccronexpr.c"
                       INCLUDE_DIRS "library/jobs" "library/ccronexpr" "include" "."
                       REQUIRES esp_timer)

# 引擎在 ESP 平台必须按本地时间计算，否则内部直接 #error（timegm 不可用）。
target_compile_definitions(${COMPONENT_LIB} PRIVATE CRON_USE_LOCAL_TIME)

# 引擎用 char 直接作 ctype 入参，ESP-IDF 默认把 char-subscripts 当错误；与上游组件保持一致关掉。
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-char-subscripts)
