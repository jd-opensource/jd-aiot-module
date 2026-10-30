# -*- coding: utf-8 -*-
"""JOYTOOL 离线截图工具 —— 把每个页面渲染成 PNG，供改造界面时逐页自查排版。

用法：
    python tools_uitest/shot.py                                   # 全部页面，默认 1366x768
    python tools_uitest/shot.py --geometry 1600x1000              # 换窗口尺寸
    python tools_uitest/shot.py --geometry 1366x768 --geometry 1600x1000
    python tools_uitest/shot.py --out D:\\shots serial:debug cloud
    python tools_uitest/shot.py serial:debug@ivory                # 先切配色再截

说明：
    - 只建界面、不碰设备：SerialPage 构造时只枚举串口（_refresh_ports），不打开串口；
      本脚本不点击连接/启动/发送/开启循环/产测这类按钮，所以离线跑不会连设备。
    - 页面名：main（构造后的默认页）、serial:debug|factory|audio|mcu|upgrade、cloud；
      页面名后加 @配色名 表示先切到该配色再截，例如 serial:debug@ivory。
    - 不带页面名时截：全部页面（默认配色）+ 每个其它配色各截默认页与串视页。
      配色多时这一轮图不少（每档尺寸约 2×配色数+7 张），只想快速过一遍就显式传页面名。
    - 窗口会短暂出现在屏幕左上角，截完自动销毁；多个进程同时跑会互相盖住窗口，
      所以脚本用输出目录里的 .lock 文件串行化，后来者最多等 180 秒。
    - 截图先走 Pillow ImageGrab；锁屏/远程会话下 ImageGrab 会抛 "screen grab failed"，
      此时自动退回 Win32 PrintWindow 离屏渲染（两条路都不行则报「离线截图不可用」）。
    - 输出文件名带实际尺寸后缀：serial-debug_1366x768.png；新 main.py 启动即最大化，
      脚本会先退回还原态再摆尺寸，尺寸与请求不符时会打 !!! 提示。
    - 切配色会写 settings.json（main.py 存上次配色用），脚本跑完会把它还原成原样。
"""

import argparse
import ctypes
import os
import sys
import tempfile
import time
import tkinter as tk

# pygame 被 cloud_page 间接导入，默认会往 stdout 打社区横幅；截图输出里不需要它。
os.environ.setdefault("PYGAME_HIDE_SUPPORT_PROMPT", "1")

JOY_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, JOY_DIR)

import main as joy_main  # noqa: E402
import theme  # noqa: E402
from PIL import Image, ImageGrab  # noqa: E402

# 默认输出目录：临时目录下单独一块，避免污染工程。
DEFAULT_OUT_DIR = os.path.join(tempfile.gettempdir(), "joytool-ui-port", "shots")
LOCK_NAME = ".lock"
LOCK_TIMEOUT_S = 180.0
LOCK_POLL_S = 0.3
# 单人操作的默认窗口尺寸：主流笔记本宽度，够看右边界有没有被裁。
DEFAULT_GEOMETRY = "1366x768"
# 切页/切配色后转事件循环多久：够 ttk 重排 + 页面 after 回调跑一轮。
SETTLE_S = 0.5

MAIN_PAGE = "main"
# 串口助手页的五个子标签；_show_view() 认识的键就是这五个。
SERIAL_VIEWS = ("debug", "factory", "audio", "mcu", "upgrade")


def _bootstrap_streams():
    """把 stdout/stderr 切到 UTF-8。

    参数：
        无。
    返回：
        无返回值。
    说明：Windows 控制台默认 GBK，打印 "⇄"/"☁" 这类页面图标会直接抛
        UnicodeEncodeError 把脚本打挂；这里统一按 UTF-8 输出，无法编码的字符替换掉。
    """
    for stream in (sys.stdout, sys.stderr):
        if hasattr(stream, "reconfigure"):
            stream.reconfigure(encoding="utf-8", errors="replace")


def enable_dpi_awareness():
    """开启进程级 DPI 感知，保证 winfo_* 报的尺寸就是物理像素。

    参数：
        无。
    返回：
        无返回值。必须在创建 Tk 根窗口之前调用；新 theme.py 若提供
        enable_dpi_awareness() 就直接用它，否则用本地的兜底实现。
    """
    shared = getattr(theme, "enable_dpi_awareness", None)
    if callable(shared):
        shared()
        return
    if sys.platform != "win32":
        return
    try:
        ctypes.windll.shcore.SetProcessDpiAwareness(1)
    except (AttributeError, OSError):
        pass


# ---------------------------------------------------------------------------
# 截图
# ---------------------------------------------------------------------------
def _print_window(window, width, height):
    """用 PrintWindow 让窗口把自己画到位图上：屏幕抓不到时的兜底。

    参数：
        window: Tk 根窗口（已布局完成）。
        width: 目标位图宽度（物理像素，等于窗口宽）。
        height: 目标位图高度（物理像素，等于窗口高）。
    返回：
        PIL.Image 图像（RGB）。
    说明：远程桌面断开、桌面被锁或会话切换后 ImageGrab 会抛
        `OSError: screen grab failed`，但窗口内容仍在合成器里；PrintWindow 会让窗口把
        当前画面直接渲染进内存 DC，不经过屏幕，因此这种状态下仍能出图。
    """
    from ctypes import wintypes

    class BITMAPINFOHEADER(ctypes.Structure):
        """Windows 位图信息头（BI_RGB、32 位像素）。"""

        _fields_ = [
            ("biSize", wintypes.DWORD),
            ("biWidth", wintypes.LONG),
            ("biHeight", wintypes.LONG),
            ("biPlanes", wintypes.WORD),
            ("biBitCount", wintypes.WORD),
            ("biCompression", wintypes.DWORD),
            ("biSizeImage", wintypes.DWORD),
            ("biXPelsPerMeter", wintypes.LONG),
            ("biYPelsPerMeter", wintypes.LONG),
            ("biClrUsed", wintypes.DWORD),
            ("biClrImportant", wintypes.DWORD),
        ]

    class BITMAPINFO(ctypes.Structure):
        """位图信息：头 + 调色板（BI_RGB 32 位时调色板不用）。"""

        _fields_ = [("bmiHeader", BITMAPINFOHEADER), ("bmiColors", wintypes.DWORD * 3)]

    user32 = ctypes.windll.user32
    gdi32 = ctypes.windll.gdi32

    # 窗口句柄一律按指针声明：64 位下默认 int 返回值会把句柄截断成 32 位。
    user32.GetWindowDC.restype = ctypes.c_void_p
    user32.GetWindowDC.argtypes = [ctypes.c_void_p]
    user32.ReleaseDC.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
    user32.PrintWindow.argtypes = [ctypes.c_void_p, ctypes.c_void_p, wintypes.UINT]
    gdi32.CreateCompatibleDC.restype = ctypes.c_void_p
    gdi32.CreateCompatibleDC.argtypes = [ctypes.c_void_p]
    gdi32.CreateCompatibleBitmap.restype = ctypes.c_void_p
    gdi32.CreateCompatibleBitmap.argtypes = [ctypes.c_void_p, ctypes.c_int, ctypes.c_int]
    gdi32.SelectObject.restype = ctypes.c_void_p
    gdi32.SelectObject.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
    gdi32.DeleteObject.argtypes = [ctypes.c_void_p]
    gdi32.DeleteDC.argtypes = [ctypes.c_void_p]
    gdi32.GetDIBits.argtypes = [ctypes.c_void_p, ctypes.c_void_p, wintypes.UINT, wintypes.UINT,
                                ctypes.c_void_p, ctypes.POINTER(BITMAPINFO), wintypes.UINT]

    hwnd = int(window.winfo_id())
    hdc_window = user32.GetWindowDC(hwnd)
    hdc_mem = gdi32.CreateCompatibleDC(hdc_window)
    bitmap = gdi32.CreateCompatibleBitmap(hdc_window, width, height)
    gdi32.SelectObject(hdc_mem, bitmap)
    try:
        # 第二个参数 2 = PW_RENDERFULLCONTENT：让窗口连同子控件一起渲染（Tk 的界面才完整）。
        if not user32.PrintWindow(hwnd, hdc_mem, 2):
            raise OSError("PrintWindow 返回失败")
        info = BITMAPINFO()
        info.bmiHeader.biSize = ctypes.sizeof(BITMAPINFOHEADER)
        info.bmiHeader.biWidth = width
        info.bmiHeader.biHeight = -height     # 负高度表示自上而下存储，省一次上下翻转。
        info.bmiHeader.biPlanes = 1
        info.bmiHeader.biBitCount = 32
        info.bmiHeader.biCompression = 0      # BI_RGB。
        buffer = ctypes.create_string_buffer(width * height * 4)
        if not gdi32.GetDIBits(hdc_mem, bitmap, 0, height, buffer,
                               ctypes.byref(info), 0):
            raise OSError("GetDIBits 取像素失败")
        return Image.frombuffer("RGBA", (width, height), buffer, "raw", "BGRA", 0, 1).convert("RGB")
    finally:
        gdi32.DeleteObject(bitmap)
        gdi32.DeleteDC(hdc_mem)
        user32.ReleaseDC(hwnd, hdc_window)


def _is_blank(image):
    """判断图像是不是全黑（PrintWindow 偶尔成功返回但没画任何东西）。

    参数：
        image: PIL 图像（RGB）。
    返回：
        True 表示三个通道的最大值都是 0，即整张图纯黑、不可用。
    """
    return all(bound[1] == 0 for bound in image.getextrema())


def grab_window(window):
    """截取窗口画面：先试屏幕抓取，屏幕抓不到时退回离屏渲染。

    参数：
        window: Tk 根窗口（已布局完成）。
    返回：
        (image, how)：image 是 PIL 图像，how 是 "screen" 或 "printwindow"，用于日志说明。
    说明：桌面可用时走 ImageGrab（与肉眼所见一致）；远程桌面断开/锁屏时自动退回
        PrintWindow。两条路都失败时抛 RuntimeError，由调用方统一报「离线截图不可用」。
    """
    x = window.winfo_rootx()
    y = window.winfo_rooty()
    width = window.winfo_width()
    height = window.winfo_height()
    screen_error = None
    try:
        return ImageGrab.grab(bbox=(x, y, x + width, y + height), all_screens=True), "screen"
    except OSError as error:
        # 屏幕抓不到（锁屏/断开会话）：记下原因，改用窗口自己的离屏渲染。
        screen_error = error
    try:
        image = _print_window(window, width, height)
    except OSError as error:
        raise RuntimeError("屏幕抓取失败(%s)，PrintWindow 也失败(%s)" % (screen_error, error))
    if _is_blank(image):
        raise RuntimeError("屏幕抓取失败(%s)，PrintWindow 出图全黑" % (screen_error,))
    return image, "printwindow"


def describe(error):
    """把异常整理成一行可定位的说明：内容 + 抛出位置。

    参数：
        error: 捕获到的异常。
    返回：
        说明字符串，形如 "KeyError('label') @ main.py:83"；没有回溯信息时只给 repr。
    说明：出图失败时要能直接指出改坏了哪一行，光有 repr 里的异常内容不够。
    """
    traceback = error.__traceback__
    frame = None
    while traceback is not None:
        frame = traceback.tb_frame
        traceback = traceback.tb_next
    if frame is None:
        return repr(error)
    return "%r @ %s:%d" % (error, os.path.basename(frame.f_code.co_filename), frame.f_lineno)


# ---------------------------------------------------------------------------
# 并发保护
# ---------------------------------------------------------------------------
def acquire_lock(lock_path):
    """抢占截图锁，保证同一时刻只有一个进程在开窗截图。

    参数：
        lock_path: 锁文件完整路径（放在输出目录里）。
    返回：
        True 表示拿到锁（调用方负责 release_lock）；False 表示等超时，本次不截图。
    """
    deadline = time.monotonic() + LOCK_TIMEOUT_S
    while True:
        try:
            # O_EXCL：目录里已有锁文件说明另一个截图进程正在开窗，退出重试。
            descriptor = os.open(lock_path, os.O_CREAT | os.O_EXCL | os.O_WRONLY)
            os.write(descriptor, str(os.getpid()).encode("ascii"))
            os.close(descriptor)
            return True
        except FileExistsError:
            # 等太久了：多半是别的进程异常退出留下了锁文件，报出来让人处理，不要盲目删。
            if time.monotonic() >= deadline:
                return False
            time.sleep(LOCK_POLL_S)


def release_lock(lock_path):
    """释放截图锁；锁文件不存在时忽略。

    参数：
        lock_path: 锁文件完整路径。
    返回：
        无返回值。
    """
    try:
        os.remove(lock_path)
    except FileNotFoundError:
        pass


# ---------------------------------------------------------------------------
# 页面与配色
# ---------------------------------------------------------------------------
def all_page_specs():
    """列出默认要截的全部页面名（不含 @配色 后缀），用于帮助文本和默认清单。

    参数：
        无。
    返回：
        页面名字符串列表。
    """
    return [MAIN_PAGE] + ["serial:%s" % view for view in SERIAL_VIEWS] + ["cloud"]


def split_spec(spec):
    """把 "serial:debug@light" 拆成页面名和配色名。

    参数：
        spec: 命令行给的页面名，可带 @配色 后缀。
    返回：
        (page, palette)：palette 为 None 表示沿用当前配色。
    """
    page, _, palette = spec.partition("@")
    return page.strip(), (palette.strip() or None)


def validate_spec(spec):
    """检查一个页面名是否认识，不认识时抛 ValueError 说明原因。

    参数：
        spec: 命令行给的页面名，可带 @配色 后缀。
    返回：
        无返回值；页面名不合法时抛 ValueError。
    """
    page, _palette = split_spec(spec)
    # 业务条件：默认页与两个顶层页直接整页截。
    if page == MAIN_PAGE or page in ("serial", "cloud"):
        return
    kind, _, view = page.partition(":")
    # 业务条件：serial:<子标签> 形式，子标签必须在五个已知视图里。
    if kind == "serial" and view in SERIAL_VIEWS:
        return
    raise ValueError("未知页面 %r；可用：%s（页面名后加 @配色名 可先切配色，如 serial:debug@light）"
                     % (spec, " ".join(all_page_specs())))


def palette_names():
    """返回 theme 模块提供的配色名列表。

    参数：
        无。
    返回：
        配色名字符串列表。优先用新接口 theme.palettes()；旧版 theme.py 只有 THEMES
        字典，退回它的键；两者都没有时按深/浅两套兜底。
    """
    for attr in ("palettes", "palette_names"):
        getter = getattr(theme, attr, None)
        if not callable(getter):
            continue
        raw = getter()
        # 新接口可能返回 dict（名 -> 色表）或 [名...]；两种都归一成名字列表。
        items = raw.items() if isinstance(raw, dict) else (raw or [])
        names = []
        for item in items:
            if isinstance(item, (tuple, list)) and item:
                names.append(str(item[0]))
            # 元素是 dict 且带 name 字段时用 name，否则直接转字符串。
            elif isinstance(item, dict):
                names.append(str(item.get("name", "")))
            else:
                names.append(str(getattr(item, "name", item)))
        names = [name for name in names if name]
        if names:
            return names
    table = getattr(theme, "THEMES", None) or getattr(theme, "PALETTES", None)
    if isinstance(table, dict) and table:
        return [str(name) for name in table]
    return ["dark", "light"]


def current_palette():
    """返回 theme 模块当前生效的配色名。

    参数：
        无。
    返回：
        配色名字符串；取不到时返回配色表里的第一个名字。
    """
    for attr in ("current_palette", "current"):
        getter = getattr(theme, attr, None)
        if callable(getter):
            try:
                return str(getter())
            except Exception:
                pass
    value = getattr(theme, "_current", None)
    if value:
        return str(value)
    return palette_names()[0]


def _refresh_after_palette(app, old_snapshot):
    """配色切换后重绘各页控件。

    参数：
        app: JoyToolApp 实例。
        old_snapshot: 切换前的页面颜色快照，供旧版 SerialPage.apply_theme 做旧色 -> 新色映射。
    返回：
        无返回值。
    说明：新版 theme.py 用 retint(widget) 统一重绘（set_palette 只换 ttk 外观），优先走它；
        旧版 theme.py 没有 retint，才逐个页面按 main.py 的老切换流程重刷。
    """
    pages = getattr(app, "_pages", {})
    retint = getattr(theme, "retint", None)
    if callable(retint):
        retint(app)
        return
    apply_style = getattr(theme, "apply_style", None)
    if callable(apply_style):
        apply_style(app)
    chrome = getattr(theme, "apply_window_chrome", None)
    if callable(chrome):
        chrome(app)
    serial_apply = getattr(pages.get("serial"), "apply_theme", None)
    if callable(serial_apply):
        try:
            serial_apply(old_snapshot)
        except TypeError:
            # 新接口可能把参数去掉了：直接无参重刷。
            serial_apply()
    cloud_apply = getattr(pages.get("cloud"), "apply_theme", None)
    if callable(cloud_apply):
        cloud_apply()
    for attr in ("_refresh_sidebar", "_refresh_statusbar"):
        refresh = getattr(app, attr, None)
        if callable(refresh):
            refresh()


def apply_palette(app, name):
    """把界面切到指定配色。

    参数：
        app: JoyToolApp 实例。
        name: 配色名，取自 palette_names()。
    返回：
        实际走到的入口名，用于日志说明。
    说明：新 main.py 的公开入口是 JoyToolApp.apply_theme(name)（换调色板 + 按新色重刷），
        这里按「app.apply_palette -> app.apply_theme -> app.set_palette -> theme 层」的顺序找；
        TODO: 若改造后定了别的公开入口名，改这张候选表即可，不用碰调用点。
    """
    for attr in ("apply_palette", "apply_theme", "set_palette"):
        entry = getattr(app, attr, None)
        if callable(entry):
            entry(name)
            return "app." + attr
    pages = getattr(app, "_pages", {})
    serial = pages.get("serial")
    snapshot = serial.snapshot_palette() if hasattr(serial, "snapshot_palette") else None
    setter = getattr(theme, "set_palette", None)
    setter_name = "set_palette"
    if not callable(setter):
        setter = getattr(theme, "set", None)
        setter_name = "set"
    if not callable(setter):
        raise RuntimeError("theme 模块既没有 set_palette 也没有 set，无法切换配色")
    setter(name)
    _refresh_after_palette(app, snapshot)
    return "theme.%s+重刷" % setter_name


def _call_first(obj, attrs, *args):
    """按顺序找第一个存在的可调用方法并调用。

    参数：
        obj: 目标对象。
        attrs: 候选方法名元组，按优先级排列。
        *args: 传给该方法的参数。
    返回：
        方法的返回值。
    说明：改造中方法名可能改名（如 _show_page -> show_page），用候选链避免脚本直接崩。
    """
    for attr in attrs:
        entry = getattr(obj, attr, None)
        if callable(entry):
            return entry(*args)
    raise AttributeError("%s 没有以下方法之一：%s" % (type(obj).__name__, " / ".join(attrs)))


def current_page_spec(app):
    """把主窗口当前显示状态表示成一个页面名，供 main 页面复位用。

    参数：
        app: JoyToolApp 实例。
    返回：
        页面名，例如 "serial:debug"、"cloud"。串口页要连子标签一起复位，
        否则 main 这张图会停在上一轮最后截的那个子标签上。
    """
    page = getattr(app, "_current_page", None) or "serial"
    serial = getattr(app, "_pages", {}).get("serial")
    view = getattr(serial, "_current_view", None)
    return "serial:%s" % view if page == "serial" and view else page


def goto_page(app, page, default_spec):
    """把界面切到指定页面。

    参数：
        app: JoyToolApp 实例。
        page: 页面名，取值见 all_page_specs()。
        default_spec: 构造完成时的默认页面（含串口子标签），main 页面用它复位。
    返回：
        实际走到的入口名，用于日志说明。
    """
    if page == MAIN_PAGE:
        # 默认页：连子标签一起复位，保证 main 这张图与启动状态一致。
        goto_page(app, default_spec, default_spec)
        return "app._show_page(默认页 %s)" % default_spec
    if page in ("serial", "cloud"):
        _call_first(app, ("_show_page", "show_page"), page)
        return "app._show_page"
    _kind, _, view = page.partition(":")
    _call_first(app, ("_show_page", "show_page"), "serial")
    serial = getattr(app, "_pages", {}).get("serial")
    if serial is None:
        raise RuntimeError("主窗口没有 serial 页，无法切到 %s" % page)
    _call_first(serial, ("_show_view", "show_view"), view)
    return "serial._show_view"


def apply_geometry(app, width, height):
    """把主窗口调到指定像素尺寸。

    参数：
        app: JoyToolApp 实例。
        width: 目标宽度（像素）。
        height: 目标高度（像素）。
    返回：
        实际生效的 (宽, 高)。
    说明：新 main.py 启动即铺满屏幕（state("zoomed")），最大化状态下 geometry 不生效，
        必须先退回还原态再摆尺寸，否则每张图都是屏幕尺寸。
    """
    try:
        app.state("normal")
    except tk.TclError:
        # 窗口管理器没有还原态概念时不折腾，直接摆尺寸。
        pass
    app.geometry("%dx%d+0+0" % (width, height))
    settle(app, SETTLE_S)
    return app.winfo_width(), app.winfo_height()


def snapshot_settings(app_module):
    """记录 settings.json 的原始内容：截图/冒烟会切配色，新 main.py 会顺手写盘。

    参数：
        app_module: main 模块，从中取 SETTINGS_PATH。
    返回：
        (path, content)：path 为 None 表示这个版本不把配色存文件；
        content 为 None 表示文件本来就不存在。
    """
    path = getattr(app_module, "SETTINGS_PATH", None)
    if not path:
        return None, None
    try:
        with open(path, "rb") as handle:
            return path, handle.read()
    except OSError:
        return path, None


def restore_settings(path, content):
    """把 settings.json 恢复成跑之前的样子。

    参数：
        path: settings.json 路径；None 表示不处理。
        content: 原始字节；None 表示原本没有这个文件，恢复时把它删掉。
    返回：
        无返回值。
    说明：截图过程要遍历所有配色，新版本每切一次就写一次盘；不还原会把用户上次选的
        配色改成本次最后一张图用的配色。
    """
    if path is None:
        return
    try:
        # 业务条件：原本没有这个文件，就把截图过程中新建的删掉，不留莫名的设置。
        if content is None:
            if os.path.exists(path):
                os.remove(path)
            return
        with open(path, "wb") as handle:
            handle.write(content)
    except OSError as error:
        print("恢复 settings.json 失败：%s" % describe(error))


def settle(root, seconds):
    """转一段时间事件循环，让 pack/主题切换/after 回调把布局跑稳。

    参数：
        root: Tk 根窗口。
        seconds: 要转多久（秒）。
    返回：
        无返回值。
    """
    root.update_idletasks()
    deadline = time.monotonic() + seconds
    while True:
        root.update()
        if time.monotonic() >= deadline:
            return
        time.sleep(0.02)


# ---------------------------------------------------------------------------
# 命令行
# ---------------------------------------------------------------------------
def parse_geometry(text):
    """解析 "WxH" 尺寸串。

    参数：
        text: 形如 "1366x768" 的尺寸串。
    返回：
        (width, height) 整数元组；格式不对时抛 ValueError。
    """
    parts = text.lower().replace(" ", "").split("x")
    # 业务条件：必须正好两段且都是正整数，否则调用方给参数错误提示。
    if len(parts) != 2 or not all(part.isdigit() for part in parts):
        raise ValueError("几何尺寸应形如 1366x768，收到 %r" % text)
    return int(parts[0]), int(parts[1])


def parse_args(argv):
    """解析命令行参数。

    参数：
        argv: 命令行参数列表（不含脚本名）。
    返回：
        argparse.Namespace：geometry 是尺寸串列表，out 是输出目录，pages 是页面名列表。
    """
    parser = argparse.ArgumentParser(
        prog="shot.py",
        description="JOYTOOL 离线截图：逐页出图，供改造界面时自查排版。",
        epilog="可用页面：%s（可在页面名后加 @配色名，如 serial:debug@light）"
               % " ".join(all_page_specs()),
    )
    parser.add_argument("--geometry", action="append", metavar="WxH",
                        help="窗口尺寸，可给多次；默认 %s" % DEFAULT_GEOMETRY)
    parser.add_argument("--out", metavar="DIR",
                        help="输出目录；默认 %%TEMP%%\\joytool-ui-port\\shots")
    parser.add_argument("pages", nargs="*", metavar="页面名", help="要截的页面；默认截全部")
    return parser.parse_args(argv)


def default_specs():
    """生成默认截图清单：全部页面 + 每个非当前配色补两张。

    参数：
        无。
    返回：
        页面名（可带 @配色）字符串列表。
    """
    specs = all_page_specs()
    now = current_palette()
    for name in palette_names():
        # 当前配色已经在上面截过，只补其它配色，避免同一个画面出两张重名图。
        if name == now:
            continue
        specs.append("%s@%s" % (MAIN_PAGE, name))
        specs.append("serial:debug@%s" % name)
    return specs


# ---------------------------------------------------------------------------
# 主流程
# ---------------------------------------------------------------------------
def main(argv):
    """按页面清单逐页截图，输出到指定目录。

    参数：
        argv: 命令行参数列表（不含脚本名）。
    返回：
        进程退出码：0 全部成功；1 有页面出错；2 参数错误或离线截图不可用。
    """
    _bootstrap_streams()
    args = parse_args(argv)
    try:
        geometries = [parse_geometry(text) for text in (args.geometry or [DEFAULT_GEOMETRY])]
    except ValueError as error:
        print("参数错误：%s" % error)
        return 2
    specs = args.pages or default_specs()
    for spec in specs:
        try:
            validate_spec(spec)
        except ValueError as error:
            print("参数错误：%s" % error)
            return 2

    out_dir = os.path.abspath(args.out or DEFAULT_OUT_DIR)
    os.makedirs(out_dir, exist_ok=True)
    lock_path = os.path.join(out_dir, LOCK_NAME)
    print("输出目录：%s" % out_dir)
    print("页面清单：%s" % " ".join(specs))

    # 先抢锁再开窗：并发的截图进程会互相盖住窗口，截出来是两张页面的叠加图。
    if not acquire_lock(lock_path):
        print("另一个截图进程占用锁超过 %.0f 秒，本次退出；确认没有别的截图在跑后可删除 %s"
              % (LOCK_TIMEOUT_S, lock_path))
        return 2

    saved = 0
    failed = []
    root = None
    settings_path, settings_content = snapshot_settings(joy_main)
    try:
        enable_dpi_awareness()
        app = joy_main.JoyToolApp()
        root = app
        app_title = app.title()
        # 置顶后再截：桌面其它窗口（聊天工具等）盖在上面会混进截图。
        app.attributes("-topmost", True)
        app.lift()
        settle(app, 0.8)
        default_spec = current_page_spec(app)
        print("主窗口：%r 默认页 %s 配色 %s" % (app_title, default_spec, current_palette()))

        initial_palette = current_palette()
        applied_palette = initial_palette
        tried_capture = False
        for width, height in geometries:
            actual_w, actual_h = apply_geometry(app, width, height)
            print("\n=== 请求 %dx%d，实际 %dx%d ===" % (width, height, actual_w, actual_h))
            # 业务条件：窗口管理器没照办（最大化/最小尺寸限制）时明确报出来，
            # 免得文件名写着 1366x768 实际存的是别的尺寸，把人带偏。
            if (actual_w, actual_h) != (width, height):
                print("!! 实际窗口尺寸与请求不一致，文件名按实际尺寸 %dx%d 记录"
                      % (actual_w, actual_h))
            # 同一档尺寸的截图按固定配色顺序走：上一档结束时可能停在别的配色，
            # 这里先复位，保证每档尺寸的默认画面都是启动时的配色。
            if applied_palette != initial_palette:
                apply_palette(app, initial_palette)
                applied_palette = initial_palette
                settle(app, SETTLE_S)
            for spec in specs:
                page, palette = split_spec(spec)
                try:
                    # 业务条件：本条指定了配色且与当前不同，才真的去切一次。
                    if palette and palette != applied_palette:
                        how_palette = apply_palette(app, palette)
                        applied_palette = palette
                        settle(app, SETTLE_S)
                    else:
                        how_palette = "沿用 %s" % applied_palette
                    how_page = goto_page(app, page, default_spec)
                except Exception as error:
                    print("FAIL  %s  切页失败：%s" % (spec, describe(error)))
                    failed.append(spec)
                    continue
                settle(app, SETTLE_S)
                try:
                    image, how = grab_window(app)
                except RuntimeError as error:
                    print("离线截图不可用：%s" % error)
                    # 截图环境不可用时不再逐页硬磕，直接把原因报给使用者。
                    if not tried_capture:
                        return 2
                    failed.append(spec)
                    continue
                tried_capture = True
                name = "%s_%dx%d.png" % (spec.replace(":", "-").replace("@", "-"),
                                         image.width, image.height)
                path = os.path.join(out_dir, name)
                image.save(path)
                saved += 1
                print("%s（%s）尺寸 %dx%d | %s | %s"
                      % (path, "屏幕抓取" if how == "screen" else "离屏渲染",
                         image.width, image.height, how_page, how_palette))
    except Exception as error:
        print("截图流程异常：%s" % describe(error))
        failed.append("流程")
    finally:
        # 无论截图成功与否都要销毁窗口、放锁：锁文件留在盘上会让后面的截图全部等超时。
        if root is not None:
            try:
                root.destroy()
            except tk.TclError:
                pass
        release_lock(lock_path)
        restore_settings(settings_path, settings_content)

    print("\n成功 %d 张，失败 %d 项%s" % (saved, len(failed),
                                   ("：" + " ".join(failed)) if failed else ""))
    return 0 if saved and not failed else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
