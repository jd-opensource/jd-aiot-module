#!/bin/bash

set -e

# 定义颜色输出
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
NC='\033[0m' # No Color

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
	local config_name=$(basename "$config_file" | sed 's/sdkconfig//')
#local config_name=$(echo "$config_file" | awk -F'.' '{print $NF}')

    print_info "开始处理 $config_name"
    
    if [ "$config_name" = "" ]; then
        config_name="default"
    else
        config_name=${config_name#-}  # 移除开头的-
        config_name=${config_name#.}  # 移除开头的.
    fi
    
    print_info "开始构建配置: $config_name"
    
    # 备份当前sdkconfig
    if [ -f "sdkconfig" ]; then
        mv sdkconfig sdkconfig.backup
    fi
    
    # 复制配置文件
    cp "$config_file" sdkconfig
   	
	cd voice 
    # 根据config_name设置voice目录软链接
    setup_voice_directory "$config_name"
   	cd - 
    
	# 清理构建
	#idf.py fullclean > /dev/null 2>&1 || true
	idf.py clean
    
    # 构建项目
    print_info "执行构建..."
    idf.py build
    
    if [ $? -ne 0 ]; then
        print_error "构建失败: $config_name"
        return 1
    fi
    
    # 获取版本号
    local version=$(get_version)
    print_info "版本号: $version"
      
    # 运行merge_all.sh
    print_info "执行merge_all.sh..."
	merge_name=$(echo $config_name | sed "s/\./_/g")
	print_info "Merge name: $merge_name"

    ./merge_all.sh $merge_name
    
    if [ $? -ne 0 ]; then
        print_error "merge_all.sh执行失败: $merge_name"
        return 1
    fi

    output_dir="images/$version/$merge_name"

    # 创建zip包
    local zip_name="jd-iot-s3_${version}_${merge_name}.zip"
    print_info "创建ZIP包: $zip_name"
    
    # 复制生成的文件到输出目录
   
    
    # 创建ZIP文件
    cd "images/$version"
    zip -r "$zip_name" "$merge_name"
     
    print_info "ZIP包创建完成: $zip_name"
    
    cd -

    return 0
}

# 主函数
main() {
    print_info "开始构建所有配置..."
    
    # 检查并安装ESP-IDF
    check_and_install_idf
    
    # 获取所有sdkconfig文件
    local config_files=()
    
    # 检查configs目录
    if [ -d "configs" ]; then
        for file in configs/sdkconfig*; do
            if [ -f "$file" ]; then
                config_files+=("$file")
                print_info "file: $file"
            fi
        done
    fi
    print_info "config_files: $config_files"
    
    if [ ${#config_files[@]} -eq 0 ]; then
        print_warn "未找到sdkconfig文件，使用默认sdkconfig"
        # 创建临时默认配置
        if [ -f "sdkconfig" ]; then
            config_files=("sdkconfig")
        else
            print_error "未找到任何sdkconfig文件"
            exit 1
        fi
    fi
    
    print_info "找到 ${#config_files[@]} 个配置文件"
    
    # 构建每个配置
    local success_count=0
    local failed_configs=()
    
    for config_file in "${config_files[@]}"; do
        print_info "=================================="
        print_info "处理配置文件: $config_file"
        
        if build_config "$config_file"; then
            success_count=$((success_count + 1))
        else
            failed_configs+=("$config_file")
        fi
    done
    
    # 恢复原始sdkconfig
    if [ -f "sdkconfig.backup" ]; then
        mv sdkconfig.backup sdkconfig
        print_info "已恢复原始sdkconfig"
    fi
    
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
