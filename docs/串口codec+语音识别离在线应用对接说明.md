# 串口Codec + 语音识别离在线应用对接说明

版本：V2.6.0

## 1. 概述

本模块实现音频芯片与外部主控MCU之间的串口通信协议（CIAS协议），提供语音识别（KWS唤醒 + VAD录音上传）、音频解码播放、网络配置、OTA升级、HTTP代理请求等功能的对接接口。

典型应用场景：音频芯片负责KWS唤醒、录音编码、音频解码播放；外部主控MCU负责网络通信、AI对话、业务逻辑。两者通过UART + CIAS协议交互。

## 2. 硬件连接

| 参数 | 说明 |
|------|------|
| 接口 | UART（TX/RX双线） |
| 波特率 | 由 `BYLE_UART_CODEC_BAUD` 宏定义，在 `板级配置.json` 中配置 |
| TX引脚 | `BYLE_CODEC_TX_PIN` |
| RX引脚 | `BYLE_CODEC_RX_PIN` |
| 数据位 | 8bit |
| 停止位 | 1bit |
| 校验 | 无 |

## 3. CIAS协议帧格式

所有通信数据均采用CIAS标准帧格式，小端序传输。

### 3.1 帧结构（16字节帧头 + N字节数据）

```
| 字段       | 偏移 | 长度   | 说明                              |
|-----------|------|--------|----------------------------------|
| magic     | 0    | 4字节  | 帧标识头，固定 0x5A5AA5A5          |
|           |      |        | 线上字节序：A5 A5 5A 5A（小端）     |
| checksum  | 4    | 2字节  | 校验和（只校验数据部分）             |
| type      | 6    | 2字节  | 指令类型                           |
| len       | 8    | 2字节  | 数据长度 n                         |
| version   | 10   | 2字节  | 版本信息                           |
| fill_data | 12   | 4字节  | 填充数据（标识数据类型）             |
| data[n]   | 16   | n字节  | 数据负载                           |
```

### 3.2 校验和计算

对数据部分（data[n]）所有字节累加，取低16位：

```c
u16 checksum = 0;
for (int i = 0; i < data_len; i++) {
    checksum += data[i];
}
checksum &= 0xFFFF;
```

### 3.3 填充数据类型（fill_data）

| 值 | 宏定义 | 含义 |
|----|--------|------|
| 0x12345678 | DEF_FILL | 默认/通用 |
| 0x12345677 | SPEAK_FILL | 语音相关 |
| 0x12345666 | INVAILD_SPEAK_FILL | 无效语音 |
| 0x12345699 | MUSIC_START_FILL | 音乐开始 |
| 0x12345688 | MP3_FILL | MP3数据 |
| 0x123456aa | M4A_FILL | M4A数据 |
| 0x123456bb | WAV_FILL | WAV数据 |
| 0x123456ab | REPEAT_FILL | 重复数据 |

## 4. 指令列表

### 4.1 语音数据相关（0x01xx）

| 指令码 | 宏定义 | 方向 | 说明 | 数据 |
|--------|--------|------|------|------|
| 0x0101 | BYLE_CODEC_LOCAL_ASR_RESULT_NOTIFY | 音频→主控 | 本地语音识别结果通知 | 识别结果ID |
| 0x0102 | BYLE_CODEC_WAKE_UP | 音频→主控 | KWS唤醒通知 | 无 |
| 0x0103 | BYLE_CODEC_VAD_END | 双向 | VAD结束 | 无 |
| 0x0104 | BYLE_CODEC_SKIP_INVAILD_SPEAK | 主控→音频 | 跳过无效语音 | 无 |
| 0x0105 | BYLE_CODEC_PCM_MIDDLE | 音频→主控 | PCM音频数据包 | PCM数据 |
| 0x0106 | BYLE_CODEC_PCM_FINISH | 音频→主控 | PCM数据发送完毕 | 无 |
| 0x0107 | BYLE_CODEC_PCM_IDLE | 主控→音频 | PCM空闲 | 无 |
| 0x0108 | BYLE_CODEC_VAD_START | 音频→主控 | VAD开始 | 无 |
| 0x0109 | BYLE_CODEC_EXIT_WAKE_UP | 主控→音频 | 退出唤醒 | 无 |
| 0x010A | BYLE_CODEC_SET_VAD_SENSITIVITY | 主控→音频 | 设置VAD灵敏度 | 1字节灵敏度值(s8) |
| 0x010B | BYLE_CODEC_VAD_START_BY_KEY | 主控→音频 | 按键触发VAD开始 | 无 |
| 0x010C | BYLE_CODEC_VAD_END_BY_KEY | 主控→音频 | 按键触发VAD结束 | 无 |
| 0x010D | BYLE_CODEC_SET_AUDIO_EXIT_WAKE_UP | 主控→音频 | 设置音频退出唤醒 | 1字节 |
| 0x010E | BYLE_CODEC_PCM_DENOISE_ENABLE | 主控→音频 | 启用降噪上传 | 1字节(0/1) |
| 0x010F | BYLE_CODEC_SET_VAD_FILTER_FRAME | 主控→音频 | 过滤VAD帧 | 1字节 |
| 0x0110 | BYLE_CODEC_SET_VAD_SENSITIVITY_ACITVE_LENTH | 主控→音频 | VAD灵敏度激活长度 | 1字节 |
| 0x0111 | BYLE_CODEC_SET_VAD_START_MAX_TIMEOUT | 主控→音频 | VAD最大超时 | 1字节(秒) |
| 0x0112 | BYLE_CODEC_SET_PLAY_VOICE_ID | 主控→音频 | 播放离线提示音 | 2字节ID(小端) + 1字节打断标志 |
| 0x0113 | BYLE_CODEC_SET_WAKE_UP_CONTINUE_TIME | 主控→音频 | 唤醒持续时间 | 1字节(秒) |
| 0x0114 | BYLE_CODEC_SET_ENTER_WAKE_UP | 主控→音频 | 指令进入唤醒 | 1字节 |
| 0x0115 | BYLE_CODEC_SET_INTERACTION_NULTI_ROUND_ENABLE | 主控→音频 | 单轮/多轮对话 | 1字节(0/1) |
| 0x0116 | BYLE_CODEC_UPLOAD_PLAY_FULL_DUPLEX_EANBLE | 主控→音频 | 全双工使能 | 1字节(0/1) |
| 0x0117 | BYLE_CODEC_SET_AUDIO_VOLUME | 主控→音频 | 设置音量 | 1字节(0~100) |
| 0x0118 | BYLE_CODEC_SET_AUDIO_COMPRESS_TYPE | 主控→音频 | 音频压缩类型 | 1字节 |
| 0x0119 | BYLE_CODEC_SET_VOLUME_MUTE_STATE | 主控→音频 | 静音控制 | 1字节(0=取消静音, 1=静音) |
| 0x011A | BYLE_CODEC_SET_AUDIO_START_RECORD | 主控→音频 | 开始录音 | 无 |
| 0x011B | BYLE_CODEC_SET_AUDIO_STOP_RECORD | 主控→音频 | 停止录音 | 无 |
| 0x011C | BYLE_CODEC_SET_CLOUD_ANS_TIMEOUT_EXIT | 主控→音频 | 云端应答超时退出 | 无 |

### 4.2 网络播放相关（0x02xx）

| 指令码 | 宏定义 | 方向 | 说明 | 数据 |
|--------|--------|------|------|------|
| 0x0201 | BYLE_CODEC_NET_PLAY_START_CODEC | 主控→音频 | 开始播放 | 无 |
| 0x0202 | BYLE_CODEC_NET_PLAY_PAUSE | 主控→音频 | 暂停播放 | 无 |
| 0x0203 | BYLE_CODEC_NET_PLAY_RESUME | 主控→音频 | 恢复播放 | 无 |
| 0x0204 | BYLE_CODEC_NET_PLAY_STOP | 主控→音频 | 停止播放 | 无 |
| 0x0205 | BYLE_CODEC_NET_PLAY_RESTART | 主控→音频 | 重新播放 | 无 |
| 0x0206 | BYLE_CODEC_NET_PLAY_NEXT | 主控→音频 | 播放下一首 | 无 |
| 0x0207 | BYLE_CODEC_NET_PLAY_LOCAL_TTS | 主控→音频 | 播放本地TTS | 无 |
| 0x0208 | BYLE_CODEC_NET_PLAY_END | 主控→音频 | 播放结束 | 无 |
| 0x0209 | BYLE_CODEC_NET_PLAY_RECONECT_URL | 主控→音频 | 重新连接URL | 无 |
| 0x020a | BYLE_CODEC_PLAY_DATA_GET | 音频→主控 | 请求播放数据（带重试） | 4字节请求长度 |
| 0x020b | BYLE_CODEC_PLAY_DATA_RECV | 主控→音频 | 下发播放数据 | 音频数据 |
| 0x020c | BYLE_CODEC_PLAY_DATA_END | 主控→音频 | 播放数据结束 | 无 |
| 0x020d | BYLE_CODEC_PLAY_TTS_END | 音频→主控 | TTS播放完毕 | 无 |
| 0x020e | BYLE_CODEC_PLAY_EMPTY | 双向 | 空播放命令 | 无 |
| 0x020f | BYLE_CODEC_PLAY_NEXT | 音频→主控 | 主动播放下一首 | 无 |
| 0x0210 | BYLE_CODEC_PLAYING_TTS | 音频→主控 | 正在播放TTS | 无 |
| 0x0211 | BYLE_CODEC_PLAY_RESUME_ERRO | 音频→主控 | 恢复播放错误 | 无 |
| 0x0212 | BYLE_CODEC_PLAY_LAST | 音频→主控 | 播放上一首 | 无 |
| 0x0213 | BYLE_CODEC_PLAY_AUDIO_SIZE | 主控→音频 | 音频数据总大小 | 无 |
| 0x0214 | BYLE_CODEC_PLAY_AUDIO_TYPE | 主控→音频 | 音频数据类型 | 无 |
| 0x0215 | BYLE_CODEC_SET_AUDIO_PLAY_MODE | 主控→音频 | 设置音频播放模式 | 1字节 |
| 0x0216 | BYLE_CODEC_VAD_START_STOP_PLAY | 主控→音频 | VAD开始时停止播放 | 1字节 |

### 4.3 物联网/音量控制（0x03xx）

| 指令码 | 宏定义 | 方向 | 说明 |
|--------|--------|------|------|
| 0x0301 | BYLE_CODEC_QCLOUD_IOT_CMD | 双向 | 物联网透传命令 |
| 0x0302 | BYLE_CODEC_NET_VOLUME | 主控→音频 | 网络音量 |
| 0x0303 | BYLE_CODEC_LOCAL_VOLUME | 主控→音频 | 本地音量 |
| 0x0304 | BYLE_CODEC_VOLUME_INC | 主控→音频 | 音量+ |
| 0x0305 | BYLE_CODEC_VOLUME_DEC | 主控→音频 | 音量- |
| 0x0306 | BYLE_CODEC_VOLUME_MAX | 主控→音频 | 最大音量 |
| 0x0307 | BYLE_CODEC_VOLUME_MINI | 主控→音频 | 最小音量 |

### 4.4 网络配置（0x04xx）

| 指令码 | 宏定义 | 方向 | 说明 | 数据 |
|--------|--------|------|------|------|
| 0x0401 | BYLE_CODEC_ENTER_NET_CONFIG | 音频→主控 | 进入配网 | 无 |
| 0x0402 | BYLE_CODEC_NET_CONFIGING | 双向 | 配网中 | 无 |
| 0x0403 | BYLE_CODEC_EXIT_NET_CONFIG | 双向 | 退出配网 | 无 |
| 0x0404 | BYLE_CODEC_INIT_SMARTCONFIG | 主控→音频 | 初始化SmartConfig | 无 |
| 0x0405 | BYLE_CODEC_WIFI_DISCONNECTED | 主控→音频 | WiFi断开 | 2字节语音ID + 1字节打断标志(可选) |
| 0x0406 | BYLE_CODEC_WIFI_CONNECTED | 主控→音频 | WiFi已连接 | 2字节语音ID + 1字节打断标志(可选) |
| 0x0407 | BYLE_CODEC_GET_PROFILE | 双向 | 获取配置文件 | 无 |
| 0x0408 | BYLE_CODEC_NEED_PROFILE | 双向 | 需要配置文件 | 无 |
| 0x0409 | BYLE_CODEC_CLOUD_CONNECTED | 主控→音频 | 云端已连接 | 2字节语音ID + 1字节打断标志(可选) |
| 0x040a | BYLE_CODEC_CLOUD_DISCONNECTED | 主控→音频 | 云端断开 | 2字节语音ID + 1字节打断标志(可选) |
| 0x040b | BYLE_CODEC_NET_CONFIG_SUCESS | 主控→音频 | 配网成功 | 2字节语音ID + 1字节打断标志(可选) |
| 0x040c | BYLE_CODEC_NET_CONFIG_FALI | 主控→音频 | 配网失败 | 2字节语音ID + 1字节打断标志(可选) |
| 0x040d | BYLE_CODEC_NET_CONFIG_CLEAN | 主控→音频 | 清除配网 | 无 |

### 4.5 OTA升级（0x05xx）

| 指令码 | 宏定义 | 方向 | 说明 | 数据 |
|--------|--------|------|------|------|
| 0x0501 | BYLE_CODEC_CIAS_OTA_START | 主控→音频 | 开始OTA | 4字节文件大小(小端) |
| 0x0501 | BYLE_CODEC_CIAS_OTA_START | 音频→主控 | OTA就绪确认 | 无 |
| 0x0502 | BYLE_CODEC_CIAS_OTA_DATA | 主控→音频 | OTA数据包 | 4字节seq(小端) + 固件数据 |
| 0x0512 | BYLE_CODEC_CIAS_GET_OTA_DATA | 音频→主控 | 请求OTA数据 | 无 |
| 0x0513 | BYLE_CODEC_CIAS_OTA_CHECK_SUM_ERROR | 音频→主控 | 校验和错误 | 无 |
| 0x0514 | BYLE_CODEC_CIAS_OTA_DATA_OK | 音频→主控 | 数据确认 | 4字节确认seq(小端) |
| 0x0515 | BYLE_CODEC_CIAS_OTA_DATA_FINISH | 主控→音频 | 数据发送完毕 | 无 |
| 0x0503 | BYLE_CODEC_CIAS_OTA_SUCESS | 音频→主控 | OTA成功 | 无 |
| 0x050F | BYLE_CODEC_CIAS_OTA_FAIL | 音频→主控 | OTA失败 | 无 |

#### 工厂测试（0x0504~0x050e）

| 指令码 | 宏定义 | 方向 | 说明 |
|--------|--------|------|------|
| 0x0504 | BYLE_CODEC_CIAS_FACTORY_START | 主控→音频 | 工厂测试开始 |
| 0x0505 | BYLE_CODEC_CIAS_FACTORY_OK | 音频→主控 | 工厂测试通过 |
| 0x0506 | BYLE_CODEC_CIAS_FACTORY_FAIL | 音频→主控 | 工厂测试失败 |
| 0x0507 | BYLE_CODEC_CIAS_FACTORY_SELF_TEST_START | 主控→音频 | 自检测试开始 |
| 0x0508 | BYLE_CODEC_CIAS_IR_DATA | 主控→音频 | 红外数据发送 |
| 0x0509 | BYLE_CODEC_CIAS_IR_LOADING_DATA | 音频→主控 | 红外数据加载中 |
| 0x050a | BYLE_CODEC_CIAS_IR_LOAD_DATA_OVER | 音频→主控 | 红外数据加载完成 |
| 0x050b | BYLE_CODEC_CIAS_IR_LOAD_DATA_START | 主控→音频 | 红外数据加载开始 |
| 0x050c | BYLE_CODEC_CIAS_FACTORY_TEST_ENG_THR_SET | 主控→音频 | 能量阈值设置 |
| 0x050d | BYLE_CODEC_CIAS_FACTORY_TEST_ENG_GET | 音频→主控 | 能量获取 |
| 0x050e | BYLE_CODEC_CIAS_FACTORY_TEST_REAL_VAL_GET | 音频→主控 | 实际值获取 |

### 4.6 系统状态（0x06xx）

| 指令码 | 宏定义 | 方向 | 说明 |
|--------|--------|------|------|
| 0x0601 | BYLE_CODEC_CIAS_AUDIO_SYS_READY | 音频→主控 | 音频系统就绪 |
| 0x0602 | BYLE_CODEC_CIAS_AUDIO_SYS_ERR | 音频→主控 | 音频系统错误 |
| 0x0603 | BYLE_CODEC_CIAS_AUDIO_RST | 主控→音频 | 复位音频芯片 |

### 4.7 自学习唤醒词（0x07xx）

| 指令码 | 宏定义 | 方向 | 说明 |
|--------|--------|------|------|
| 0x0701 | BYLE_CODEC_CWSL_UART_REGISTRATION_WAKE | 主控→音频 | 进入唤醒词学习 |
| 0x0702 | BYLE_CODEC_CWSL_UART_REGISTRATION_WAKE_ING | 音频→主控 | 学习中 |
| 0x0703 | BYLE_CODEC_CWSL_UART_REGISTRATION_WAKE_END_SUCCESSFUL | 音频→主控 | 学习成功 |
| 0x0704 | BYLE_CODEC_CWSL_UART_REGISTRATION_WAKE_END_FAILED | 音频→主控 | 学习失败 |
| 0x0705 | BYLE_CODEC_CWSL_UART_EXIT_REGISTRATION | 主控→音频 | 退出学习 |
| 0x0706 | BYLE_CODEC_CWSL_UART_DELETE_WAKE | 主控→音频 | 删除唤醒词 |

### 4.8 HTTP代理（0x08xx）

通过串口代理HTTP请求，音频芯片可通过主控MCU的网络能力执行HTTP/HTTPS请求。

| 指令码 | 宏定义 | 方向 | 说明 | 数据 |
|--------|--------|------|------|------|
| 0x0801 | BYLE_CODEC_CIAS_HTTPS_AT_PAGE | 音频→主控 | 发送AT指令（HTTP请求） | 4字节seq(小端) + AT命令字符串 |
| 0x0802 | BYLE_CODEC_CIAS_HTTPS_AT_RET_PAGE | 主控→音频 | AT指令响应 | 4字节seq(小端) + 响应数据 |

#### HTTP代理分帧机制

当AT命令/响应超过单帧最大载荷（1020字节）时，使用 `fill_data` 字段标识分帧类型：

| fill_data值 | 宏定义 | 含义 |
|-------------|--------|------|
| 0x00000000 | UART_HTTP_FRAME_SINGLE | 单帧（完整数据） |
| 0x00000001 | UART_HTTP_FRAME_FIRST | 首帧 |
| 0x00000002 | UART_HTTP_FRAME_MIDDLE | 中间帧 |
| 0x00000003 | UART_HTTP_FRAME_LAST | 末帧 |
| 0xFFFFFFFF | UART_HTTP_FRAME_NACK | 丢帧重传请求 |

每帧数据前4字节为seq序列号（小端，从0递增），接收端按seq校验顺序，seq不匹配时回复NACK帧要求重传。

#### 支持的AT命令

| AT命令 | 说明 |
|--------|------|
| AT+MHTTPCREATE | 创建HTTP会话 |
| AT+MHTTPCFG | 配置请求头 |
| AT+MHTTPCONTENT | 设置请求体（POST/PUT） |
| AT+MHTTPREQUEST | 发起HTTP请求 |
| AT+MHTTPDEL | 删除HTTP会话 |
| AT+MHTTPTERM | 终止HTTP请求 |
| AT+MHTTPREAD | 读取HTTP响应 |

#### 支持的HTTP方法

| 值 | 方法 |
|----|------|
| 1 | GET |
| 2 | POST |
| 3 | PUT |
| 4 | DELETE |
| 5 | HEAD |

## 5. 典型交互流程

### 5.1 语音识别流程

```
音频芯片                          主控MCU
   |                                |
   |--- 0x0102 WAKE_UP ----------->|  KWS检测到唤醒词
   |--- 0x0108 VAD_START --------->|  开始录音（8秒自动超时）
   |--- 0x0105 PCM_MIDDLE ------->|  上传PCM音频数据(多包)
   |--- 0x0105 PCM_MIDDLE ------->|
   |    ...                         |
   |--- 0x0106 PCM_FINISH ------->|  录音结束
   |--- 0x0103 VAD_END ---------->|  VAD结束
   |                                |
   |<-- 0x0201 NET_PLAY_START -----|  主控准备下发TTS
   |--- 0x020a PLAY_DATA_GET ---->|  请求音频数据（带重试100ms×10次）
   |<-- 0x020b PLAY_DATA_RECV ----|  下发音频数据(多包)
   |<-- 0x020b PLAY_DATA_RECV ----|
   |<-- 0x020c PLAY_DATA_END -----|  数据下发完毕
   |--- 0x020d PLAY_TTS_END ----->|  播放完毕通知
```

### 5.2 音频播放流程（拉取模式）

音频芯片收到 `NET_PLAY_START_CODEC` 后，主动通过 `PLAY_DATA_GET` 拉取数据，支持带重试机制（100ms间隔，最多10次重试），收到 `PLAY_DATA_RECV` 或 `PLAY_DATA_END` 后停止重试。

解码缓冲区为40KB，当缓冲区累积超过1KB时自动启动解码器。

```
音频芯片                          主控MCU
   |                                |
   |<-- 0x0201 NET_PLAY_START -----|  通知开始播放
   |--- 0x020a PLAY_DATA_GET ---->|  请求数据(带重试)
   |<-- 0x020b PLAY_DATA_RECV ----|  返回音频数据
   |--- 0x020a PLAY_DATA_GET ---->|  继续请求
   |<-- 0x020b PLAY_DATA_RECV ----|
   |    ...                         |
   |<-- 0x020c PLAY_DATA_END -----|  数据全部下发完毕
   |--- 0x020d PLAY_TTS_END ----->|  解码播放完毕
```

### 5.3 串口OTA升级流程

OTA引擎采用被动升级模式（Passive OTA），支持UART/BLE/网络三种传输方式，通过 `PASSIVE_OTA_TRANSPORT` 宏配置（默认UART）。采用Dual Bank方式升级，接收数据写入备份分区，校验通过后切换启动分区并重启。

仅OTA数据包（0x0502）校验checksum，其他指令不校验。

```
主控MCU                           音频芯片
   |                                |
   |--- 0x0501 OTA_START --------->|  发送文件大小(4字节小端)
   |<-- 0x0501 OTA_START ----------|  回复确认，准备就绪
   |                                |
   |--- 0x0502 OTA_DATA --------->|  seq=0 + 固件数据
   |<-- 0x0514 OTA_DATA_OK -------|  确认seq=0
   |--- 0x0502 OTA_DATA --------->|  seq=1 + 固件数据
   |<-- 0x0514 OTA_DATA_OK -------|  确认seq=1
   |    ...                         |
   |  (若校验失败)                   |
   |<-- 0x0513 CHECK_SUM_ERROR ---|  校验和错误，需重传
   |--- 0x0502 OTA_DATA --------->|  重传当前包
   |    ...                         |
   |--- 0x0515 OTA_DATA_FINISH -->|  全部数据发送完毕
   |                                |  (内部校验+写boot info)
   |<-- 0x0503 OTA_SUCESS --------|  升级成功，重启
   |  或                            |
   |<-- 0x050F OTA_FAIL -----------|  升级失败
```

OTA数据包格式：
- data[0:3] = seq序列号（小端，从0递增）
- data[4:] = 固件数据

### 5.4 HTTP代理请求流程

音频芯片通过串口发送AT命令，由主控MCU代理执行HTTP请求。支持流式（大文件下载回调）和非流式（缓存全部响应后返回）两种模式。

```
音频芯片                          主控MCU
   |                                |
   |--- 0x0801 HTTPCREATE ------->|  创建HTTP会话 (AT+MHTTPCREATE)
   |<-- 0x0802 +MHTTPCREATE:id --|  返回会话ID
   |                                |
   |--- 0x0801 HTTPCFG ---------->|  设置请求头 (AT+MHTTPCFG, 可选)
   |<-- 0x0802 OK ----------------|  确认
   |                                |
   |--- 0x0801 HTTPCONTENT ------>|  设置请求体 (AT+MHTTPCONTENT, POST/PUT)
   |<-- 0x0802 OK ----------------|  确认
   |                                |
   |--- 0x0801 HTTPREQUEST ------>|  发起请求 (AT+MHTTPREQUEST)
   |<-- 0x0802 +MHTTPURC:header --|  HTTP状态码
   |<-- 0x0802 +MHTTPURC:content -|  响应数据 (可多包)
   |<-- 0x0802 +MHTTPURC:content -|  最后一包 (is_last=1)
   |                                |
   |--- 0x0801 HTTPDEL ---------->|  删除HTTP会话 (AT+MHTTPDEL)
```

## 6. 软件架构

### 6.1 任务模型

```
byle_codec_init()
    ├── uart_dev_open()          打开UART设备
    ├── task: "net_rx"           接收任务 (byle_codec_rx_task)
    │       └── byle_codec_service()  协议解析状态机
    │               └── cias_command_handler()  指令分发
    │                       └── uart_http_recv_handler()  HTTP响应处理
    └── task: "net_tx"           发送任务 (byle_codec_tx_task)
            └── byle_uart_codec_dev_tx()  DMA发送
```

### 6.2 缓冲区配置

| 缓冲区 | 大小 | 用途 |
|--------|------|------|
| UART RX DMA | 2048 | UART硬件接收 |
| RX Circular Buffer | 20480 (2048×10) | 接收环形缓冲 |
| TX Circular Buffer | 20480 (2048×5×2) | 发送环形缓冲 |
| 解码缓冲区 | 40KB | 音频解码数据缓存 |
| CIAS帧缓冲 | 1040 | 单帧接收缓冲(帧头+数据) |
| TX帧长度 | 125 | 单次DMA发送最大长度 |
| HTTP AT缓冲 | 1024 | HTTP AT命令/响应缓冲 |

### 6.3 协议解析状态机

```
State 0: 等待Magic头 (逐字节匹配 A5 A5 5A 5A，滑动窗口查找)
    ↓ Magic匹配
State 1: 接收帧头剩余12字节 (逐字节)
    ↓ 帧头完整
    ├── len=0 → 直接处理指令 → 回到 State 0
    └── len>0 → 进入 State 2
State 2: 批量接收数据部分 (len字节，等待cbuf数据就绪)
    ↓ 数据接收完毕 → 校验(仅OTA指令) → cias_command_handler()
    ↓ 回到 State 0
```

状态机支持滑动窗口搜索Magic头：当4字节不匹配时，从缓冲区中搜索可能的新起始位置（0xA5字节），避免因数据错位导致的同步丢失。

## 7. API接口

### 7.1 初始化

```c
void byle_codec_init(void);
```
初始化串口设备、创建收发任务和缓冲区。系统启动时调用一次。初始化完成后发送 `BYLE_CODEC_CIAS_FACTORY_TEST_ENG_THR_SET` 指令上报版本信息。

### 7.2 发送消息

```c
void cias_message_send_interface(unsigned short cmd, cias_fill_type_t type, int len, unsigned char *buf);
```
发送一帧CIAS协议数据。自动构造帧头、计算校验和。

参数：
- `cmd`: 指令类型
- `type`: 填充数据类型（通常用 DEF_FILL）
- `len`: 数据长度（0表示无数据）
- `buf`: 数据指针（len=0时传NULL）

### 7.3 带重试的发送

```c
void cias_message_send_rsp_interface(unsigned short cmd, cias_fill_type_t type, int len, unsigned char *buf, cmd_repeat_info *cmd_repeat);
```
发送消息并启动定时重发，直到收到期望的应答指令。

`cmd_repeat_info` 结构体：

```c
typedef struct cmd_repeat_info_t {
    u16 repeat_ms;      // 重试间隔(毫秒)
    u16 repeat_cnt;     // 重试次数
    u16 timer;          // 系统定时器句柄
    u16 rsp_cmd[2];     // 期望的应答指令码(最多2个)
    u16 buf_len;        // 发送缓冲区长度
    void *cmd_buf;      // 发送缓冲区指针
} cmd_repeat_info;
```

### 7.4 指令处理回调

```c
void cias_command_handler(unsigned short cmd, unsigned char *data, unsigned short len);
```
收到完整帧后的指令分发函数。根据cmd进行switch-case处理。用户可在此函数中添加自定义指令处理逻辑。

### 7.5 OTA接口（被动升级引擎）

OTA功能由独立的被动升级引擎实现（`byle_passive_ota.h`），支持UART/BLE/网络三种传输方式。

```c
int  passive_ota_start(u32 file_size, passive_ota_event_cb_t cb);  // 启动OTA
u32  passive_ota_write(u8 *data, u16 len);                         // 写入固件数据
void passive_ota_recv_finish(void);                                // 数据发送完毕
void passive_ota_cleanup(void);                                    // 清理OTA资源
u8   passive_ota_is_running(void);                                 // 查询OTA状态
```

OTA事件回调类型：

```c
typedef enum {
    PASSIVE_OTA_EVT_START_OK,   // 启动成功
    PASSIVE_OTA_EVT_FAIL,       // 失败
    PASSIVE_OTA_EVT_DATA_ACK,   // 数据确认，param=已确认seq
    PASSIVE_OTA_EVT_SUCCESS,    // 升级完成
} passive_ota_event_t;
```

### 7.6 HTTP代理接口

```c
int  uart_http_exec(uart_http_cfg_t *cfg, uart_http_resp_t *resp);  // 执行HTTP请求
void uart_http_abort(void);                                         // 中止HTTP请求
void uart_http_resp_free(uart_http_resp_t *resp);                   // 释放响应内存
```

请求配置结构体：

```c
typedef struct {
    u8          method;       // HTTP方法 (1=GET, 2=POST, 3=PUT, 4=DELETE, 5=HEAD)
    const char *url;          // 请求URL
    const char *headers;      // 自定义请求头（多行用CRLF分隔，可选）
    const u8   *body;         // 请求体数据（POST/PUT时使用，可选）
    u32         body_len;     // 请求体长度
    u32         timeout_ms;   // 超时时间（默认15000ms）
    uart_http_recv_cb recv_cb; // 流式接收回调（NULL=非流式模式）
    void       *cb_priv;      // 回调私有数据
} uart_http_cfg_t;
```

流式接收回调原型：

```c
typedef void (*uart_http_recv_cb)(u8 *data, u32 len, u8 is_last, void *priv);
```

**使用示例 — 流式GET下载：**

```c
static void stream_recv(u8 *data, u32 len, u8 is_last, void *priv) {
    // 处理接收到的数据
    if (is_last) printf("download complete\n");
}

void do_get(void) {
    uart_http_cfg_t cfg = {
        .method = UART_HTTP_METHOD_GET,
        .url = "http://example.com/file.mp3",
        .timeout_ms = 15000,
        .recv_cb = stream_recv,
    };
    uart_http_exec(&cfg, NULL);
}
```

**使用示例 — 非流式POST请求：**

```c
void do_post(void) {
    const char *json = "{\"device\":\"br28\"}";
    uart_http_cfg_t cfg = {
        .method = UART_HTTP_METHOD_POST,
        .url = "http://api.example.com/report",
        .headers = "Content-Type: application/json",
        .body = (const u8 *)json,
        .body_len = strlen(json),
        .timeout_ms = 10000,
    };
    uart_http_resp_t resp = {0};
    if (uart_http_exec(&cfg, &resp) == UART_HTTP_OK) {
        printf("status=%d, body=%s\n", resp.status_code, resp.body);
        uart_http_resp_free(&resp);
    }
}
```

## 8. 编译开关

| 宏定义 | 说明 |
|--------|------|
| BYLE_UART_CODEC_EN | 串口Codec模块总开关 |
| BYLE_CODEC_TX_PIN | 发送引脚（>0启用发送） |
| BYLE_CODEC_RX_PIN | 接收引脚（>0启用接收） |
| BYLE_UART_CODEC_BAUD | 串口波特率 |
| BYLE_UART_CODING_TYPE | 上传音频编码类型 |
| BYLE_UART_DEC_TYPE | 解码播放音频类型 |
| PASSIVE_OTA_TRANSPORT | OTA传输方式（0=UART, 1=BLE, 2=NET） |
| VOLUME_UART_CMD | 启用串口音量设置功能 |

## 9. 源文件说明

| 文件 | 说明 |
|------|------|
| byle_uart_codec.h | 协议定义、帧结构、指令码、函数声明 |
| byle_uart_codec.c | 串口初始化、协议解析、指令处理、音频录放、解码播放 |
| byle_uart_http.h | HTTP代理接口声明、AT命令定义、分帧协议 |
| byle_uart_http.c | 串口HTTP代理实现（AT命令收发、分帧、URL解析、流式/非流式模式） |
| byle_passive_ota.h | 被动OTA升级引擎接口（位于 `byle_ota_app/` 目录） |
| cias_ota_tool.exe | 串口OTA升级PC端工具（Windows可执行文件） |
| cias_ota_tool_gui.py | 串口OTA升级PC端工具（Python GUI版本） |

## 10. OTA PC端工具

提供两种PC端OTA工具：

- **cias_ota_tool.exe**：Windows独立可执行文件，无需安装Python环境
- **cias_ota_tool_gui.py**：Python GUI脚本，需要Python环境运行

使用方式：选择串口、波特率和固件文件，点击开始即可通过CIAS协议进行固件升级。
