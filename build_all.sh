#!/bin/bash

# SPDX-FileCopyrightText: 2025-2026 JD.com, Inc.
# SPDX-License-Identifier: GPL-2.0-only
#
# This file is part of the JoyInside ESP32-S3 firmware.
# See the LICENSE and NOTICE files in the project root for details.

set -e

# 编译方案说明：
# 1. 工程根目录的 CMakeLists.txt 通过 SDKCONFIG_DEFAULTS 指定：
#       ${CMAKE_SOURCE_DIR}/sdkconfig.defaults
#       ${CMAKE_SOURCE_DIR}/sdkconfig.vendor
# 2. 本脚本遍历 configs/sdkconfig.vendor.<厂商>，把它复制为根目录的 sdkconfig.vendor
# 3. 删除旧 sdkconfig，由 ESP-IDF 依据 sdkconfig.defaults + sdkconfig.vendor 重新生成
# 4. 再执行编译、合并、打包
# 5. 脚本结束（包括异常退出）时恢复原始 sdkconfig.vendor / sdkconfig

# 定义颜色输出
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
NC='\033[0m' # No Color

# 配置文件路径
SDKCONFIG_DEFAULTS_FILE="sdkconfig.defaults"
SDKCONFIG_VENDOR_FILE="sdkconfig.vendor"
SDKCONFIG_FILE="sdkconfig"
BACKUP_SUFFIX=".build_all.bak"

# 是否已经备份过原始配置
BACKUP_DONE=0

# 打印带颜色的信息
print_info() {
    echo -e "${GREEN}[INFO]${NC} $1"
}

print_warn() {
    echo -e "${YELLOW}[WARN]${NC} $1"
}

print_error() {
    echo -e "${RED}[ERROR]${NC} $1"
}

# 检查并安装ESP-IDF
check_and_install_idf() {
    print_info "检查ESP-IDF环境..."
    
    if [ -z "$IDF_PATH" ]; then
        print_warn "ESP-IDF未检测到，开始安装..."
        
        # 检查是否已安装idf.py
        if ! command -v idf.py &> /dev/null; then
            print_info "安装ESP-IDF工具..."
            
            # 创建tools目录
            mkdir -p tools
            
            # 下载ESP-IDF
            if [ ! -d "tools/esp-idf" ]; then
                print_info "正在克隆ESP-IDF..."
                git clone --recursive https://github.com/espressif/esp-idf.git tools/esp-idf
            fi
            
            # 设置环境变量
            export IDF_PATH=$(pwd)/tools/esp-idf
            
            # 安装ESP-IDF工具
            print_info "安装ESP-IDF工具..."
            cd tools/esp-idf
            ./install.sh esp32s3
            cd ../..
            
            print_info "ESP-IDF安装完成"
        else
            print_info "ESP-IDF工具已安装"
        fi
    else
        print_info "ESP-IDF已检测到: $IDF_PATH"
    fi
    
    # 设置ESP-IDF环境
    if [ -f "$IDF_PATH/export.sh" ]; then
        source $IDF_PATH/export.sh
    fi
}

# 获取版本号
get_version() {
    local version=$(cat main/version.h | grep "define FIRM_VERSION" | awk '{print $3}' | tr -d '"')
    echo $version
}

# 备份原始配置
prepare_build_env() {
    if [ ! -f "$SDKCONFIG_DEFAULTS_FILE" ]; then
        print_error "未找到 $SDKCONFIG_DEFAULTS_FILE，无法生成 sdkconfig"
        exit 1
    fi

    if [ ! -f "$SDKCONFIG_VENDOR_FILE" ]; then
        print_error "未找到 $SDKCONFIG_VENDOR_FILE，无法生成 sdkconfig"
        exit 1
    fi

    # 上次运行被强制中断时，先恢复残留的备份，避免原始配置被覆盖
    if [ -f "$SDKCONFIG_VENDOR_FILE$BACKUP_SUFFIX" ]; then
        print_warn "发现上次运行残留的备份，恢复原始 $SDKCONFIG_VENDOR_FILE"
        mv -f "$SDKCONFIG_VENDOR_FILE$BACKUP_SUFFIX" "$SDKCONFIG_VENDOR_FILE"
    fi
    if [ -f "$SDKCONFIG_FILE$BACKUP_SUFFIX" ]; then
        print_warn "发现上次运行残留的备份，恢复原始 $SDKCONFIG_FILE"
        mv -f "$SDKCONFIG_FILE$BACKUP_SUFFIX" "$SDKCONFIG_FILE"
    fi

    if [ -f "$SDKCONFIG_FILE" ]; then
        cp -f "$SDKCONFIG_FILE" "$SDKCONFIG_FILE$BACKUP_SUFFIX"
        print_info "已备份原始 $SDKCONFIG_FILE"
    fi

    cp -f "$SDKCONFIG_VENDOR_FILE" "$SDKCONFIG_VENDOR_FILE$BACKUP_SUFFIX"
    print_info "已备份原始 $SDKCONFIG_VENDOR_FILE"

    BACKUP_DONE=1
    trap cleanup_build_env EXIT
}

# 恢复原始配置（正常结束或异常退出都会执行）
cleanup_build_env() {
    if [ "$BACKUP_DONE" -ne 1 ]; then
        return 0
    fi

    # 删除本次构建生成的 sdkconfig，避免影响下一次编译
    rm -f "$SDKCONFIG_FILE" "$SDKCONFIG_FILE.old"

    if [ -f "$SDKCONFIG_VENDOR_FILE$BACKUP_SUFFIX" ]; then
        mv -f "$SDKCONFIG_VENDOR_FILE$BACKUP_SUFFIX" "$SDKCONFIG_VENDOR_FILE"
        print_info "已恢复原始 $SDKCONFIG_VENDOR_FILE"
    fi

    if [ -f "$SDKCONFIG_FILE$BACKUP_SUFFIX" ]; then
        mv -f "$SDKCONFIG_FILE$BACKUP_SUFFIX" "$SDKCONFIG_FILE"
        print_info "已恢复原始 $SDKCONFIG_FILE"
    fi
}

# 根据配置名称设置voice目录软链接
setup_voice_directory() {
    local config_name=$(echo $1 | awk -F'.' '{print $NF}')
    print_info "设置voice目录: $config_name"
    
    # 移除现有的voice软链接
    print_info "已移除现有的voice软链接"
    rm -f voice
    
    # 检查是否存在与config_name匹配的voice目录
    local target_voice_dir=""
    
    # 优先级1: 检查voice/{config_name}目录
    if [ -d "$config_name" ]; then
        target_voice_dir="$config_name"
    # 优先级2: 检查voice-{config_name}目录（用于特殊配置如tongshijie）
    elif [ -d "voice-$config_name" ]; then
        target_voice_dir="voice-$config_name"
    # 优先级3: 检查voice-{config_name}/d目录（用于tongshijie的特殊结构）
    elif [ -d "voice-$config_name/d" ]; then
        target_voice_dir="voice-$config_name/d"
    # 优先级4: 默认使用voice/default
    elif [ -d "default" ]; then
        target_voice_dir="default"
    else
        print_warn "未找到适合的voice目录，将使用默认voice目录"
        target_voice_dir="voice"
    fi
    
    # 创建软链接
    if [ -n "$target_voice_dir" ] && [ -d "$target_voice_dir" ]; then
        ln -sf "$target_voice_dir" voice
        print_info "已创建voice软链接指向: $target_voice_dir"
    else
        print_warn "目标voice目录不存在: $target_voice_dir"
    fi
}

# 构建单个配置
build_config() {
    local config_file=$1
    local base_name=$(basename "$config_file")

    # 从 configs/sdkconfig.vendor.demo 解析出厂商名 demo
    local vendor="${base_name#sdkconfig.vendor.}"
    if [ "$vendor" = "$base_name" ]; then
        # 兼容旧命名，例如 configs/sdkconfig.demo
        vendor="${base_name#sdkconfig.}"
        vendor="${vendor#-}"
        vendor="${vendor#.}"
    fi

    if [ -z "$vendor" ] || [ "$vendor" = "$base_name" ]; then
        print_error "无法从配置文件名解析厂商名称: $config_file"
        return 1
    fi

    local merge_name=$(echo "$vendor" | sed "s/\./_/g")

    print_info "=================================="
    print_info "开始构建配置: $vendor"
    print_info "  默认配置: $SDKCONFIG_DEFAULTS_FILE"
    print_info "  厂商配置: $config_file"

    # 1. 将厂商配置放到 CMakeLists.txt 中 SDKCONFIG_DEFAULTS 指定的位置
    if ! cp -f "$config_file" "$SDKCONFIG_VENDOR_FILE"; then
        print_error "复制厂商配置失败: $config_file -> $SDKCONFIG_VENDOR_FILE"
        return 1
    fi
    print_info "已应用厂商配置到 $SDKCONFIG_VENDOR_FILE"

    # 2. 删除旧 sdkconfig，强制按 sdkconfig.defaults + sdkconfig.vendor 重新生成
    #    否则 ESP-IDF 会沿用上一次厂商的 sdkconfig，导致新配置不生效
    rm -f "$SDKCONFIG_FILE" "$SDKCONFIG_FILE.old"

    # 3. 清理构建目录，避免上一个厂商的 CMake/sdkconfig 缓存残留
    if [ -d "build" ]; then
        print_info "清理构建目录(fullclean)..."
        if ! idf.py fullclean; then
            print_warn "idf.py fullclean 失败，直接删除 build 目录"
            rm -rf build
        fi
    fi

    # 4. 依据 SDKCONFIG_DEFAULTS 生成新的 sdkconfig
    print_info "生成新的 sdkconfig..."
    if ! idf.py reconfigure; then
        print_error "生成 sdkconfig 失败: $vendor"
        return 1
    fi

    if [ ! -f "$SDKCONFIG_FILE" ]; then
        print_error "sdkconfig 未生成: $vendor"
        return 1
    fi

    print_info "当前 sdkconfig 中的厂商配置:"
    grep -E '^CONFIG_VENDOR_[A-Z0-9_]+=y$' "$SDKCONFIG_FILE" || true
    grep -E '^CONFIG_VOICE_PATH=' "$SDKCONFIG_FILE" || true

    # 5. 构建项目
    print_info "执行构建..."
    if ! idf.py build; then
        print_error "构建失败: $vendor"
        return 1
    fi

    # 获取版本号
    local version=$(get_version)
    print_info "版本号: $version"

    # 运行merge_all.sh
    print_info "执行merge_all.sh..."
    print_info "Merge name: $merge_name"

    if ! ./merge_all.sh $merge_name; then
        print_error "merge_all.sh执行失败: $merge_name"
        return 1
    fi

    output_dir="images/$version/$merge_name"

    # 创建zip包
    local zip_name="jd-iot-s3_${version}_${merge_name}.zip"
    print_info "创建ZIP包: $zip_name"

    # 创建ZIP文件（先删除旧包，避免残留上一次的文件）
    if ! ( cd "images/$version" && rm -f "$zip_name" && zip -r "$zip_name" "$merge_name" ); then
        print_error "创建ZIP包失败: $zip_name"
        return 1
    fi

    print_info "ZIP包创建完成: $zip_name"
    print_info "输出目录: $output_dir"

    return 0
}

# 主函数
main() {
    print_info "开始构建所有配置..."

    # 检查并安装ESP-IDF
    check_and_install_idf

    # 备份原始配置，并注册退出时恢复
    prepare_build_env

    # 获取所有厂商配置文件
    local config_files=()

    if [ -d "configs" ]; then
        for file in configs/sdkconfig.vendor.*; do
            if [ -f "$file" ]; then
                config_files+=("$file")
                print_info "file: $file"
            fi
        done
    fi

    if [ ${#config_files[@]} -eq 0 ]; then
        print_error "未找到厂商配置文件: configs/sdkconfig.vendor.*"
        exit 1
    fi

    print_info "找到 ${#config_files[@]} 个厂商配置"

    # 构建每个配置
    local success_count=0
    local failed_configs=()

    for config_file in "${config_files[@]}"; do
        if build_config "$config_file"; then
            success_count=$((success_count + 1))
        else
            failed_configs+=("$config_file")
        fi
    done

    # 输出结果
    print_info "=================================="
    print_info "构建完成!"
    print_info "成功: $success_count/${#config_files[@]}"

    if [ ${#failed_configs[@]} -gt 0 ]; then
        print_error "失败的配置:"
        for config in "${failed_configs[@]}"; do
            print_error "  - $config"
        done
        exit 1
    else
        print_info "所有配置构建成功!"
    fi
}

# 执行主函数
main "$@"
