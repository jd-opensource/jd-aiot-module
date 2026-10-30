# -*- coding: utf-8 -*-
"""圆角矩形绘制：给自绘控件提供抗锯齿的圆角底。

Tk 画布本身不做抗锯齿，用多边形描点画圆角会在弧线上留下明显阶梯。
这里用 Pillow 以 4 倍超采样渲染，再缩回目标尺寸得到平滑边缘。

性能是这里的重点，分两级缓存：

1. **形状掩码**（灰度图）只跟「宽、高、圆角、描边宽」有关，**和颜色无关**。
   超采样渲染加缩放的代价都在这一步，而尺寸在一套界面里几乎不变，
   所以每种尺寸只算一次，之后一直复用。
2. **成品图片**按「尺寸 + 颜色」缓存。换配色时只需拿现成的掩码把新颜色贴上去，
   省掉了最贵的超采样与缩放。

换配色曾经要 300ms 以上，就是因为每次都把掩码连同颜色一起重算；
拆成两级后，配色切换不再重复生成掩码。
"""

import tkinter as tk

try:
    from PIL import Image, ImageDraw, ImageTk
    _HAS_PIL = True
except ImportError:
    _HAS_PIL = False

SS = 4                  # 超采样倍数：4 倍渲染再缩小，弧线上的锯齿基本消失
MASK_LIMIT = 96         # 形状掩码缓存上限：键是尺寸组合，实际远达不到
PHOTO_LIMIT = 512       # 成品图片缓存上限，超出后按插入顺序淘汰最旧的
CORNER_LIMIT = 64       # 圆角小图缓存上限：只跟圆角与颜色有关，条数极少
# 超过这个面积的矩形改用「矩形 + 四个圆角小图」的画法。大图的瓶颈不在渲染，
# 而在 ImageTk.PhotoImage 要把整张图交给 Tk（实测 0.6M 像素约 6ms），
# 而圆角只有四个角落需要抗锯齿，中间大片纯色用画布矩形画几乎是免费的。
PLATE_AREA = 24000
_ALPHA = 255            # 不透明通道值

_mask_cache = {}        # (宽, 高, 圆角, 描边宽, 是否描边) -> (填充掩码, 描边掩码)
_photo_cache = {}       # (宽, 高, 圆角, 填充色, 描边色, 描边宽) -> PhotoImage
_corner_cache = {}      # (圆角, 填充色, 描边色, 描边宽, 角序号) -> PhotoImage
_points_cache = {}      # (宽, 高, 圆角) -> 多边形顶点，仅供无 Pillow 时使用


def available():
    """是否具备抗锯齿绘制能力。

    返回：
        True 表示装了 Pillow，圆角是平滑的；False 表示退回多边形描点。
    """
    return _HAS_PIL


def _rgb(value):
    """把 "#rrggbb" 转成 (r, g, b) 三元组。

    参数：
        value: 形如 "#1c1c2a" 的颜色字符串。
    返回：
        (红, 绿, 蓝) 整数三元组。
    """
    text = value.lstrip("#")
    return tuple(int(text[index:index + 2], 16) for index in (0, 2, 4))


def _masks(width, height, radius, outline_width, with_outline):
    """取（或生成）某个尺寸组合的形状掩码。

    参数：
        width: 目标宽度（像素）。
        height: 目标高度（像素）。
        radius: 圆角半径（像素）。
        outline_width: 描边宽度（像素）。
        with_outline: 是否需要描边掩码。
    返回：
        (填充掩码, 描边掩码)；不需要描边时第二项为 None。
        掩码是灰度图，只描述形状，和颜色无关，所以换配色后可以直接复用。
    """
    key = (width, height, radius, outline_width, with_outline)
    cached = _mask_cache.get(key)
    if cached is not None:
        return cached
    big_w = max(1, width * SS)
    big_h = max(1, height * SS)
    # 圆角半径不能超过短边的一半，否则 Pillow 画出来会变形。
    span = max(0, min(radius * SS, big_w // 2, big_h // 2))
    line = max(1, int(round(outline_width * SS)))
    # 描边画在盒子内侧，所以整体往里缩半个线宽，控件外沿才不会溢出画布。
    inset = line / 2.0
    box = (inset, inset, big_w - 1 - inset, big_h - 1 - inset)

    fill_big = Image.new("L", (big_w, big_h), 0)
    ImageDraw.Draw(fill_big).rounded_rectangle(box, radius=span, fill=_ALPHA)
    fill_mask = fill_big.resize((width, height), Image.LANCZOS)

    outline_mask = None
    if with_outline:
        # 描边单独一张掩码，合成时贴在填充之上，视觉上等同于带描边的圆角矩形。
        outline_big = Image.new("L", (big_w, big_h), 0)
        ImageDraw.Draw(outline_big).rounded_rectangle(box, radius=span,
                                                      outline=_ALPHA, width=line)
        outline_mask = outline_big.resize((width, height), Image.LANCZOS)

    if len(_mask_cache) >= MASK_LIMIT:
        _mask_cache.clear()
    _mask_cache[key] = (fill_mask, outline_mask)
    return fill_mask, outline_mask


def _photo(canvas, width, height, radius, fill, outline, outline_width):
    """取（或生成）某个圆角底的图片。

    参数：
        canvas: 目标画布，PhotoImage 必须绑定一个 Tk 解释器。
        width: 宽度（像素）。
        height: 高度（像素）。
        radius: 圆角半径（像素）。
        fill: 填充色 "#rrggbb"。
        outline: 描边色 "#rrggbb"；None 表示不描边。
        outline_width: 描边宽度（像素）。
    返回：
        可交给 canvas.create_image 的 PhotoImage；缓存里一直持有引用，不会被回收。
    """
    key = (width, height, radius, fill, outline, outline_width)
    cached = _photo_cache.get(key)
    if cached is not None:
        return cached
    fill_mask, outline_mask = _masks(width, height, radius, outline_width,
                                     outline is not None)
    # 用纯色图加掩码当 alpha 组装，比逐次 paste 合成快：没有描边时更明显。
    image = Image.new("RGBA", (width, height), _rgb(fill) + (0,))
    image.putalpha(fill_mask)
    if outline is not None and outline_mask is not None:
        outline_layer = Image.new("RGBA", (width, height), _rgb(outline) + (0,))
        outline_layer.putalpha(outline_mask)
        image = Image.alpha_composite(image, outline_layer)
    photo = ImageTk.PhotoImage(image, master=canvas)
    if len(_photo_cache) >= PHOTO_LIMIT:
        # dict 保持插入顺序，淘汰最早放进来的那些。
        for stale in list(_photo_cache)[:PHOTO_LIMIT // 4]:
            del _photo_cache[stale]
    _photo_cache[key] = photo
    return photo


def _points(width, height, radius, steps=8):
    """算出圆角矩形的多边形顶点（相对坐标，左上角为原点）。

    参数：
        width: 宽度（像素）。
        height: 高度（像素）。
        radius: 圆角半径（像素）。
        steps: 每个圆角用多少段折线近似，段数越多越圆。
    返回：
        扁平坐标列表 [x0, y0, x1, y1, ...]，可直接交给 create_polygon。
    """
    key = (width, height, radius)
    cached = _points_cache.get(key)
    if cached is not None:
        return cached
    radius = max(0, min(radius, width // 2, height // 2))
    right = width - 1
    bottom = height - 1
    points = []
    # 四个圆角各按四分之一圆弧采样；圆心依次为右上、右下、左下、左上。
    corners = (
        (right - radius, radius, -90.0),          # 右上：从正上方转到正右方
        (right - radius, bottom - radius, 0.0),   # 右下
        (radius, bottom - radius, 90.0),          # 左下
        (radius, radius, 180.0),                  # 左上
    )
    import math
    for center_x, center_y, start in corners:
        for step in range(steps + 1):
            angle = math.radians(start + 90.0 * step / steps)
            points.append(center_x + radius * math.cos(angle))
            points.append(center_y + radius * math.sin(angle))
    result = tuple(points)
    _points_cache[key] = result
    return result


def _corner(canvas, radius, fill, outline, outline_width, index):
    """取（或生成）一个圆角小图，尺寸是「圆角 + 描边宽」的正方形。

    参数：
        canvas: 目标画布。
        radius: 圆角半径（像素）。
        fill: 填充色 "#rrggbb"。
        outline: 描边色 "#rrggbb"；None 表示不描边。
        outline_width: 描边宽度（像素）。
        index: 角序号，0 左上、1 右上、2 右下、3 左下；用来把同一张图旋转出四个角。
    返回：
        PhotoImage。只跟圆角与颜色有关，与矩形大小无关，所以大矩形换配色时
        只需重做四张小图，而不必重做整张大图。
    """
    key = (radius, fill, outline, outline_width, index)
    cached = _corner_cache.get(key)
    if cached is not None:
        return cached
    side = max(2, radius + outline_width)
    fill_mask, outline_mask = _masks(side, side, radius, outline_width,
                                     outline is not None)
    image = Image.new("RGBA", (side, side), _rgb(fill) + (0,))
    image.putalpha(fill_mask)
    if outline is not None and outline_mask is not None:
        layer = Image.new("RGBA", (side, side), _rgb(outline) + (0,))
        layer.putalpha(outline_mask)
        image = Image.alpha_composite(image, layer)
    # 以左上角为基准生成，其余三个角靠旋转得到：省掉三次超采样渲染。
    if index:
        image = image.rotate(-90 * index, expand=False)
    photo = ImageTk.PhotoImage(image, master=canvas)
    if len(_corner_cache) >= CORNER_LIMIT:
        _corner_cache.clear()
    _corner_cache[key] = photo
    return photo


def _draw_plate(canvas, x0, y0, x1, y1, radius, fill, outline, outline_width, tags):
    """用「矩形 + 四个圆角小图」画一个带圆角的矩形。

    参数：
        canvas: 目标画布。
        x0/y0: 左上角坐标。
        x1/y1: 右下角坐标。
        radius: 圆角半径（像素）。
        fill: 填充色 "#rrggbb"。
        outline: 描边色 "#rrggbb"；None 表示不描边。
        outline_width: 描边宽度（像素）。
        tags: 传给画布图元的标签。
    返回：
        创建的图元 id 列表。
    """
    width = int(round(x1 - x0))
    height = int(round(y1 - y0))
    side = max(2, radius + outline_width)
    items = []
    # 中间十字矩形：横向铺满去掉左右圆角，纵向铺满去掉上下圆角。
    items.append(canvas.create_rectangle(x0 + radius, y0, x1 - radius, y1,
                                         fill=fill, outline="", tags=tags))
    items.append(canvas.create_rectangle(x0, y0 + radius, x1, y1 - radius,
                                         fill=fill, outline="", tags=tags))
    # 四个角各贴一张小图；描边只有角上需要，中间的直边用两条细线补。
    corners = ((x0, y0, 0), (x1 - side, y0, 1), (x1 - side, y1 - side, 2),
               (x0, y1 - side, 3))
    for corner_x, corner_y, index in corners:
        photo = _corner(canvas, radius, fill, outline, outline_width, index)
        items.append(canvas.create_image(corner_x, corner_y, image=photo,
                                         anchor="nw", tags=tags))
    if outline is not None:
        line = max(1, outline_width)
        items.append(canvas.create_line(x0 + radius, y0 + line / 2,
                                        x1 - radius, y0 + line / 2,
                                        fill=outline, width=line, tags=tags))
        items.append(canvas.create_line(x0 + radius, y1 - line / 2,
                                        x1 - radius, y1 - line / 2,
                                        fill=outline, width=line, tags=tags))
        items.append(canvas.create_line(x0 + line / 2, y0 + radius,
                                        x0 + line / 2, y1 - radius,
                                        fill=outline, width=line, tags=tags))
        items.append(canvas.create_line(x1 - line / 2, y0 + radius,
                                        x1 - line / 2, y1 - radius,
                                        fill=outline, width=line, tags=tags))
    return items


def draw(canvas, x0, y0, x1, y1, radius, fill, outline=None, outline_width=1, tags=()):
    """在画布上画一个圆角矩形。

    参数：
        canvas: 目标画布。
        x0/y0: 左上角坐标。
        x1/y1: 右下角坐标。
        radius: 圆角半径（像素）。
        fill: 填充色 "#rrggbb"。
        outline: 描边色 "#rrggbb"；None 表示不描边。
        outline_width: 描边宽度（像素）。
        tags: 传给画布图元的标签。
    返回：
        创建的图元 id；尺寸非法（宽或高小于等于 0）时返回 None。
        大矩形返回图元 id 的列表（由多个图元拼成），小控件返回单个 id。
    """
    width = int(round(x1 - x0))
    height = int(round(y1 - y0))
    if width <= 0 or height <= 0:
        return None
    if not _HAS_PIL:
        flat = _points(width, height, radius)
        coords = []
        for index in range(0, len(flat), 2):
            coords.append(x0 + flat[index])
            coords.append(y0 + flat[index + 1])
        if outline:
            return canvas.create_polygon(coords, fill=fill, outline=outline,
                                         width=outline_width, tags=tags)
        return canvas.create_polygon(coords, fill=fill, width=0, tags=tags)
    # 大块面积走分块画法：省掉整张大图的 PhotoImage 转换，换配色时尤其明显。
    if width * height > PLATE_AREA and radius * 2 < min(width, height):
        return _draw_plate(canvas, x0, y0, x1, y1, radius, fill, outline,
                           outline_width, tags)
    photo = _photo(canvas, width, height, radius, fill, outline, outline_width)
    return canvas.create_image(x0, y0, image=photo, anchor="nw", tags=tags)


def clear_cache():
    """清空缓存。

    返回：
        无返回值。形状掩码与颜色无关，这里一并清掉；
        正常换配色不必调用它——颜色变了自然会生成新的成品图片，
        而掩码与小图留着可以省掉最贵的超采样与缩放。
    """
    _mask_cache.clear()
    _photo_cache.clear()
    _corner_cache.clear()
    _points_cache.clear()


def cache_info():
    """当前缓存规模，供性能验证脚本读取。

    返回：
        (形状掩码条数, 成品图片条数, 圆角小图条数) 三元组。
    """
    return len(_mask_cache), len(_photo_cache), len(_corner_cache)
