# esp-adf-master-udp-firmware

基于 ESP-ADF / GMF 框架的 UDP 音频固件，运行于 ESP32-S3 Korvo 2.3 开发板。

## 开发环境

- ESP-IDF v5.5.x
- 目标芯片：ESP32-S3
- 开发板：esp32_s3_korvo_2_3

## 编译与烧录

### 第一步：激活 ESP-IDF 环境

Windows CMD：

```cmd
D:\code\esp-idf\export.bat
```

Windows PowerShell：

```powershell
D:\code\esp-idf\export.ps1
```

Linux / macOS：

```bash
. $HOME/esp/esp-idf/export.sh
```

### 第二步：编译固件

```bash
idf.py build
```

### 第三步：烧录固件

将开发板通过 USB 连接到电脑后执行：

```bash
idf.py flash
```

如需同时查看串口日志：

```bash
idf.py flash monitor
```

## 使用说明

详细的使用说明需配合平台一起使用，请参考文档：
https://joyspace.jd.com/pages/wMM3jGH0gs2V0lOIgM7c