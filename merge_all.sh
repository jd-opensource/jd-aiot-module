#!/bin/bash

set -ex

TARGET_DIR=$1

if [ -z "$TARGET_DIR" ]; then
    TARGET_DIR="default"
fi

echo "target: $TARGET_DIR"

IMAGE_DIR=images
VERSION=`cat components/lib/joyinside_util/version.h |grep "define FIRM_VERSION" | awk '{print $3}' | tr -d '"'`
echo "version: $VERSION"

# 定义输出文件
OUTPUT_FILE="${IMAGE_DIR}/$VERSION/${TARGET_DIR}/jd-iot-s3_${VERSION}_all.bin"
OTA_FILE="${IMAGE_DIR}/$VERSION/${TARGET_DIR}/jd-iot-s3_${VERSION}_ota.bin"

_b_bootloader="build/bootloader/bootloader.bin"
_b_partition_table="build/partition_table/partition-table.bin"
_b_ota_data="build/ota_data_initial.bin"
_b_app="build/joyinside-demo.bin"
_b_voice="build/voice.bin"



if [ ! -f ${_b_bootloader} ]; then
    echo "Not the build bootload bin file."
    exit 0;
fi

if [ ! -f ${_b_app} ]; then
    echo "Not the build app bin file."
    exit 0;
fi

if [ ! -f ${_b_ota_data} ]; then
    echo "Not the build ota_data bin file."
    exit 0;
fi

if [ ! -f ${_b_partition_table} ]; then
    echo "Not the build partitions table bin file."
    exit 0;
fi

if [ ! -f ${_b_voice} ]; then
    echo "Not the build voice bin file."
    exit 0;
fi

if ! compgen -G "main/bin/US673A6*.fw" > /dev/null || ! compgen -G "main/bin/US673A6*_byle_ota.bin" > /dev/null; then
    echo "Not the US673 firmware files."
    exit 1;
fi

if [ ! -f docs/版本更新说明.md ]; then
    echo "Not the release notes file."
    exit 1;
fi

# Windows 下尝试打包上位机，失败不阻塞固件打包
JOYTOOL_EXE="tools/joytool/dist/JOYTOOL.exe"
JOYTOOL_READY=0
if command -v cmd.exe >/dev/null 2>&1; then
    rm -f "${JOYTOOL_EXE}"
    if printf '\n' | cmd.exe //d //c tools\\joytool\\build_exe.bat && [ -f "${JOYTOOL_EXE}" ]; then
        JOYTOOL_READY=1
    else
        echo "WARNING: JOYTOOL.exe 打包失败，继续打包固件。"
    fi
else
    echo "WARNING: 当前平台不支持 Windows EXE 打包，跳过 JOYTOOL.exe。"
fi

if [ -d ${IMAGE_DIR}/$VERSION/${TARGET_DIR} ]; then
    rm -rvf ${IMAGE_DIR}/$VERSION/${TARGET_DIR}
fi

mkdir -p ${IMAGE_DIR}/$VERSION/${TARGET_DIR}

bootload_bin="${IMAGE_DIR}/$VERSION/${TARGET_DIR}/bootloader.bin"
partition_table="${IMAGE_DIR}/$VERSION/${TARGET_DIR}/partition_table.bin"
ota_data_bin="${IMAGE_DIR}/$VERSION/${TARGET_DIR}/ota_data.bin"
app_bin="${IMAGE_DIR}/$VERSION/${TARGET_DIR}/app.bin"
voice_bin="${IMAGE_DIR}/$VERSION/${TARGET_DIR}/voice.bin"


cp -rvf ${_b_bootloader} ${bootload_bin}
cp -rvf ${_b_partition_table} ${partition_table}
cp -rvf ${_b_ota_data} ${ota_data_bin}
cp -rvf ${_b_app} ${app_bin}
cp -rvf ${_b_voice} ${voice_bin}
cp -rvf main/bin/US673A6*.fw ${IMAGE_DIR}/$VERSION/${TARGET_DIR}/
cp -rvf main/bin/US673A6*_byle_ota.bin ${IMAGE_DIR}/$VERSION/${TARGET_DIR}/
if [ "${JOYTOOL_READY}" -eq 1 ]; then
    cp -rvf "${JOYTOOL_EXE}" ${IMAGE_DIR}/$VERSION/${TARGET_DIR}/
fi
cp -rvf docs/版本更新说明.md ${IMAGE_DIR}/$VERSION/${TARGET_DIR}/

cp -rvf ${_b_app} ${OTA_FILE}

# ---- 辅助函数: 写1字节到文件指定偏移 ----
_write_u8() {
    # $1=file $2=offset $3=value(0-255)
    printf '%b' "$(printf '\\x%02x' "$3")" | dd of="$1" bs=1 seek="$2" conv=notrunc 2>/dev/null
}
# ---- 辅助函数: 写小端uint32到文件指定偏移 ----
_write_u32le() {
    # $1=file $2=offset $3=value
    _write_u8 "$1" "$2"       "$(($3 & 255))"
    _write_u8 "$1" "$(($2+1))" "$((($3 >> 8) & 255))"
    _write_u8 "$1" "$(($2+2))" "$((($3 >> 16) & 255))"
    _write_u8 "$1" "$(($2+3))" "$((($3 >> 24) & 255))"
}

# ---- 拼合OTA固件: 4K header + ESP32 app + US673固件 ----
# US673 固件(.fw 整包 + _byle_ota.bin OTA 镜像)统一存放在 main/bin/, 不散在工程根。
# 此处只取 OTA 镜像(_byle_ota.bin); .fw 整包由芯片厂商串口工具直烧, 不进组合 OTA 包。
# 注意: US673 构建产物前缀是大写 US673A6, 而 bash glob 默认区分大小写 → 用 nocaseglob 兼容大小写;
# 用 ls -t 取"最新修改"的一份, 避免同目录残留旧日期版本被按名字排序选中(head -1)。
US673_FW_DIR="main/bin"
US673_FW_PATTERN="${US673_FW_DIR}/US673A6*_byle_ota.bin"
shopt -s nocaseglob
US673_FW_FILE=$(ls -t ${US673_FW_PATTERN} 2>/dev/null | head -1)
shopt -u nocaseglob
if [ -n "$US673_FW_FILE" ] && [ -f "$US673_FW_FILE" ]; then
    ESP32_SIZE=$(wc -c < "${_b_app}")
    MCU_SIZE=$(wc -c < "${US673_FW_FILE}")

    # 纯shell生成4K header (ota_combined_header_t, pack(1))
    HEADER_TMP=$(mktemp)
    # 创建4096字节全0填充
    dd if=/dev/zero bs=4096 count=1 of="$HEADER_TMP" 2>/dev/null

    # magic=0x55673341 @ offset 0
    _write_u32le "$HEADER_TMP" 0 0x55673341
    # header_size=4096 @ offset 4
    _write_u32le "$HEADER_TMP" 4 4096
    # esp32_size @ offset 8
    _write_u32le "$HEADER_TMP" 8 $ESP32_SIZE
    # mcu_size @ offset 12
    _write_u32le "$HEADER_TMP" 12 $MCU_SIZE
    # esp32_offset=4096 @ offset 16
    _write_u32le "$HEADER_TMP" 16 4096
    # mcu_offset=4096+esp32_size @ offset 20
    _write_u32le "$HEADER_TMP" 20 $((4096 + ESP32_SIZE))

    # 版本号 @ offset 24 (3 bytes: major, minor, patch)
    VER_MAJOR=$(echo "$VERSION" | cut -d. -f1)
    VER_MINOR=$(echo "$VERSION" | cut -d. -f2)
    VER_PATCH=$(echo "$VERSION" | cut -d. -f3)
    _write_u8 "$HEADER_TMP" 24 "$VER_MAJOR"
    _write_u8 "$HEADER_TMP" 25 "$VER_MINOR"
    _write_u8 "$HEADER_TMP" 26 "$VER_PATCH"

    # 构建时间 @ offset 27 (全部ASCII: "202606021417" = 12 bytes)
    printf '%s' "$(date +%Y%m%d%H%M)" | dd of="$HEADER_TMP" bs=1 seek=27 conv=notrunc 2>/dev/null

    cat "$HEADER_TMP" "${_b_app}" "${US673_FW_FILE}" > "${OTA_FILE}"
    rm -f "$HEADER_TMP"
    echo "  - Combined OTA: header(4K) + ESP32(${ESP32_SIZE}B) + US673(${MCU_SIZE}B)"
else
    echo "  - No US673 firmware found (us673a6*), OTA file is ESP32 only"
fi

FLASH_SIZE=16M # 根据你的Flash总大小定义为16M

# 清空并创建一个充满0xFF的16MB文件
echo "Create 16M flash"
# dd if=/dev/zero bs=1 count=0 seek=$FLASH_SIZE of=$OUTPUT_FILE 2>/dev/null
# 或者使用tr命令填充0xFF，两种方法任选其一即可
tr '\000' '\377' < /dev/zero | dd of=$OUTPUT_FILE bs=1k count=16384 2>/dev/null

echo "Write image"

# 1. 写入 bootloader.bin 到偏移量 0x0
dd if=${bootload_bin} of=$OUTPUT_FILE bs=1 conv=notrunc 2>/dev/null
echo "  - bootloader.bin write sucess (offset 0x0)"

# 2. 写入 partition_table.bin 到偏移量 0x8000
dd if=${partition_table} of=$OUTPUT_FILE bs=1 seek=$((0x8000)) conv=notrunc 2>/dev/null
echo "  - partition_table.bin write success (offset 0x8000)"

# 3. 写入 ota_data_initial.bin 到偏移量 0x1d000
dd if=${ota_data_bin} of=$OUTPUT_FILE bs=1 seek=$((0x1d000)) conv=notrunc 2>/dev/null
echo "  - ota_data_initial.bin write success (offset 0x1d000)"

# 4. 写入 app.bin 到 ota_0 分区偏移量 0x20000
dd if=${app_bin} of=$OUTPUT_FILE bs=1 seek=$((0x20000)) conv=notrunc 2>/dev/null
echo "  - app.bin write success (offset 0x20000)"

# 5. 写入 voice.bin 到 voice 分区偏移量 0x820000 (紧跟 ota_1 之后)
dd if=${voice_bin} of=$OUTPUT_FILE bs=1 seek=$((0x820000)) conv=notrunc 2>/dev/null
echo "  - voice.bin write success (offset 0x820000)"

echo ""
echo "Create ${OUTPUT_FILE} success. "
