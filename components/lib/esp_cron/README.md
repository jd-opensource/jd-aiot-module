# esp_cron（仓库内维护副本）

本组件是两份上游代码的仓库内副本，不依赖任何托管组件：

| 目录 | 来源 | 许可证 | 用途 |
|---|---|---|---|
| `esp_cron.c`、`include/`、`library/jobs/` | `bubao/esp_cron` registry 0.0.8（上游 <https://github.com/bubao/esp_cron>） | 见 `LICENSE.txt` | 调度器：esp_timer 单次定时、job 链表、引用计数、校时重排 |
| `library/ccronexpr/` | `espressif/supertinycron` 2.0.0~2 里的 `ccronexpr.c` / `ccronexpr.h`（上游 <https://github.com/espressif/idf-extra-components>，提交 `746e83ddbea0db9c3d24993a87c4c737a60337ae`） | Apache-2.0，见 `library/ccronexpr/LICENSE.txt` | 表达式引擎：6/7 段、第 7 段年（1970–2200）、`? L W #`、月/周英文名 |

之所以复制进仓库：托管依赖目录 `managed_components/` 被 git 忽略、CI 又从内网镜像重新拉取，
无法在里面替换表达式引擎；而上游 esp_cron 自带的 ccronexpr 只认 6 段，也不支持 `L`/`W`/`#`。

## 相对上游的改动

只有一处，在 `esp_cron.c`：

- `cron_job_schedule()` / `cron_job_schedule_nosched()`：`cron_next()` 返回
  `CRON_INVALID_INSTANT`（-1，表示年已过期或表达式永不再触发）时不再插入调度表。
  不补这一处的话 -1 会被当成"已到期"，延迟被夹到 `CONFIG_ESP_CRON_MIN_DELAY_US`，
  定时器以 1 ms 周期反复触发并反复创建 runner 任务。

`library/ccronexpr/` 与上游完全一致，未做修改。`esp_cron.c`、`library/jobs/` 其余部分也与上游一致，
方便后续合并上游修复。

## 编译约定

`CMakeLists.txt` 给引擎加了 `CRON_USE_LOCAL_TIME`：引擎默认按 UTC 计算，ESP 平台没有 `timegm()`，
不加这个宏会在编译期直接 `#error`。闹钟按设备本地时间触发也依赖它。

## 升级上游

- 调度器：用新版 `esp_cron.c`、`library/jobs/` 覆盖，重新应用上面的 `-1` 改动。
- 引擎：用新版 `ccronexpr.c` / `ccronexpr.h` 覆盖 `library/ccronexpr/`，并确认
  `CMakeLists.txt` 仍编译该文件、仍带 `CRON_USE_LOCAL_TIME`。
