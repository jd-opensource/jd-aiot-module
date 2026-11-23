# 语音提示音资源 / Voice Prompt Assets

本目录存放设备本地播放的语音提示音（WAV，16 kHz 单声道），按厂商分目录组织，编译时通过
`CONFIG_VOICE_PATH` 打包成 SPIFFS 镜像并挂载到设备。

This directory contains the local voice prompts (WAV, 16 kHz mono) played by
the device. Prompts are grouped per vendor and packed into a SPIFFS image at
build time through `CONFIG_VOICE_PATH`.

## 目录结构 / Layout

| 路径 | 说明 |
|------|------|
| `default/` | 默认厂商提示音，`CONFIG_VOICE_PATH="voice/default"` |
| `demo/`、`meiling/`、`tongshijie/`、`haotaitai/` | 对应厂商的定制提示音 |
| `40309/`、`40619/` | 特定产品型号使用的提示音包 |
| `bak/` | 历史备份，不参与编译 |
| `提示音.txt` | 中文文本与文件名的对照表（便于重新录制或替换） |
| `voice` | 指向 `default` 的符号链接，兼容旧配置 |

每个厂商目录下的 `d/` 子目录用于存放设备侧按需加载的补充提示音。

## 命名约定 / Naming

| 文件名 | 触发场景 |
|--------|----------|
| `please_config.wav` | 设备未配网，提示使用小程序配网 |
| `please_connect.wav` | 设备已启动，等待连接网络 |
| `config_connecting.wav` | 已获取网络信息，正在连接 |
| `wifi_connecting.wav` | Wi-Fi 正在连接 |
| `net_connect_success.wav` | 网络连接成功 |
| `wifi_connect_failed.wav` | 网络连接失败 |
| `reset.wav` | 设备已重置 |
| `I_comeon.wav` / `I_comeon_wakeup.wav` | 唤醒应答 |
| `I_here1.wav` / `I_here2.wav` | 就近唤醒应答 |
| `bye.wav` | 对话结束 |
| `voice_exit.wav` | 退出语音交互 |
| `voice_close.wav` | 语音功能关闭 |
| `otaing.wav` | OTA 升级中 |

## 许可 / Licensing

- 由本项目生成或委托录制的提示音，随本项目以 **GPL-2.0-only** 发布，版权归
  JD.com, Inc. 所有。
- 各厂商提供的定制音色与提示音（如 `haotaitai/`、`meiling/`、`tongshijie/`、
  `40309/`、`40619/` 等目录）版权归相应厂商所有，仅随本项目在获得授权的范围内
  分发；二次分发或商用前请与厂商确认授权范围。
- 替换提示音时请确保拥有音频内容的合法授权，并在提交记录中注明来源。

Prompts generated for this project are released under GPL-2.0-only, copyright
JD.com, Inc. Vendor-specific prompt packs remain the property of the respective
vendor and are distributed only within the scope of their authorization. When
replacing prompts, make sure you own or are licensed to use the audio content
and document its origin in the commit message.

## 替换与新增 / Replacing and Adding Prompts

1. 用 16 kHz、单声道、16-bit PCM 的 WAV 文件替换同名文件；
2. 保持文件名不变，或在 `提示音.txt` 中同步更新对照关系；
3. 新增厂商时，在 `configs/` 下新增对应的 `sdkconfig` 并把 `CONFIG_VOICE_PATH`
   指向新的目录（参考 [`docs/vendor-customization.md`](../docs/vendor-customization.md)）；
4. 重新编译后 SPIFFS 镜像会自动重新生成。
