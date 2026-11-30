# 就近唤醒（UDP 组播仲裁 + RMS 阈值）

> [English](en/prox-wakeup.md) | 简体中文

多台同款音箱放在同一房间时，用户喊一次唤醒词，理想结果是**只有离得最近的一台应答**。`main/prox_wakeup/` 就是这套“就近唤醒”实现：设备被唤醒后把本机麦克风响度（RMS）与优先级通过 **UDP 组播**广播出去，在 300 ms 仲裁窗口内收集邻居的广播，比较后决定自己是否真正进入对话。本文说明仲裁原理、组播协议、RMS 计算与厂商差异、编译现状与调试方法。

---

## 一、概述

就近唤醒分两层：

| 层 | 模块 | 职责 |
|----|------|------|
| 响度测量 | `mic/prox_wakeup_mic.c` | 每帧计算两路麦克风 RMS，做 16 帧缓存 + 取前 8 帧均值，再按厂商参数线性拟合 |
| 仲裁通信 | `udp/prox_wakeup_udp.c` | 组播发送本机 `(rms, priority)`，接收邻居广播，300 ms 后比较决定是否本地唤醒 |
| 参数选择 | `rms_config/rms_config.c` | 按厂商 Kconfig 选择默认 RMS 拟合参数与“就近唤醒默认开关” |
| BLE 方案 | `ble/*` | 早期基于 BLE 广播的同类方案，**未参与编译**（见 2.1） |

触发条件（`main/audio/audio.c`）：AFE 上报 `ESP_GMF_AFE_EVT_WAKEUP_START`，且 `voice_wakeup_get()` 与 `voice_wakeup_nearby_get()` 都为真、Wi-Fi 已连接时，才走就近唤醒流程；否则直接进入对话。

仲裁规则一句话：**RMS 大者胜；RMS 相同则 priority 大者胜；两者都相同则本地胜**。因此正常情况下同一时刻只有一台设备进入对话。

---

## 二、目录结构与数据结构

```text
main/prox_wakeup/
├── udp/
│   ├── prox_wakeup_udp.c      # 组播收发、仲裁窗口、设备表维护
│   ├── prox_wakeup_udp.h      # 组播地址/端口、窗口宏、4 个公开函数
│   ├── prox_wakeup_udp_dev.c  # 邻居设备单链表（LL_* 宏 + 互斥量）
│   └── prox_wakeup_udp_dev.h  # prox_wakeup_udp_dev_t 与链表 API
├── mic/
│   ├── prox_wakeup_mic.c      # RMS 计算、缓存、拟合、KV 读写
│   └── prox_wakeup_mic.h      # 5 个公开函数、GET_FLOAT 宏
├── rms_config/
│   ├── rms_config.c           # 按厂商宏给出默认参数
│   └── rms_config.h           # prox_wakeup_rms_params 与 2 个函数
└── ble/                       # 未编译（见下）
```

### 2.1 BLE 目录的编译状态

`main/CMakeLists.txt` 的 `SRCS` 只列出：

```cmake
"prox_wakeup/udp/prox_wakeup_udp.c"
"prox_wakeup/udp/prox_wakeup_udp_dev.c"
"prox_wakeup/mic/prox_wakeup_mic.c"
"prox_wakeup/rms_config/rms_config.c"
```

`prox_wakeup/ble/` 下的 4 个文件**不在任何 CMakeLists 中**，也不被其他源文件包含，因此**不参与编译、不占固件空间**。此外 `prox_wakeup_ble.c` 第 111 行引用了 UDP 模块内部的 `static` 变量 `s_prox_udp_params.del_timer`，直接加入构建会因未声明而编译失败——若将来启用 BLE 方案，需要先重构这段耦合。BLE 方案的窗口宏也与 UDP 不同（`PROX_WAKEUP_DET_WINDOW_MS` 为 1000，UDP 为 300），且比较的是音量而非 RMS。

### 2.2 邻居设备表

```c
typedef struct prox_wakeup_udp_dev {
    struct prox_wakeup_udp_dev *next;
    char *ip_addr;
    uint8_t priority;
    int32_t rms;
} prox_wakeup_udp_dev_t;
```

- 单链表头为 `prox_udp_dev_list`，由 `dev_mutex`（`joyinside_mutex_create()`）保护。
- 以 **IP 字符串**为键：`find_prox_dev()` 用 `strcmp` 查找，存在则只更新 `priority`/`rms`，不存在才 `malloc` 新节点并复制 IP。
- 删除用 `LL_DELETE` + 释放 `ip_addr` 与节点；`del_all()` 清空整表，`get_cnt()` 用 `LL_COUNT` 统计（用于决定窗口是否“扣减”，当前扣减量为 0，见 6.1）。

### 2.3 全局状态

`prox_wakeup_udp.c` 内一个 `static` 结构体保存运行状态：

```c
static struct {
    bool wakeup_udp_inited;
    int send_fd;
    int recv_fd;
    bool det_timer_started;
    uint8_t local_priority;
    float local_rms;
    uint8_t my_priority_to_compare;
    int32_t my_rms_to_compare;
    joyinside_timer_t *det_timer;
    joyinside_timer_t *del_timer;
    det_result_cb_t cb;
} s_prox_udp_params;
```

`my_priority_to_compare` / `my_rms_to_compare` 在发送组播时由 `get_nge_data()` 从 `local_*` 拷贝并缓存，仲裁时与缓存值比较，保证“本机发送的值”与“本机比较的值”一致。

### 2.4 RMS 参数

```c
enum {
    RMS_FUNC_TYPE_LINEAR = 1,     //直线
    RMS_FUNC_TYPE_PARABOLIC = 2,  //抛物线
};

typedef struct {
    uint8_t fcun_type;
    int32_t param1;
    int32_t param2;
    int32_t param3;
} prox_wakeup_rms_params;

extern prox_wakeup_rms_params rms_params_used;
```

`param1`/`param2` 是定点整数，使用时分别除以 `1.0` 与 `100.0`；`fcun_type == RMS_FUNC_TYPE_PARABOLIC` 的分支目前直接返回 `INVALID_RMS`（0）。

### 2.5 组播报文格式

发送（`send_nge_msg()`，共 6 字节）：

| 偏移 | 长度 | 内容 |
|------|------|------|
| 0 | 1 | 消息类型 `NGE_MSG_ID`（`0x10`） |
| 1 | 1 | `local_priority`（优先级分） |
| 2 | 4 | `(int32_t)local_rms`，**大端序**（`put_be32_int()`） |

接收端按同样布局解析：`udp_recv_db()` 先取 `data[0]` 为类型，余下 5 字节交给 `parse_nge_msg()`；只有长度**恰好等于 5** 才处理（`NEG_MSG_DATA_LEN`），否则丢弃。`get_be32_int()` 负责大端还原。

---

## 三、初始化顺序

`prox_wakeup_udp_init()` 在 **Wi-Fi 连接流程**中调用（`main/main.c` 的 `wifi_connect_start()`，紧接 `wifi_manager_init()`、`joyinside_cloud_init(NULL, NULL)`、`joyinside_iot_cloud_init()` 之后）。函数内部顺序：

1. 若 `wakeup_udp_inited` 已为真，直接返回 0（幂等）；
2. `udp_sender_init()`：建 `SOCK_DGRAM`，设 `IP_MULTICAST_TTL = 1`、`IP_MULTICAST_IF = INADDR_ANY`；`udp_receiver_init()`：绑定 `INADDR_ANY:10086` 并 `IP_ADD_MEMBERSHIP` 加入 `239.0.0.100`；
3. 创建两个 `joyinside_timer_t`：`"wake_det"`（仲裁窗口）与 `"del_dev"`（设备表老化）；
4. `prox_wakeup_mic_init()`：读 KV 参数、初始化两个 RMS 缓存、创建互斥量；`prox_wakeup_udp_dev_init()`：创建设备表互斥量；
5. `xTaskCreatePinnedToCoreWithCaps(udp_task, "udp", 16 * 1024, NULL, 1, NULL, 1, MALLOC_CAP_SPIRAM)`：16 KB 栈、优先级 1、固定 **Core 1**、栈在 PSRAM；
6. 置 `wakeup_udp_inited = true`。

`udp_task()` 是阻塞式收包循环：`while (wakeup_udp_inited) udp_receiver_recv(recv_fd, rx_buf, sizeof(rx_buf));`，`rx_buf` 仅 32 字节（`UDP_RX_BUF_SIZE`），收到即解析并更新设备表。

就近唤醒的**默认开关**在 `read_init_info()` 阶段决定：先取 `rms_config_get_init_enable_state()`（厂商默认），再 `get_info_by_key(JOYINSIDE_KV_NEAEBY_WAKEUP, ...)` 用 KV 覆盖。云端可通过属性 `SRV_JOYINSIDE_PROP_NEARBY_WAKEUP_ID` 调用 `voice_wakeup_nearby_set()` 修改，并写回 KV。

---

## 四、公开 API

### 4.1 `prox_wakeup_udp.h`

| 函数 | 说明 | 返回值 |
|------|------|--------|
| `int prox_wakeup_udp_init(void)` | 初始化组播收发、定时器、麦克风统计与收包任务 | `0` 成功，`-1` 失败 |
| `int prox_wakeup_udp_deinit(void)` | 关闭 socket、释放定时器与设备表 | `0` 成功 |
| `void prox_wakeup_udp_set_local_rms(int dev_type, bool net_avai, float rms)` | 计算并缓存本机优先级与 RMS | 无 |
| `int prox_wakeup_udp_start_det_window(det_result_cb_t cb)` | 启动仲裁窗口并发送本机广播 | `0` 成功；`-1` 窗口进行中或启动/发送失败 |

```c
#define MULTICAST_GROUP_IP  "239.0.0.100"
#define MULTICAST_PORT      10086
#define PROX_WAKEUP_DET_WINDOW_MS (300)

typedef void (*det_result_cb_t)(bool need_wakeup);

enum {
    PROX_DEV_TYPE_S3_MODULE,
    PROX_DEV_TYPE_P2,
    PROX_DEV_TYPE_P5,
    PROX_DEV_TYPE_OTHERS,
};
```

回调参数 `need_wakeup == true` 表示本机是“最近/最高优先”设备，应当进入对话。

### 4.2 `prox_wakeup_udp_dev.h`

| 函数 | 说明 |
|------|------|
| `prox_wakeup_udp_dev_t *prox_wakeup_udp_dev_add(const char *ip_addr, uint8_t priority, int32_t rms)` | 新增或更新一个邻居（按 IP 去重） |
| `void prox_wakeup_udp_dev_foreach(void (*func)(prox_wakeup_udp_dev_t *dev, void *arg), void *arg)` | 持锁遍历设备表 |
| `void prox_wakeup_udp_dev_del_all(void)` | 清空设备表 |
| `int prox_wakeup_udp_dev_get_cnt(void)` | 设备数量 |
| `int prox_wakeup_udp_dev_init(void)` | 创建互斥量 |
| `int prox_wakeup_udp_dev_deinit(void)` | 清空并销毁互斥量 |

### 4.3 `prox_wakeup_mic.h`

| 函数 | 说明 |
|------|------|
| `int prox_wakeup_mic_init(void)` | 读 KV 参数、清缓存、建互斥量 |
| `int prox_wakeup_mic_deinit(void)` | 销毁互斥量 |
| `void prox_wakeup_mic_update_rms(const int16_t *comb_mic_pcm, int samples, uint8_t chn_cnt)` | 每帧 PCM 更新两路 RMS（线程安全） |
| `float prox_wakeup_mic_get_fixed_rms(void)` | 取当前“稳定 RMS”用于仲裁 |
| `void prox_wakeup_mic_set_rms_params(const prox_wakeup_rms_params *params)` | 运行时改参数并持久化 |

```c
#define GET_FLOAT(n) (float)(n / 100.0f)
```

### 4.4 `rms_config.h`

| 函数 | 说明 |
|------|------|
| `bool rms_config_get_init_enable_state(void)` | 该厂商是否默认开启就近唤醒 |
| `void rms_config_printf_vendor(void)` | 打印当前选中的厂商宏名 |

BLE 方案（`prox_wakeup_ble_init()`、`prox_wakeup_ble_start()`、`prox_wakeup_ble_stop()`、`prox_wakeup_ble_set_local_volume()`、`prox_wakeup_ble_start_det_window()`）仅有头文件声明，**未编译、不可调用**。

---

## 五、运行时流程

### 5.1 端到端时序

```mermaid
sequenceDiagram
    participant Audio as audio.c
    participant Mic as prox_wakeup_mic
    participant UDP as prox_wakeup_udp
    participant Net as 局域网组播

    Audio->>Mic: AFE WAKEUP_START → prox_wakeup_mic_get_fixed_rms()
    Audio->>UDP: prox_wakeup_udp_set_local_rms(S3,true,rms)
    Audio->>UDP: prox_wakeup_udp_start_det_window(cb)
    UDP->>Net: 发送 NGE（type=0x10, priority, rms 大端）
    Net->>UDP: 邻居回发 NGE → prox_wakeup_udp_dev_add(ip, priority, rms)
    Note over UDP: 300 ms 仲裁窗口
    UDP->>Audio: 窗口到期 → cb(need_local_need_wakeup())
    Note over Audio: true 则 chat_capture_set + JOYINSIDE_WAKEUP_EVENT<br/>false 则本机静默
```

### 5.2 本机优先级打分

`prox_wakeup_udp_set_local_rms()` 用**设备类型 + 网络可用 + 随机数**合成 8 位优先级：

| 项 | 取值 |
|----|------|
| `PROX_DEV_TYPE_S3_MODULE` | 20（`DEV_TYPE_S3_SCORE`） |
| `PROX_DEV_TYPE_P2` | 30（`DEV_TYPE_P2_SCORE`） |
| `PROX_DEV_TYPE_P5` | 40（`DEV_TYPE_P5_SCORE`） |
| 其他/未知 | 0 |
| 网络可用（`net_avai`） | 40（`NET_AVAI_SCORE`） |
| 随机抖动 | `esp_random() % 10 + 1`，即 1～10 |

因此固件实际传入 `PROX_DEV_TYPE_S3_MODULE, true` 时，优先级落在 **61～70**（20 + 40 + 1～10）；理论上限 90。随机抖动的目的是在同型号、同响度时打散，避免多台同时应答。RMS 同样被缓存：`local_rms = rms`（`float`），发送时 `(int32_t)` 截断为大端整数。

### 5.3 仲裁窗口与比较

`prox_wakeup_udp_start_det_window()`：

1. 若 `det_timer_started` 为真，返回 `-1`（窗口未结束前不重启）；
2. 计算窗口时长：`(dev_cnt > 0) ? (300 - 0) : 300`，即**恒为 300 ms**（`DET_TIME_SUB_MS` 为 0）；
3. 保存回调、`joyinside_timer_start(det_timer, 300)`；
4. 发送一次 NGE 组播并返回发送结果。

窗口到期后 `wakeup_det_timer_cb()`：

```c
s_prox_udp_params.det_timer_started = false;
if (s_prox_udp_params.cb) {
    s_prox_udp_params.cb(need_local_need_wakeup());
}
prox_wakeup_udp_dev_del_all();
start_dev_del_timer(DEV_DEL_TIME_OUT_SHORT_MS);   // 2000 ms
```

比较逻辑在 `get_wakeup_dev()` 中，对每个邻居：

```c
if (my_rms > dev->rms) return;              // 邻居更弱，不计
else if (my_rms < dev->rms) { *count += 1; return; }  // 邻居更强，计数
if (my_priority > dev->priority) return;    // RMS 相同、邻居优先级低
else if (my_priority < dev->priority) { *count += 1; return; }
// 都相同：本地胜
```

`need_local_need_wakeup()` 返回 `count == 0`。**注意 `count` 统计的是“严格强于本机”的邻居**，等于本机的邻居不会抑制本机。

### 5.4 设备表老化

- 每收到一条合法 NGE（长度 5），除更新设备表外都会 `joyinside_timer_reset(del_timer, 3000)`（`DEV_DEL_TIME_OUT_LONG_MS`）；
- 仲裁结束清理设备表后，再启动 2000 ms（`DEV_DEL_TIME_OUT_SHORT_MS`）的延时清理，兜底删除窗口结束后才到达的残留节点；
- 到期回调 `del_timer_cb()` 直接 `prox_wakeup_udp_dev_del_all()`。

---

## 六、配置项

### 6.1 宏与常量

| 宏 | 值 | 位置 | 作用 |
|----|-----|------|------|
| `MULTICAST_GROUP_IP` | `"239.0.0.100"` | `prox_wakeup_udp.h` | 组播组地址 |
| `MULTICAST_PORT` | `10086` | `prox_wakeup_udp.h` | 组播端口（收发同端口） |
| `PROX_WAKEUP_DET_WINDOW_MS` | 300 | `prox_wakeup_udp.h` | 仲裁窗口（毫秒） |
| `PROX_UDP_TTL` | 1 | `prox_wakeup_udp.c` | 组播 TTL，限制在同一子网 |
| `NGE_MSG_ID` | `0x10` | `prox_wakeup_udp.c` | 消息类型 |
| `NEG_MSG_DATA_LEN` | 5 | `prox_wakeup_udp.c` | 去掉类型字节后的长度 |
| `NEG_MSG_LEN` | 6 | `prox_wakeup_udp.c` | 发送缓冲区长度 |
| `UDP_RX_BUF_SIZE` | 32 | `prox_wakeup_udp.c` | 收包缓冲 |
| `DET_TIME_SUB_MS` | 0 | `prox_wakeup_udp.c` | 窗口扣减量（当前恒为 0） |
| `DEV_DEL_TIME_OUT_LONG_MS` | 3000 | `prox_wakeup_udp.c` | 收到 NGE 后刷新设备寿命 |
| `DEV_DEL_TIME_OUT_SHORT_MS` | 2000 | `prox_wakeup_udp.c` | 仲裁结束后的兜底清理延时 |
| `DEV_TYPE_S3_SCORE` | 20 | `prox_wakeup_udp.c` | S3 模组优先级分 |
| `DEV_TYPE_P2_SCORE` | 30 | `prox_wakeup_udp.c` | P2 优先级分 |
| `DEV_TYPE_P5_SCORE` | 40 | `prox_wakeup_udp.c` | P5 优先级分 |
| `NET_AVAI_SCORE` | 40 | `prox_wakeup_udp.c` | 网络可用加分 |
| `MAX_RAND_SCORE` | 10 | `prox_wakeup_udp.c` | 随机抖动上限（实取 1～10） |
| `PCM_FRAME_CNT` | 16 | `prox_wakeup_mic.c` | RMS 环形缓存帧数 |
| `DET_PCM_FRAME_CNT` | 8 | `prox_wakeup_mic.c` | 取均值用的前 N 帧 |
| `MIC1_IDX` / `MIC2_IDX` | 0 / 2 | `prox_wakeup_mic.c` | 4 通道交错 PCM 中参与计算的两路 |
| `INVALID_RMS` | 0 | `prox_wakeup_mic.c` | 抛物线分支的返回值 |

任务参数：`udp_task`、栈 `16 * 1024`、优先级 1、Core 1、`MALLOC_CAP_SPIRAM`。

### 6.2 RMS 计算与厂商参数

单帧输入来自 `audio.c` 的采集回调（采集侧 Opus 配置为 16 kHz、4 通道、`frame_duration = 60` ms，`PLAY_FRAME_CHANNEL = 4`），即每通道 960 个采样。`calc_rms()` 以 `1/32768` 归一化后按 `i += chn_cnt` 抽取单通道，返回 `sqrt(sum / (samples / chn_cnt))`。

`get_fitting_rms()` 只实现线性分支：

```c
float k = param1 / 1.0, b = param2 / 100.0;
return k * rms + b;          // fcun_type == RMS_FUNC_TYPE_LINEAR
```

默认参数按厂商选择（`rms_config.c`，编译期决定）：

| 厂商 Kconfig | `param1` | `param2` | `param3` | 默认开启就近唤醒 |
|--------------|----------|----------|----------|------------------|
| `CONFIG_VENDOR_HUIDA_TOILET` | 298000 | 49118 | 0 | 是 |
| `CONFIG_VENDOR_HUIPU_DESK_LAMP` | 23000 | 80880 | 0 | 是 |
| `CONFIG_VENDOR_MULINSEN_TRACK_SOCKET` | 17000 | 100165 | 0 | 是 |
| 其他（`#else`，`VENDOR_DEFAULT`） | 100000 | 0 | 0 | 否 |

四个分支的 `fcun_type` 都是 `RMS_FUNC_TYPE_LINEAR`（1）。`rms_config.c` 使用 `#elifdef`（C23 写法）串联厂商宏，因此**同一固件只能命中一个分支**。

`prox_wakeup_mic_get_fixed_rms()` 的算法：持锁把两个 16 帧缓存复制出来（避免排序时占锁）→ 各自降序排序 → 各取前 8 帧求均值（`DET_PCM_FRAME_CNT`）→ 返回两路均值中的较大者。缓存按帧写入，16 帧 × 60 ms ≈ **960 ms** 的滑动历史，仲裁用的是最近约 480 ms 的响度峰值。

### 6.3 Kconfig 与 KV

| 项 | 值/键 | 说明 |
|----|-------|------|
| 厂商宏 | `CONFIG_VENDOR_HUIDA_TOILET` 等 | 见 `main/Kconfig.projbuild` 的 `choice VENDOR_CHOICE` |
| 就近唤醒默认值 | `rms_config_get_init_enable_state()` | 仅上述 3 个厂商返回 `true` |
| 开关持久化 | `JOYINSIDE_KV_NEAEBY_WAKEUP` = `"nw"` | `bool`，云端属性写入时更新 |
| RMS 参数持久化 | `JOYINSIDE_KV_DEV_MIC_RMS` = `"mic_r"` | `prox_wakeup_rms_params` 结构体 blob |
| 语音唤醒总开关 | `JOYINSIDE_KV_VOICE_WAKEUP` = `"vw"` | 关闭后不进入就近唤醒 |

启动时 `set_rms_params()` 先把 `rms_params_used`（厂商默认）拷入内存，再尝试从 `"mic_r"` 覆盖；读失败则调用 `rms_config_printf_vendor()` 打印实际生效的厂商宏名。

---

## 七、典型用法

### 7.1 按 `audio.c` 的方式接入

```c
static void wakeup_det_result_cb(bool need_wakeup)
{
    if (need_wakeup) {
        chat_status_set(true);
        chat_capture_set(true);
        joyinside_set_event(JOYINSIDE_WAKEUP_EVENT);
    }
}

/* 采集回调：仅在就近唤醒开启且联网时喂 RMS */
if (ret == ESP_OK && voice_wakeup_nearby_get() && wifi_manager_is_connected()) {
    int chunk_size = data_size / (PLAY_FRAME_CHANNEL * sizeof(int16_t));
    prox_wakeup_mic_update_rms((int16_t *)data, (chunk_size * PLAY_FRAME_CHANNEL), PLAY_FRAME_CHANNEL);
}

/* AFE WAKEUP_START 分支：启动仲裁 */
if (voice_wakeup_get() && voice_wakeup_nearby_get() && wifi_manager_is_connected()) {
    prox_wakeup_udp_set_local_rms(PROX_DEV_TYPE_S3_MODULE, true, prox_wakeup_mic_get_fixed_rms());
    prox_wakeup_udp_start_det_window(wakeup_det_result_cb);
} else {
    chat_status_set(true);
    chat_capture_set(true);
    joyinside_set_event(JOYINSIDE_WAKEUP_EVENT);
}
```

### 7.2 运行时调整 RMS 拟合参数

参数由 UART 的音频参数命令下发（`main/uart_protocol/protocol.c` 的 `protocol_audio_params()`）：在麦克风增益、AEC 参数之后依次是 `fcun_type`（1 字节）+ `param1`/`param2`/`param3`（各 4 字节大端 `int32_t`），最终调用：

```c
prox_wakeup_mic_set_rms_params(&params);   /* 与当前值不同才写 KV "mic_r" */
```

字段含义见 [UART 协议](uart-protocol.md)。参数立即生效，无需重启。

### 7.3 手动触发一次仲裁（调试）

```c
prox_wakeup_udp_set_local_rms(PROX_DEV_TYPE_S3_MODULE, true, 123.0f);
int rc = prox_wakeup_udp_start_det_window(wakeup_det_result_cb);
/* rc == 0：已发送组播并启动 300 ms 窗口；rc == -1：窗口进行中或定时器/发送失败 */
```

---

## 八、调试方法

1. **打开详细日志**：串口控制台执行 `log_level 1`（debug）或 `log_level 0`（verbose），日志级别也会写入 KV `"log_l"`。见 [日志组件](log.md)。
2. **关键日志串**（`joyinside_log_info`）：
   - `prox wakeup udp init start!` / `prox wakeup udp init completed!`
   - `UDP multicast sender initialized, target: 239.0.0.100:10086` / `UDP multicast receiver initialized, joined group: ...`
   - `start det window` / `det timer started`
   - `recv nge data` / `get rms:<n>` / `add new wakeup udp dev, pri:<p>, rms:<r>, ip_addr:<ip>`
   - `det timer timeout, my rms:<r>, priority:<p>` / `dev del timer timeout` / `wakeup result:1`（来自 `audio.c`）
3. **抓组播包**：在 PC 上执行 `sudo tcpdump -i any -n udp port 10086`，每台设备应各有一条 6 字节报文（类型 `0x10` + 优先级 + 4 字节大端 RMS）。若只看到本机发出、看不到邻居，优先排查 AP 的客户端隔离/组播转发。
4. **检查优先级与 RMS**：`det timer timeout` 与 `dev rms:<r>, priority:<p>` 日志直接给出参与比较的数值；结合厂商参数可反推阈值是否合适。
5. **控制台辅助命令**：`ps`（确认 `udp` 任务存在）、`wake_up`（唤醒词自测）、`wifi status`（确认已联网，就近唤醒仅在联网时启用）。

---

## 九、注意事项与边界条件

1. **仅同子网有效**。组播 TTL 固定 1，且接收端绑定 `INADDR_ANY:10086` 加入 `239.0.0.100`；跨网段、AP 客户端隔离、只转发单播的路由器都会让仲裁失效（表现为“多台同时应答”或“都不应答”）。
2. **窗口只有 300 ms 且只广播一次**。`send_nge_msg()` 不重发；网络抖动导致某台设备的报文晚于 300 ms 到达时，它不会被计入比较。`DET_TIME_SUB_MS` 为 0，`dev_cnt > 0` 时的“扣减”分支实际不生效。
3. **严格大于才抑制**。RMS 与 priority 都相同的两台设备都认为“本地胜”，会同时唤醒；随机抖动（1～10）只是降低概率，并不保证唯一。
4. **设备表以 IP 为键**。同一设备换 IP（DHCP 续租变化）会在表中留下旧节点，直到 2～3 秒老化清理；反向代理/NAT 环境下所有设备可能呈现同一 IP，导致表项互相覆盖。
5. **`prox_wakeup_udp_init()` 失败路径不回收资源**。错误分支调用 `prox_wakeup_udp_deinit()`，但此时 `wakeup_udp_inited` 仍为 `false`，deinit 会直接返回，已创建的 socket/定时器/互斥量不会释放。反复“联网失败—重连”时需注意资源泄漏。
6. **`prox_wakeup_mic_get_fixed_rms()` 不判空互斥量**。若在 `prox_wakeup_mic_init()` 之前或 `prox_wakeup_mic_deinit()` 之后调用，会对 `NULL` 互斥量加锁。正常时序下由 `prox_wakeup_udp_init()` 保证先初始化麦克风模块。
7. **缓存未预热时 RMS 偏小**。刚上电或刚开启就近唤醒时，16 帧缓存可能大部分为 0，`get_fixed_rms()` 会偏低，本机容易在仲裁中“输给”邻居。频繁唤醒场景下建议保持采集持续运行。
8. **只有收到合法长度才入表**。`parse_nge_msg()` 要求去掉类型字节后长度恰好为 5；其他长度（包括未来扩展字段）一律忽略，因此协议不向前兼容。
9. **仲裁窗口不可重入**。`det_timer_started` 为真时第二次 `prox_wakeup_udp_start_det_window()` 直接返回 `-1`，回调不会被替换；连续两次唤醒词只会有第一次生效。
10. **`set_local_rms()` 的 `rms` 为 `float`，发送时截断为 `int32_t`**。传入极大值会被截断；正常线性拟合输出远小于 `INT32_MAX`，实际风险低。
11. **BLE 方案不可用**。目录虽在仓库中，但未编译且与 UDP 模块存在符号耦合，不能通过改 Kconfig 启用；如需 BLE 仲裁需另行移植。

---

## 相关文档

- [main 模块 API](main.md)
- [API 参考](api-reference.md)
- [Components 模块 API](components.md)
- [音频管线（采集帧与 RMS 输入）](audio-pipeline.md)
- [调试工具](debug-tools.md)
- [工具库（joyinside_timer / joyinside_mutex）](util.md)
- [定时器与调度器](scheduler.md)
- [UART 协议（音频参数命令）](uart-protocol.md)
- [日志组件](log.md)
- [快速开始](quick-start.md)

---

*文档版本：v1.7.19 · 最后更新：2026-11-23*
