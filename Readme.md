# AIRC_esp32c3

ESP32-C3 WiFi/BLE 接入模组固件（京东 XIOT 云平台）。

## 文档

- [二次开发手册](doc/User.md) — 环境搭建、构建烧录、分区表、GPIO 分配
- [代码架构说明](doc/ARCHITECTURE.md) — 模块职责、启动流程、关键数据流
- [二次开发指南](doc/Development.md) — 常见开发任务的代码位置与步骤

## 快速开始

```bash
git submodule update --init --recursive
idf.py build
idf.py -p COMx flash monitor
```

要求 ESP-IDF v5.2.x，详见 [二次开发手册](doc/User.md)。
