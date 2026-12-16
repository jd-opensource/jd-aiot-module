# 第三方组件清单（SBOM）

> [English](en/third-party.md) | 简体中文

本文是 JoyInside ESP32-S3 固件随仓库分发的第三方软件清单（Software Bill of
Materials）。许可证全文位于 [`LICENSES/`](../LICENSES/)，分发义务说明见
[`compliance.md`](compliance.md)，设备侧声明见 [`NOTICE`](../NOTICE)。

---

## 1. 随仓库分发的组件

| 组件 | 版本 | 许可证 | 版权 | 位置 | 是否修改 |
|------|------|--------|------|------|----------|
| cJSON | 1.7.15 | MIT | © 2009-2017 Dave Gamble and cJSON contributors | `components/cJSON/` | 否 |
| Unity（cJSON 测试框架） | 2007-14 | MIT | © Mike Karlesky, Mark VanderVoord, Greg Williams | `components/cJSON/tests/unity/` | 否（仅测试，不参与固件链接） |
| uthash | 2.3.0 | BSD-1-Clause | © 2005-2022 Troy D. Hanson | `components/uthash/` | 否 |
| utlist（uthash 子集） | 随 uthash 2.3.0 | BSD-1-Clause | © 2007-2022 Troy D. Hanson | `main/scheduler/utlist.h` | 否 |
| esp_cron | 0.0.7 | Apache-2.0 | © 2018 Insite SAS | `components/esp_cron/` | **是**（本地化 + 7 字段 cron + 过期表达式修复） |
| ccronexpr | 2015 | Apache-2.0 | © 2015 alex at staticlibs.net | `components/esp_cron/library/ccronexpr/` | **是**（7 字段解析） |
| esp_lcd_nv3022b | 本地副本 | Apache-2.0 | © 2022-2023 Espressif Systems | `components/esp_lcd_nv3022b/` | 否 |
| sr_ringbuf | 本地副本 | Espressif MIT | © 2018 Espressif Systems | `components/sr_ringbuf/` | 否 |
| ed25519 | 本地副本 | zlib | © 2015 Orson Peters | `components/xcp_client/thirdparty/ed25519/` | 否 |
| curve25519 | 本地副本 | MIT | © 2015 mehdi sotoodeh | `components/xcp_client/thirdparty/curve25519/` | 否 |
| OpenSSL SHA-512 | 本地副本 | OpenSSL + SSLeay | © 1995-1998 Eric Young；© 2004 The OpenSSL Project | `components/xcp_client/thirdparty/curve25519/source/sha512.{c,h}` | 否 |
| ESP-SR | 2.5.5 | Espressif MIT | © 2018 Espressif Systems | `managed_components/espressif__esp-sr/` | 否 |
| av_processor | 0.7.1 | Espressif Modified MIT | © 2025 Espressif Systems | `managed_components/jason-mao__av_processor/` | 否 |

> "Espressif MIT / Espressif Modified MIT"含**仅限 Espressif 产品**的使用限制，
> 详见 [`compliance.md`](compliance.md) 第 2.2 节。
>
> 注：`av_processor` 组件内部分头文件的 SPDX 标记为 `Apache-2.0`，而其 `LICENSE`
> 为 Espressif Modified MIT。本项目按更严格的 `LICENSE` 处理，并在 `NOTICE` 中按
> Modified MIT 声明。

### 1.1 许可证文本对照

| 许可证 | 文本位置 | 涉及组件 |
|--------|----------|----------|
| GPL-2.0-only | `LICENSE`、`LICENSES/GPL-2.0-only.txt` | 本项目原创代码 |
| Apache-2.0 | `LICENSES/Apache-2.0.txt` | esp_cron、ccronexpr、esp_lcd_nv3022b、ESP-IDF 及 GMF 组件 |
| MIT | `LICENSES/MIT.txt` | cJSON |
| MIT（Unity） | `LICENSES/MIT-Unity.txt` | cJSON 内置 Unity |
| MIT（curve25519） | `LICENSES/MIT-curve25519.txt` | curve25519 |
| BSD-1-Clause | `LICENSES/BSD-1-Clause.txt` | uthash、utlist |
| Zlib | `LICENSES/Zlib.txt` | ed25519 |
| OpenSSL + SSLeay | `LICENSES/OpenSSL-SSLeay.txt` | sha512.c / sha512.h |
| Espressif MIT | `LICENSES/Espressif-MIT.txt` | ESP-SR、sr_ringbuf |
| Espressif Modified MIT | `LICENSES/Espressif-Modified-MIT.txt` | av_processor、esp_elastic_pcm_buffer |

---

## 2. 构建时依赖（不随仓库分发）

以下组件由 ESP-IDF Component Manager 在构建时下载，版本约束定义在
`main/idf_component.yml`，实际解析结果记录在 `dependencies.lock`（发布包必须包含）。

| 组件 | 约束 | 预期许可证 | 说明 |
|------|------|------------|------|
| ESP-IDF | v5.5.x | Apache-2.0（部分 BSD/MIT） | 框架本身，`$IDF_PATH/COPYING` |
| `espressif/esp_codec_dev` | 1.5.0 | Apache-2.0 | 音频编解码器驱动 |
| `espressif/esp_websocket_client` | 1.6.0 | Apache-2.0 | WSS 客户端 |
| `espressif/gmf_ai_audio` | 1.1.1 | Apache-2.0 | GMF 音频前端 |
| `espressif/gmf_audio` | ~1.1 | Apache-2.0 | GMF 音频管线 |
| `shootao/esp_elastic_pcm_buffer` | 0.5.3 | Espressif Modified MIT | 弹性 PCM 缓冲，仅限 Espressif 产品 |
| `espressif/button` | =* | Apache-2.0 | 按键组件 |

> GMF 组件会传递依赖 `esp_audio_codec`、`gmf_core`、`esp_opus` 等，
> 其版本与许可证以 `dependencies.lock` 及各自组件包为准。

### 2.1 如何获取准确的版本清单

```bash
# 1. 生成依赖锁文件
idf.py reconfigure

# 2. 查看已解析的组件与版本
python3 - <<'EOF'
import json, pathlib
lock = json.loads(pathlib.Path('dependencies.lock').read_text())
for name, spec in lock['dependencies'].items():
    print(f"{name:40s} {spec['version']}")
EOF

# 3. 发布时把锁文件纳入版本库
git add -f dependencies.lock
```

---

## 3. 二进制分发注意事项

固件镜像会静态链接上述全部组件。因此分发二进制（.bin / 合并固件 / 量产烧录包）时：

1. 必须随附 `NOTICE` 和 `LICENSES/` 中全部适用的许可证文本；
2. 必须保证产品使用 Espressif 芯片（受限制性许可约束）；
3. 必须提供获取对应源码的方式（GPL-2.0 §3）；
4. 建议在设备"关于"页面或说明书中列出版本号与许可证入口。

---

## 4. 新增或升级第三方组件

1. **新增**：在 `main/idf_component.yml` 或 `components/` 中引入，确认许可证与
   GPL-2.0 的兼容性；
2. 将许可证全文加入 `LICENSES/`（如为新的许可证类型）；
3. 更新本文件第 1 节或第 2 节的表格；
4. 更新根目录 `NOTICE`；
5. 若修改了组件源码，新增/更新该组件的 `MODIFICATIONS.md`，并在被修改文件中加
   "Modified by JD.com, Inc." 声明；
6. 运行 `python3 tools/compliance/check_headers.py` 确认通过。

---

## 5. 校验命令

```bash
# 合规总检
python3 tools/compliance/check_headers.py

# 检查第三方许可证文件是否齐全
find components managed_components -maxdepth 3 \
     \( -iname 'LICENSE*' -o -iname 'COPYING*' -o -iname '*license*.txt' \) | sort

# 检查 NOTICE 是否覆盖全部组件
grep -c '^====' NOTICE
```

---

## 相关文档

- [开源合规说明](compliance.md)
- [组件 API](components.md)
- [构建与发布](build-and-release.md)
- [文档导航](index.md)

---

*文档版本：v1.7.19 · 最后更新：2026-11-23*
