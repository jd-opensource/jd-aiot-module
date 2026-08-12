#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""生成 JOYINSIDE 模拟器的应用图标 app.ico (京东蓝底 + 白色对话气泡 + 声波)。

只在打包时用一次, 需要 Pillow。build_exe.bat 会在 app.ico 缺失时自动调用。
"""
import os

from PIL import Image, ImageDraw

BG = (47, 111, 237, 255)      # #2f6fed 京东蓝 (与 UI 主色一致)
BG_DARK = (31, 95, 208, 255)  # 渐变深蓝底
WHITE = (255, 255, 255, 255)
LIGHT = (210, 225, 250, 255)  # 浅蓝 (声波)


def make(size=256):
    img = Image.new("RGBA", (size, size), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    s = size / 256.0
    # 圆角渐变底 (上下两色拼出简易渐变)
    pad = int(12 * s)
    r = int(52 * s)
    d.rounded_rectangle([pad, pad, size - pad, size - pad], radius=r, fill=BG)
    # 底部加深一档 (渐变感)
    d.rounded_rectangle([pad, int(size * 0.62), size - pad, size - pad],
                        radius=r, fill=BG_DARK)
    # 对话气泡 (圆角矩形 + 尾巴)
    bx0, by0, bx1, by1 = 56 * s, 48 * s, 200 * s, 150 * s
    br = int(24 * s)
    d.rounded_rectangle([bx0, by0, bx1, by1], radius=br, fill=WHITE)
    d.polygon([(76 * s, 148 * s), (104 * s, 150 * s), (82 * s, 176 * s)], fill=WHITE)
    # 气泡内三条声波线 (从左到右变短, 模拟语音)
    lw = max(3, int(10 * s))
    d.line([(76 * s, 99 * s), (104 * s, 99 * s)], fill=BG, width=lw, joint="curve")
    d.line([(76 * s, 99 * s), (104 * s, 99 * s)], fill=BG, width=lw)
    # 声波: 短-长-短 三条
    d.line([(72 * s, 92 * s), (92 * s, 92 * s)], fill=BG, width=lw)          # 左短
    d.line([(84 * s, 78 * s), (104 * s, 78 * s)], fill=BG, width=lw)         # 中长
    d.line([(96 * s, 106 * s), (112 * s, 106 * s)], fill=BG, width=lw)       # 右短
    d.line([(84 * s, 78 * s), (104 * s, 78 * s)], fill=BG, width=lw)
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
