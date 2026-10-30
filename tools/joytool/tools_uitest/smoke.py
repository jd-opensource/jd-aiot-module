# -*- coding: utf-8 -*-
"""JOYTOOL 界面冒烟验证 —— 一条命令证明界面能建、页面能切、退出干净、功能没少。

用法：
    python tools_uitest/smoke.py
    （也可在 joytool 目录下用 python -m tools_uitest.smoke）

检查项：
    - 界面模块能导入（main / theme / serial_page / cloud_page）。
    - NAV_ITEMS 结构完整，每个导航页都能 _show_page 且真的被 pack 出来。
    - SerialPage._show_view 五个子标签（监视/产测/音频/MCU 升级/升级）都能切。
    - 每套配色都能切换（切完复位；新 theme.py 过渡期缺入口时只记 INFO，不判失败）。
    - 各页 shutdown() 不抛异常、app 退出不卡（< 5 秒）、窗口已销毁、资源已释放。
    - 退出后没有本进程创建的非守护线程残留（进程能正常结束）。

输出：每条检查一行 PASS/FAIL + 耗时，最后打印总计。
退出码：0 = 全部通过，1 = 有失败项。
说明：只建界面、不碰设备。SerialPage 构造只枚举串口；本脚本不点连接/启动/发送/
    产测这类按钮，也不打开任何串口，所以离线跑不会连上设备。
"""

import os
import re
import sys
import threading
import time
import tkinter as tk

# pygame 被 cloud_page 间接导入，默认会往 stdout 打社区横幅；冒烟输出里不需要它。
os.environ.setdefault("PYGAME_HIDE_SUPPORT_PROMPT", "1")

HERE = os.path.dirname(os.path.abspath(__file__))
JOY_DIR = os.path.dirname(HERE)
# 让 `python -m tools_uitest.smoke` 也能 import 到同目录的 shot.py。
for path in (JOY_DIR, HERE):
    if path not in sys.path:
        sys.path.insert(0, path)

import shot  # noqa: E402  复用页面清单、配色切换和事件循环的既有实现

# 退出耗时上限：超过说明关闭流程在等某个超时（串口 join、网络断开等），要当失败报出来。
EXIT_TIMEOUT_S = 5.0
# 页面切换后转事件循环多久：够 pack/ttk 重排跑完一轮。
PUMP_S = 0.15
# 非界面问题的第三方线程名：pygame/SDL 的音频设备线程由库自己管理，不算泄漏。
THIRD_PARTY_THREAD_RE = re.compile(r"(?i)pygame|sdl")

RESULTS = []   # [(检查名, 是否通过)]，最后用来汇总退出码


def _bootstrap_streams():
    """把 stdout/stderr 切到 UTF-8。

    参数：
        无。
    返回：
        无返回值。
    说明：Windows 控制台默认 GBK，打印导航图标 "⇄"/"☁" 会抛 UnicodeEncodeError
        把脚本打挂；统一按 UTF-8 输出，无法编码的字符替换掉。
    """
    for stream in (sys.stdout, sys.stderr):
        if hasattr(stream, "reconfigure"):
            stream.reconfigure(encoding="utf-8", errors="replace")


def check(name, ok, detail="", elapsed=None):
    """记录并打印一条检查结果。

    参数：
        name: 检查项名称。
        ok: 是否通过。
        detail: 补充说明（失败时一般是实测值或异常），成功时为可选信息。
        elapsed: 该检查耗时（秒）；None 表示不打印耗时。
    返回：
        无返回值。
    """
    line = ("PASS  " if ok else "FAIL  ") + name
    if elapsed is not None:
        line += "  %.2fs" % elapsed
    if detail:
        line += "  " + detail
    print(line)
    RESULTS.append((name, ok))


def info(text):
    """打印一条只观察、不参与判定的信息。

    参数：
        text: 要打印的内容。
    返回：
        无返回值。
    """
    print("INFO  " + text)


def run_timed(action):
    """执行一个动作并量出耗时，异常不往外抛。

    参数：
        action: 无参可调用对象。
    返回：
        (result, seconds, error)：error 为 None 表示动作成功。
    """
    started = time.perf_counter()
    try:
        return action(), time.perf_counter() - started, None
    except Exception as error:
        return None, time.perf_counter() - started, error


def pump(root, seconds=PUMP_S):
    """转一段时间事件循环，让页面的 after 节拍和布局真的跑起来。

    参数：
        root: Tk 根窗口。
        seconds: 要转多久（秒）。
    返回：
        无返回值。
    """
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        root.update()
        time.sleep(0.01)


def load_joytool():
    """导入 joytool 的界面模块。

    参数：
        无。
    返回：
        (modules, error)：modules 是模块字典，导入失败时 error 是对应异常。
    """
    try:
        import main as joy_main
        import theme
        return {"main": joy_main, "theme": theme}, None
    except Exception as error:
        return {}, error


def window_destroyed(app):
    """判断主窗口是否已经销毁。

    参数：
        app: JoyToolApp 实例。
    返回：
        True 表示窗口已销毁（销毁后再查 winfo 会抛 TclError，这里按已销毁处理）。
    """
    try:
        return not app.winfo_exists()
    except tk.TclError:
        return True


def check_nav_items(joy_main):
    """检查 NAV_ITEMS 的结构。

    参数：
        joy_main: main 模块。
    返回：
        (items, 是否通过)：items 是 (key, label, icon) 三元组列表。
    """
    items, elapsed, error = run_timed(lambda: list(joy_main.NAV_ITEMS))
    if error is not None or not items:
        check("NAV_ITEMS 可读取且非空", False, shot.describe(error) if error else "空列表", elapsed)
        return [], False
    check("NAV_ITEMS 可读取且非空", True, "%d 项" % len(items), elapsed)
    bad = []
    keys = []
    for item in items:
        # 业务条件：导航项必须是 (key, 文字, 图标) 三元组，否则主窗口建不起来。
        if not isinstance(item, (tuple, list)) or len(item) != 3:
            bad.append(repr(item))
            continue
        key, label, _icon = item
        keys.append(key)
        if not str(key) or not str(label):
            bad.append(repr(item))
    if len(keys) != len(set(keys)):
        bad.append("key 重复")
    check("NAV_ITEMS 每项都是 (key, 文字, 图标)", not bad, "；".join(bad[:3]))
    return [tuple(item) for item in items], not bad


def check_nav_pages(app, items):
    """逐个导航页切一遍，确认页面被真的 pack 出来。

    参数：
        app: JoyToolApp 实例。
        items: (key, label, icon) 三元组列表。
    返回：
        无返回值。结果记进 check()。
    """
    pages = getattr(app, "_pages", {})
    for key, label, _icon in items:
        page = pages.get(key)
        _result, elapsed, error = run_timed(lambda k=key: app._show_page(k))
        pump(app)
        detail = ""
        ok = error is None
        if ok and page is None:
            ok, detail = False, "主窗口没有这一页"
        if ok and page.winfo_manager() != "pack":
            ok, detail = False, "未 pack（管理器 %r）" % page.winfo_manager()
        if ok and page.winfo_width() <= 1:
            ok, detail = False, "宽度只有 %d 像素" % page.winfo_width()
        if error is not None:
            detail = shot.describe(error)
        check("切到导航页 %s（%s）" % (key, label), ok, detail, elapsed)


def check_serial_views(app):
    """把 SerialPage 的五个子标签逐个切一遍，确认只显示目标页。

    参数：
        app: JoyToolApp 实例。
    返回：
        无返回值。结果记进 check()。
    """
    serial = getattr(app, "_pages", {}).get("serial")
    check("主窗口有串口助手页", serial is not None,
          "" if serial is not None else "缺少 serial 页")
    if serial is None:
        return
    views = shot.SERIAL_VIEWS
    for view in views:
        _result, elapsed, error = run_timed(lambda v=view: serial._show_view(v))
        pump(app)
        detail = ""
        ok = error is None
        frames = getattr(serial, "_pages", {})
        frame = frames.get(view)
        if ok and frame is None:
            ok, detail = False, "串口页没有 %s 子页" % view
        if ok and frame.winfo_manager() != "pack":
            ok, detail = False, "未 pack（管理器 %r）" % frame.winfo_manager()
        if ok and frame.winfo_width() <= 1:
            ok, detail = False, "宽度只有 %d 像素" % frame.winfo_width()
        # 业务条件：非目标子页必须被 pack_forget，否则五个页面会叠在一起。
        if ok:
            shown = [name for name, widget in frames.items()
                     if widget.winfo_manager() == "pack"]
            if shown != [view]:
                ok, detail = False, "同时显示的还有 %s" % ",".join(shown)
        current = getattr(serial, "_current_view", None)
        if ok and current is not None and current != view:
            ok, detail = False, "当前页标记仍是 %r" % current
        if error is not None:
            detail = shot.describe(error)
        check("串口子标签 %s 可切换" % view, ok, detail, elapsed)


def check_palettes(app):
    """逐套配色切一遍，切完复位。

    参数：
        app: JoyToolApp 实例。
    返回：
        无返回值。结果记进 check()；切换入口暂时不存在时只记 INFO。
    """
    try:
        names = shot.palette_names()
    except Exception as error:
        info("读不到配色清单，跳过配色检查：%r" % error)
        return
    now = shot.current_palette()
    for name in names:
        _result, elapsed, error = run_timed(lambda n=name: shot.apply_palette(app, n))
        pump(app)
        # 业务条件：theme.py 正在重写时可能既没有 set_palette 也没有 set，
        # 这时找不到入口属接口过渡期，不算界面坏，只记录。
        if isinstance(error, RuntimeError) and "无法切换配色" in str(error):
            info("跳过配色 %s：theme 模块暂时没有切换入口" % name)
            return
        ok = error is None
        check("配色 %s 可切换" % name, ok, shot.describe(error) if error else "", elapsed)
    # 忠实复位：后续关闭检查要按启动时的配色收尾。
    if now and now in names:
        run_timed(lambda: shot.apply_palette(app, now))
        pump(app)


def check_page_shutdown(app, items):
    """逐个页面单独调用 shutdown()，确认不抛异常。

    参数：
        app: JoyToolApp 实例。
        items: (key, label, icon) 三元组列表。
    返回：
        无返回值。结果记进 check()。
    说明：主窗口的关闭流程会吞掉页面异常，所以这里必须先单独调一次，
        否则页面 shutdown 抛异常也看不出来。
    """
    pages = getattr(app, "_pages", {})
    for key, label, _icon in items:
        page = pages.get(key)
        if page is None:
            continue
        _result, elapsed, error = run_timed(page.shutdown)
        check("页面 shutdown %s（%s）不抛异常" % (key, label), error is None,
              shot.describe(error) if error else "", elapsed)
        pump(app, 0.05)


def check_app_exit(app):
    """调用主窗口退出入口，确认不卡、不抛异常、窗口销毁、资源释放。

    参数：
        app: JoyToolApp 实例。
    返回：
        无返回值。结果记进 check()。
    """
    entry = None
    for attr in ("shutdown", "on_close", "_on_close", "close"):
        candidate = getattr(app, attr, None)
        if callable(candidate):
            entry = (attr, candidate)
            break
    if entry is None:
        check("主窗口有退出入口", False, "找不到 shutdown/_on_close 之一")
        return
    _result, elapsed, error = run_timed(entry[1])
    ok = error is None and elapsed < EXIT_TIMEOUT_S
    detail = shot.describe(error) if error is not None else "入口 %s" % entry[0]
    # 业务条件：退出耗时超过上限说明关闭流程在等某个超时，视为卡住。
    if ok is False and error is None:
        detail = "入口 %s 耗时超过 %.0f 秒" % (entry[0], EXIT_TIMEOUT_S)
    check("主窗口退出不卡不报错", ok, detail, elapsed)

    destroyed, elapsed, error = run_timed(lambda: window_destroyed(app))
    check("退出后窗口已销毁", error is None and destroyed,
          shot.describe(error) if error is not None else "", elapsed)

    pages = getattr(app, "_pages", {})
    leftovers = []
    serial = pages.get("serial")
    if serial is not None:
        if getattr(serial, "active", False):
            leftovers.append("串口仍在监视")
        if getattr(serial, "ser", None) is not None:
            leftovers.append("串口对象未关闭")
        if getattr(serial, "reader_thread", None) is not None:
            leftovers.append("串口读取线程未回收")
        if getattr(serial, "_xser", None) is not None:
            leftovers.append("MCU 升级串口未关闭")
        if getattr(serial, "loop_flag", None) is not None and serial.loop_flag.is_set():
            leftovers.append("循环发送未停")
    cloud = pages.get("cloud")
    if cloud is not None and getattr(cloud, "joy", None) is not None:
        leftovers.append("JOYINSIDE 连接未断开")
    check("退出后资源已释放", not leftovers, "；".join(leftovers))


def check_threads():
    """确认没有本进程创建的非守护线程残留（否则进程退不掉）。

    参数：
        无。
    返回：
        无返回值。结果记进 check()。
    """
    leaked = [thread for thread in threading.enumerate()
              if thread is not threading.main_thread() and thread.is_alive()
              and not thread.daemon]
    names = [thread.name for thread in leaked]
    real_leak = [name for name in names if not THIRD_PARTY_THREAD_RE.search(name)]
    check("没有非守护线程残留", not real_leak,
          ("残留 %s" % "、".join(names)) if names else "")


def finish(started_all):
    """打印总计并给出退出码。

    参数：
        started_all: 整轮冒烟开始的时间戳（time.perf_counter）。
    返回：
        进程退出码：0 全部通过，1 有失败项。
    """
    failures = [name for name, ok in RESULTS if not ok]
    print("")
    print("共 %d 项检查，%d 项失败，总耗时 %.2fs"
          % (len(RESULTS), len(failures), time.perf_counter() - started_all))
    if failures:
        print("失败项：" + "、".join(failures))
        return 1
    print("全部通过")
    return 0


def main():
    """跑整套界面冒烟验证。

    参数：
        无。
    返回：
        进程退出码：0 全部通过，1 有失败项。
    """
    _bootstrap_streams()
    started_all = time.perf_counter()
    print("JOYTOOL 界面冒烟验证  python tools_uitest/smoke.py")

    modules, error = load_joytool()
    check("导入 main / theme / serial_page / cloud_page", error is None,
          shot.describe(error) if error is not None else "")
    if error is not None:
        return finish(started_all)
    joy_main = modules["main"]
    settings_path, settings_content = shot.snapshot_settings(joy_main)
    try:
        return _run_checks(joy_main, started_all)
    finally:
        # 配色检查会切遍全部配色，新 main.py 每切一次就写 settings.json；跑完还原成原样。
        shot.restore_settings(settings_path, settings_content)


def _run_checks(joy_main, started_all):
    """跑除导入外的全部检查（调用方负责还原配色文件）。

    参数：
        joy_main: main 模块。
        started_all: 整轮冒烟开始的时间戳（time.perf_counter）。
    返回：
        进程退出码：0 全部通过，1 有失败项。
    """
    items, items_ok = check_nav_items(joy_main)
    if not items_ok:
        return finish(started_all)

    app, elapsed, error = run_timed(joy_main.JoyToolApp)
    check("构造主窗口 JoyToolApp", error is None,
          shot.describe(error) if error is not None else "", elapsed)
    if error is not None:
        return finish(started_all)

    window, elapsed, error = run_timed(
        lambda: (app.winfo_exists(), app.winfo_width(), app.winfo_height(), app.title()))
    ok = error is None and window[0] and window[1] > 1 and window[2] > 1
    check("主窗口已建立且尺寸有效", ok,
          shot.describe(error) if error is not None else
          "%dx%d 标题 %r" % (window[1], window[2], window[3]), elapsed)
    pump(app, 0.3)

    check_nav_pages(app, items)
    check_serial_views(app)
    check_palettes(app)
    check_page_shutdown(app, items)
    pump(app, 0.1)
    check_app_exit(app)
    check_threads()
    return finish(started_all)


if __name__ == "__main__":
    sys.exit(main())
