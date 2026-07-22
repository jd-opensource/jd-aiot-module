#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""生成串口监视器的应用图标 app.ico (终端风格: 深底 + 亮绿 >_ 光标)。

只在打包时用一次, 需要 Pillow。build_exe.bat 会在 app.ico 缺失时自动调用。
"""
import os

from PIL import Image, ImageDraw

BG = (30, 30, 30, 255)        # #1e1e1e 与工具深色底一致
FRAME = (60, 60, 60, 255)     # 细边框
GREEN = (46, 158, 79, 255)    # #2e9e4f 醒目绿 (与"发送"按钮同色)


def make(size=256):
    img = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    s = size / 256.0
    # 圆角深底
    pad = int(12 * s)
    r = int(46 * s)
    d.rounded_rectangle([pad, pad, size - pad, size - pad], radius=r,
                        fill=BG, outline=FRAME, width=max(1, int(4 * s)))
    lw = max(2, int(26 * s))
    # 命令提示符 ">" (粗折线, 圆角接头)
    d.line([(72 * s, 74 * s), (150 * s, 132 * s), (72 * s, 190 * s)],
           fill=GREEN, width=lw, joint="curve")
    # 光标 "_"
    d.line([(150 * s, 188 * s), (196 * s, 188 * s)], fill=GREEN, width=lw)
    return img


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    out = os.path.join(here, "app.ico")
    base = make(256)
    sizes = [(16, 16), (24, 24), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)]
    base.save(out, format="ICO", sizes=sizes)
    print("生成:", out)


if __name__ == "__main__":
    main()
