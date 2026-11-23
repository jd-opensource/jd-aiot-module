#!/bin/bash

# SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
# SPDX-License-Identifier: GPL-2.0-only
#
# This file is part of the JoyInside ESP32-S3 firmware.
# See the LICENSE and NOTICE files in the project root for details.

set -ex

TARGET_DIR=$1

if [ -z "$TARGET_DIR" ]; then
    TARGET_DIR="default"
fi

echo "target: $TARGET_DIR"

IMAGE_DIR=images
VERSION=`cat main/version.h |grep "define FIRM_VERSION" | awk '{print $3}' | tr -d '"'`
echo "version: $VERSION"

# 定义输出文件
OUTPUT_FILE="${IMAGE_DIR}/$VERSION/${TARGET_DIR}/jd-iot-s3_${VERSION}_all.bin"
OTA_FILE="${IMAGE_DIR}/$VERSION/${TARGET_DIR}/jd-iot-s3_${VERSION}_ota.bin"

_b_bootloader="build/bootloader/bootloader.bin"
_b_partition_table="build/partition_table/partition-table.bin"
_b_ota_data="build/ota_data_initial.bin"
_b_app="build/joyinside-demo.bin"
_b_voice="build/voice.bin"
_b_model="build/srmodels/srmodels.bin"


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

if [ ! -f ${_b_model} ]; then
    echo "Not the build model bin file."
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

if [ -d ${IMAGE_DIR}/$VERSION/${TARGET_DIR} ]; then
    rm -rvf ${IMAGE_DIR}/$VERSION/${TARGET_DIR}
fi

mkdir -p ${IMAGE_DIR}/$VERSION/${TARGET_DIR}

bootload_bin="${IMAGE_DIR}/$VERSION/${TARGET_DIR}/bootloader.bin"
partition_table="${IMAGE_DIR}/$VERSION/${TARGET_DIR}/partition_table.bin"
ota_data_bin="${IMAGE_DIR}/$VERSION/${TARGET_DIR}/ota_data.bin"
app_bin="${IMAGE_DIR}/$VERSION/${TARGET_DIR}/app.bin"
voice_bin="${IMAGE_DIR}/$VERSION/${TARGET_DIR}/voice.bin"
model_bin="${IMAGE_DIR}/$VERSION/${TARGET_DIR}/models.bin"


cp -rvf ${_b_bootloader} ${bootload_bin}
cp -rvf ${_b_partition_table} ${partition_table}
cp -rvf ${_b_ota_data} ${ota_data_bin}
cp -rvf ${_b_app} ${app_bin}
cp -rvf ${_b_voice} ${voice_bin}
cp -rvf ${_b_model} ${model_bin}

cp -rvf ${_b_app} ${OTA_FILE}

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

# 1.1 写入 partition_table.bin 到偏移量 0x0
dd if=${partition_table} of=$OUTPUT_FILE bs=1 seek=$((0x8000)) conv=notrunc 2>/dev/null
echo "  write app.bin success (offset 0x20000)"

# 3. 写入 ota_data_initial.bin 到偏移量 0x20000
dd if=${ota_data_bin} of=$OUTPUT_FILE bs=1 seek=$((0x1d000)) conv=notrunc 2>/dev/null
echo "  - ota_data_initial.bin write success (offset 0x20000)"

# 2. 写入 app.bin 到 ota_0 分区偏移量 0x1d0000
dd if=${app_bin} of=$OUTPUT_FILE bs=1 seek=$((0x20000)) conv=notrunc 2>/dev/null
echo "  write app.bin success (offset 0x20000)"

# 4. 写入 voice.bin 到偏移量 0x82000
dd if=${voice_bin} of=$OUTPUT_FILE bs=1 seek=$((0x820000)) conv=notrunc 2>/dev/null
echo "  - voice.bin write success (offset 0x822000)"

# 5. 写入 model.bin 到偏移量 0xB22000
dd if=${model_bin} of=$OUTPUT_FILE bs=1 seek=$((0xB20000)) conv=notrunc 2>/dev/null
echo "  - model.bin write success (offset 0xB22000)"

echo ""
echo "Create ${OUTPUT_FILE} success. "


