#!/usr/bin/env python3

import os
from pathlib import Path


if __name__ == '__main__':
    # 当前运行目录
    current_dir = Path.cwd()

    print("当前目录:", current_dir)
    print("-------------------")

    # 查找当前目录下的 flac 文件，不递归子目录
    file_list = [
        file for file in current_dir.iterdir()
        if file.is_file() and file.suffix.lower() == ".flac"
    ]

    file_list.sort()

    if not file_list:
        print("当前文件夹下没有找到 .flac 文件")
    else:
        for file in file_list:
            file_size = file.stat().st_size
            print("name: %s" % file.name)
            print("size: %d bytes" % file_size)
            print()
