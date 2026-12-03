# core/model 命令表、设置与路径（core-model-table）

## 1. 职责与文件

| 文件 | 职责 | Python 事实源 |
| --- | --- | --- |
| `core/model/command_table.h/.cpp` | 发送面板命令表：JSON 读写、默认种子、增删改、sscom ini 导入、回包名映射 | `serial_page.py:3178-3251`、`3799-3872`、`332-342`、`3210-3241`、`3980-4015` |
| `core/model/settings.h/.cpp` | 产测 WiFi 配置与云端凭据的读写与 strip 规则 | `serial_page.py:4019-4038`、`joyinside/config.py:27-67`、`cloud_page.py:565-575` |
| `core/model/paths.h/.cpp` | 程序数据目录、只读资源路径、工程根候选与回退 | `serial_page.py:288-301`、`186-199`、`3093-3095` |

纯 QtCore，无 QtWidgets；不弹窗、不读环境变量、不拼硬编码绝对路径（文件路径一律由调用方传入）。

## 2. 公开接口

### paths

| 接口 | 语义 |
| --- | --- |
| `QString appDir()` | 程序数据目录 = `QCoreApplication::applicationDirPath()` |
| `QString resourcePath(const QString &fileName)` | 只读资源路径 = `appDir()/fileName` |
| `QStringList projectRootCandidates(const QString &startDir)` | 从起点逐级到盘根的目录清单，由近到远 |
| `QString defaultProjectRoot(const QString &startDir)` | 候选里第一个同时有 `CMakeLists.txt` 与 `main/` 的目录；都没命中回退起点上两级 |
| `QString projectRootFromInput(const QString &input, const QString &fallbackRoot)` | 留空用 `fallbackRoot`；否则展开 `~`、去首尾空格、取绝对路径 |

### command_table

| 接口 | 语义 |
| --- | --- |
| `int delayMsFromText(const QString &text)` | 编辑框文本转延时，`int()` 同样口径（吞空白、收负号），非法回落 1000 |
| `CommandRow commandRowFromFields(label, hex, data, delayText, loop)` | 五列拼一行，数据去首尾空格，延时走上一行规则 |
| `QString jsonValueToText(const QJsonValue &)` | 对应 Python `str()` 取文本；缺失/null 为空串 |
| `QByteArray jsonTextWithTwoSpaceIndent(const QJsonDocument &)` | `json.dump(indent=2, ensure_ascii=False)` 风格文本：每级 2 空格、中文不转义、无 BOM、末尾无换行 |
| `CommandTable::load/save(filePath, &error)` | 读/写整表；失败带出中文原因 |
| `CommandTable::seedFromTemplate(templatePath, targetPath, &error)` | 目标不存在时从模板复制一份；同一路径不复制；目标已存在不覆盖 |
| `CommandTable::count/rowAt/setRow/appendRow/appendDefaultRow/removeRow` | 整表增删改查，越界返回假 |
| `CommandTable::importIni(filePath, &error)` | 按 sscom 规则导入，返回导入条数 |
| `CommandTable::buildRspSpec()` | 回包命令字（请求 | 0x8000）到名称与解码类型 |

### settings

| 接口 | 语义 |
| --- | --- |
| `FactoryConfig defaultFactoryConfig()` | 空 ssid、空密码 |
| `loadFactoryConfig(filePath, &config, &error)` | 读 `wifi_ssid`/`wifi_password`，键缺失为空串，读取不去空格 |
| `saveFactoryConfig(filePath, config, &error)` | ssid 去首尾空格，密码保留原值 |
| `CloudCredentials defaultCredentials()` | config.py 的默认产品身份（accessKeyID/Secret、appId 11669、vendorId 100294、sn 010203040506） |
| `loadCredentials(filePath, &creds, &error)` | 缺失/坏 JSON 回退默认值；`joyinside` 分组逐键覆盖；文件多出的键进 `extraFields` |
| `saveCredentials(filePath, creds, &error)` | 七字段一律去首尾空格（对应 `_collect_creds`），`extraFields` 原样写回 |

## 3. 与 Python 的差异（都在实现处注释）

| 项 | Python | 本实现 | 原因 |
| --- | --- | --- | --- |
| 数据目录 | 源码运行取脚本目录，冻结取 exe 目录 | 一律 `applicationDirPath()` | Qt 无「脚本目录」概念；打包后两者同义 |
| 只读资源 | 冻结版取 `sys._MEIPASS` | `appDir()/name` | Qt 资源编进 qrc，没有 onefile 解包临时目录 |
| 路径分隔符 | `os.path.abspath` 返回反斜杠 | `QDir::cleanPath` 返回正斜杠 | Qt 规范路径；Windows 文件 API 两者都吃 |
| JSON 键顺序 | 插入顺序（label/hex/data/delay_ms/loop） | `QJsonObject` 按键名排序（data/delay_ms/hex/label/loop） | QJsonObject 是有序映射，键序不受控；字段名、取值、缩进、编码一致 |
| ini 编码 | 固定 `gbk` + `errors="replace"` | `QString::fromLocal8Bit` | Qt6 QtCore 不带 GBK 代码表（QTextCodec 已移到 Core5Compat，本工程未链接）；中文 Windows 上 ANSI 代码页即 GBK |
| 缺模板播种 | 静默跳过 | 返回假并给出原因 | 便于界面提示；不改变「目标不存在才复制」的行为 |

## 4. 保留的疑似缺陷与未确认项

| 编号 | 内容 | 处置 |
| --- | --- | --- |
| D-1 | `_apply_edit` 用五键字典整行替换，`fmt`/`response_label` 一起丢掉（`serial_page.py:3840-3846`），改过一行的命令就不再参与回包名映射 | **保留原行为**，单测 `setRowReplacesWholeRow` 锁住现状；是否修由人裁决 |
| D-2 | 非 AT 帧或没声明 `fmt` 的命令不参与回包映射（原实现如此） | 保留；单测 `rspSpecSkipsRowsWithoutFmt` |
| D-3 | 同一回包命令字被不同名命令占用时名称置空且不会恢复（`serial_page.py:3236-3239`） | 保留；单测 `rspSpecClearsConflictingName` |
| U-1 | 非整型 `delay_ms`（如 `"500"`）原实现原样保留，循环发送时才在 `max(0, "500")` 抛异常 | 本实现按默认 1000 处理，**未确认**该容错是否改变用户可见行为 |
| U-2 | ini 中文备注在非中文系统上可能乱码（编码差异） | **未确认**：没有 GBK 代码表可用，未在非中文 Windows 实测 |
| U-3 | 文件缺失时 `_load_commands` 先播种再读；播种与读取的先后顺序在本模块拆成两个调用 | 由页面层按 `seedFromTemplate` → `load` 顺序调用，**未接入页面，未实测** |

## 5. 覆盖的基线类与条目

| 基线类 | 条目 |
| --- | --- |
| 命令表 | FB-140、FB-146、FB-147、FB-148、FB-150、FB-151、FB-152、FB-153、FB-169 |
| 产测 | FB-204、FB-205、FB-234 |
| 云端 JOYINSIDE | FB-381、FB-383、FB-384、FB-385、FB-386 |
| 设置与主题 | FB-440、FB-441、FB-443、FB-444、FB-446、FB-449 |

## 6. 单测（Qt Test，`QTEST_GUILESS_MAIN`，全部走临时目录）

| 文件 | 用例数 | 覆盖 |
| --- | --- | --- |
| `tests/test_command_table_json.cpp` | 21 | 种子内容、字段补默认、缺文件/坏 JSON/顶层非数组、缩进 2 空格与中文不转义、往返、播种四态、整行替换、增删、五列类型转换、回包映射四态 |
| `tests/test_command_table_ini.cpp` | 9 | 数据行/备注行配对、空数据跳过、非法行、非数字与带符号延时、前后空白与 CRLF、hex 大小写、缺文件、非 UTF-8 字节不中断 |
| `tests/test_settings_factory.cpp` | 7 | 缺文件回退、读取不 strip、缺键、坏 JSON、保存 strip 规则、缩进与中文、往返 |
| `tests/test_settings_credentials.cpp` | 8 | 缺文件默认值、逐键合并、坏 JSON、缺分组、多出键保留、保存 strip、joyinside 分组、往返 |
| `tests/test_paths_rules.cpp` | 8 | appDir、资源路径、候选顺序、最近工程根、无命中回退、留空/清理/`~` 展开 |

实测结果（2026-12-03，Release，MSYS2 ucrt64，Qt 6.12.1）：`53 passed, 0 failed`
（paths 8 + command_table_json 21 + command_table_ini 9 + settings_factory 7 + settings_credentials 8，
不含每份用例的 initTestCase/cleanupTestCase）。

## 7. 构建与验证

```powershell
$env:PATH="C:\msys64\ucrt64\bin;$env:PATH"
$src="D:\Work\joyinside-esp32s3-tk\tools\joytool_qt"
$b="$src\build\core-model-table"
cmake -S $src -B $b -G Ninja -DCMAKE_BUILD_TYPE=Release `
  -DCMAKE_MAKE_PROGRAM=C:\msys64\ucrt64\bin\ninja.exe `
  -DCMAKE_CXX_COMPILER_LAUNCHER=C:\msys64\ucrt64\bin\ccache.exe
cmake --build $b
ctest --test-dir $b --output-on-failure
```

`core/*.cpp` 与 `tests/*.cpp` 由顶层 `CMakeLists.txt` glob 收集，新增文件后需重跑配置。
