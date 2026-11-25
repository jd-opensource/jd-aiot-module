"""JOYTOOL Windows 真窗口冒烟测试。默认离线；只有 --com44 才查一次设备版本。

使用标准库直接驱动测试进程的原生控件，不读取现有凭据或用户命令表。
运行：python -X utf8 tests/windows_smoke.py [--exe PATH] [--lines 25000] [--com44]
"""
import argparse
import ast
import ctypes as ct
from ctypes import wintypes as wt
import json
import os
from pathlib import Path
import subprocess
import tempfile
import time

# 安全门：测试使用断言核对端口、复位和发送内容；优化模式下禁止启动测试。
if not __debug__:
    raise SystemExit('不要用 -O 运行窗口测试，必须保留全部验证。')

ROOT = Path(__file__).resolve().parents[1]  # 固定测试数据和默认构建目录。
USER = ct.WinDLL("user32", use_last_error=True)
LPARAM = ct.c_ssize_t  # 64 位窗口消息参数，不能用 ctypes 默认的 int。
ENUM = ct.WINFUNCTYPE(wt.BOOL, wt.HWND, LPARAM)


def api(name, result, *args):
    """按 name、result 和 args 声明 Win32 函数，返回可调用对象。"""
    fn = getattr(USER, name)
    fn.restype, fn.argtypes = result, list(args)
    return fn


enum_windows = api("EnumWindows", wt.BOOL, ENUM, LPARAM)
enum_children = api("EnumChildWindows", wt.BOOL, wt.HWND, ENUM, LPARAM)
visible = api("IsWindowVisible", wt.BOOL, wt.HWND)
get_parent = api("GetParent", wt.HWND, wt.HWND)
get_owner = api("GetWindowThreadProcessId", wt.DWORD, wt.HWND, ct.POINTER(wt.DWORD))
get_class = api("GetClassNameW", ct.c_int, wt.HWND, wt.LPWSTR, ct.c_int)
get_label = api("GetWindowTextW", ct.c_int, wt.HWND, wt.LPWSTR, ct.c_int)
get_id = api("GetDlgCtrlID", ct.c_int, wt.HWND)
send = api("SendMessageTimeoutW", LPARAM, wt.HWND, wt.UINT, wt.WPARAM, LPARAM, wt.UINT, wt.UINT, ct.POINTER(LPARAM))
post = api("PostMessageW", wt.BOOL, wt.HWND, wt.UINT, wt.WPARAM, LPARAM)


def windows(parent=None):
    """返回 parent 下全部子控件；parent 为空时只枚举顶层窗口。"""
    items = []  # 本次枚举返回的窗口句柄。
    callback = ENUM(lambda hwnd, _: items.append(hwnd) is None)
    if parent is None:
        enum_windows(callback, 0)
    else:
        enum_children(parent, callback, 0)
    return items


def owner(hwnd):
    """返回 hwnd 的进程编号，用于限定自动化范围。"""
    pid = wt.DWORD()
    get_owner(hwnd, ct.byref(pid))
    return pid.value


def label(hwnd, class_name=False):
    """返回 hwnd 的标题或类名；class_name 用于选择类名。"""
    buf = ct.create_unicode_buffer(256)
    (get_class if class_name else get_label)(hwnd, buf, len(buf))
    return buf.value


def msg(hwnd, message, w=0, l=0):
    """向 hwnd 发送 message(w,l) 并返回结果；窗口超时直接失败，不重复写入。"""
    result = LPARAM()
    if not send(hwnd, message, w, l, 2, 2500, ct.byref(result)):
        raise TimeoutError(f"窗口无响应，消息 {message:#x}")
    return result.value


def contents(hwnd):
    """读取 hwnd 当前的真实输入值，RichEdit 日志不按固定长度截断。"""
    buf = ct.create_unicode_buffer(msg(hwnd, 14) + 2)
    msg(hwnd, 13, len(buf), ct.addressof(buf))
    return buf.value


def set_text(hwnd, value):
    """向 hwnd 填入 value 后立即核对，防止错发测试内容。"""
    buf = ct.create_unicode_buffer(value)
    msg(hwnd, 12, 0, ct.addressof(buf))
    assert contents(hwnd) == value


def one(items, description):
    """从 items 返回唯一匹配，无法唯一确定 description 时中止。"""
    rows = list(items)
    if len(rows) != 1:
        raise AssertionError(f"{description}：应有一个，实际 {len(rows)} 个")
    return rows[0]


def control(root, name, cls="Button"):
    """在 root 内定位名称为 name、类名为 cls 的可见控件。"""
    return one((w for w in windows(root) if visible(w) and label(w, True).lower() == cls.lower() and label(w) == name), name)


def click(root, name):
    """点击 root 内的指定按钮 name，不向全桌面发送输入。"""
    msg(control(root, name), 0xF5)


def wait_for(check, description, seconds=12):
    """在 seconds 内等待 check 返回真值；超时报出 description。"""
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        value = check()
        if value:
            return value
        time.sleep(0.08)
    raise TimeoutError(description)


def monitor_log(root):
    """返回 root 的串口监视日志框；隐藏页面的输入框不参与匹配。"""
    return one((w for w in windows(root) if visible(w) and 'richedit' in label(w, True).lower()), '串口日志')


def check_version(root, home):
    """只通过 root 的 COM44 发送一次 0103，核对 home 下日志；不复位、不循环、不重试。"""
    row = get_parent(control(root, '连接时复位'))
    assert msg(control(row, '连接时复位'), 0xF0) == 0, '连接时复位必须关闭'
    values = [contents(w) for w in windows(row) if visible(w) and label(w, True).lower() == 'combobox']
    assert sorted(values) == ['115200', 'COM44'], ('串口或波特率不符', values)
    free = get_parent(control(root, '串口发送', 'Static'))
    assert msg(control(free, 'HEX'), 0xF0) == 1 and msg(control(free, '加\\r\\n'), 0xF0) == 0
    set_text(one((w for w in windows(free) if label(w, True).lower() == 'edit'), '自由发送输入框'), '41 54 00 01 01 03 00 00 9A')
    click(row, '连接')
    log = monitor_log(root)
    wait_for(lambda: '已连接 COM44' in contents(log), 'COM44 未连接')
    click(free, '发送')
    def version_line():
        return next((line for line in contents(log).splitlines() if line.startswith('DEV-RX>') and '0x8103 获取版本 len=' in line), '')
    response = wait_for(version_line, '版本回包未显示')
    click(row, '断开')
    disk = one((home/'logs').glob('serial-*.log'), '串口日志文件').read_text(encoding='utf-8')
    raw, detail = response.removeprefix('DEV-RX> ').split('  | ', 1)  # 屏幕显示的完整协议帧和命令表解码结果。
    frame = bytes.fromhex(raw)  # 按 AT 头中的大端长度取版本正文，最后一字节另校验。
    size = int.from_bytes(frame[6:8], 'big')  # 不把校验字节算作版本字符。
    assert frame[:6] == bytes.fromhex('41 54 00 01 81 03') and len(frame) == 9 + size
    assert frame[-1] == sum(frame[:-1]) & 0xff
    assert detail == f'0x8103 获取版本 len={size} = "{frame[8:-1].decode("ascii")}"'
    assert contents(log).count(response) == disk.count('>>> '+response) == 1
    assert disk.count('已连接 COM44') == 1 and disk.count('PC-TX>') == 1
    print('COM44:', response)


def check_log_write_failure(root, home):
    """用 root 监视随机假端口并锁 home 内日志尾部；检查断开后的屏幕告警和原文件。"""
    import msvcrt
    import uuid
    row = get_parent(control(root, '连接时复位'))  # 串口配置所在行。
    combo = one((w for w in windows(row) if label(w, True).lower() == 'combobox' and contents(w) != '115200'), '端口框')
    port = 'JOYTOOL_ABSENT_' + uuid.uuid4().hex  # 不使用任何真实串口名称。
    value = ct.create_unicode_buffer(port)  # 把假端口写入测试窗口并回读核对。
    index = msg(combo, 0x143, 0, ct.addressof(value))  # CB_ADDSTRING 返回新候选的索引。
    assert index >= 0 and msg(combo, 0x14e, index) == index
    assert contents(combo) == port and msg(control(row, '连接时复位'), 0xf0) == 0
    click(row, '连接')
    log = monitor_log(root)  # 测试进程的监视文本框。
    wait_for(lambda: port in contents(log), '未显示等待假端口')
    path = one((home/'logs').glob('serial-*.log'), '隔离目录内的串口日志')  # 唯一会话文件。
    click(root, '清屏')
    click(root, '暂停')
    click(root, '保存')  # 命令表没有改动，只产生本地保存提示。
    wait_for(lambda: '>>> 命令已保存' in path.read_text(encoding='utf-8'), '暂停时本地提示没有写入会话')
    assert '命令已保存' not in contents(log)
    click(root, '继续')
    wait_for(lambda: '命令已保存' in contents(log), '恢复后未显示保存提示')
    fixture = home/'回放来源.txt'  # 正文故意带设备及工具前缀，不能据此决定是否写盘。
    fixture.write_text('I [probe] UNIQUE-BODY\n>>> PC-TX> OFFLINE-ONLY\n', encoding='utf-8')
    for expected in (1, 2):  # 同一文件连续导入两次，每次只记录完成提示。
        choose_file(root, '打开日志', fixture)
        wait_for(lambda: path.read_text(encoding='utf-8').count('>>> ▤ 已读取 回放来源.txt (2 行)') == expected, '回放完成提示漏记或重复')
        wait_for(lambda: contents(log).count('▤ 已读取 回放来源.txt (2 行)') == expected, '屏幕回放次数不符')
    original = path.read_bytes()  # 加锁前确认每条本地提示和回放正文的归属。
    assert contents(log).count('命令已保存') == original.decode().count('>>> 命令已保存') == 1
    assert contents(log).count('UNIQUE-BODY') == contents(log).count('OFFLINE-ONLY') == 2
    assert b'UNIQUE-BODY' not in original and b'OFFLINE-ONLY' not in original
    assert port.encode() in original
    with path.open('r+b', buffering=0) as reader:  # 不修改文件；只阻止程序在原文件末尾追加。
        reader.seek(0, 2)
        msvcrt.locking(reader.fileno(), msvcrt.LK_NBLCK, 4096)
        try:
            click(row, '断开')
            wait_for(lambda: '共有 1 行未确认写入串口日志文件' in contents(log), '缺少停止记录时的文件缺行汇总')
        finally:
            msvcrt.locking(reader.fileno(), msvcrt.LK_UNLCK, 4096)
    screen = contents(log)  # 用户实际可见的顺序与告警次数。
    assert screen.count('写入串口日志失败') == 1 and '=== 已停止监视 ===' in screen
    assert path.read_bytes() == original
    wait_for(lambda: any(label(w,True).lower() == 'static' and path.name in label(w) and '未连接' in label(w) for w in windows(root)), '停止后状态栏没有保留上次文件名')
    assert any(label(w,True).lower() == 'edit' and '未在记录日志' in contents(w) for w in windows(root))
    click(root, '保存')  # 没有活动会话时仍显示提示，不能往上次文件追加。
    wait_for(lambda: contents(log).count('命令已保存') == 2, '停止监视后的提示未显示')
    assert path.read_bytes() == original
    print('MON 归属：暂停时写文件、继续后显示；两次回放只归档完成提示，停止后保留路径且不再写入')
    print('串口日志：临时文件被锁时，窗口显示一次写入失败和停止缺行数，原文件不变（无设备）')


def choose_file(root, button, path):
    """点击 root 的 button，通过本进程的系统文件选择框选中 path。"""
    assert post(control(root, button), 0xF5, 0, 0)
    dialog = wait_for(lambda: next((w for w in windows() if owner(w) == owner(root) and visible(w) and label(w, True) == '#32770'), None), '未打开文件对话框')
    value = ct.create_unicode_buffer(str(path))  # WM_SETTEXT 只向当前对话框的文件名输入框填入绝对路径。
    confirm = one((w for w in windows(dialog) if get_id(w) == 1 and label(w, True).lower() == 'button'), '打开')  # 仅本次测试的打开按钮。
    enabled = api('IsWindowEnabled', wt.BOOL, wt.HWND)  # 系统完成目录初始化后才提交。
    stable_since = None  # 文件名持续匹配的起始时刻；后台切换目录可能清空已填文字。
    def ready():
        """尚未提交时填入测试文件名；返回输入稳定且确认按钮可用的状态。"""
        nonlocal stable_since
        field = next((w for w in windows(dialog) if get_id(w) == 1148 and visible(w) and label(w, True).lower() == 'edit'), None)  # 目录初始化期间输入框可能重建。
        if not field:  # 系统尚未创建文件名框，不操作其它控件。
            stable_since = None
            return False
        if contents(field) != str(path):  # 系统可能在 WM_SETTEXT 返回前就清空输入，下一次读回才确认。
            msg(field, 12, 0, ct.addressof(value))
            stable_since = None
            return False
        if stable_since is None:  # 第一次读到目标路径，给系统目录初始化留出完成时间。
            stable_since = time.monotonic()
        return enabled(confirm) and time.monotonic() - stable_since >= 0.4
    wait_for(ready, '文件名未稳定，未提交打开请求')
    assert post(confirm, 0xF5, 0, 0)
    try:
        wait_for(lambda: not visible(dialog), '文件对话框未接受已填入的路径')
    except TimeoutError:
        if owner(dialog) == owner(root) and visible(dialog):  # 仅关闭此测试所属的未完成对话框，不尝试第二次提交。
            post(dialog, 16, 0, 0)
        raise


def check_replay(root, home, count):
    """把 count 行合成日志写入 home，再通过 root 的系统文件选择框导入并检查首尾。"""
    fixture = home/'offline.log'
    endings = ('\r', '\n', '\r\n', '\v', '\f', '\x1c', '\x1d', '\x1e', '\x85', '\u2028', '\u2029')  # 覆盖 Python splitlines 的全部行尾与 CRLF。
    with fixture.open('w', encoding='utf-8', newline='') as handle:
        for index in range(count):
            handle.write(f'I [TEST] {index:07} 中文😀 payload' + endings[index % len(endings)])
    choose_file(root, '打开日志', fixture)
    start = time.monotonic()
    log = monitor_log(root)
    wait_for(lambda: f'已读取 offline.log ({count} 行)' in contents(log), '回放未完成', 90)
    lines = contents(log).splitlines()
    assert len(lines) == min(count+1, 100000)
    start_index = max(0, count+1-100000)  # 完成提示也占一行，容量不足时最旧正文被淘汰。
    assert all(text == f'I [TEST] {index:07} 中文😀 payload' for index, text in enumerate(lines[:-1], start_index)), '回放正文、顺序或 Unicode 字符发生变化'
    print(f'回放 {count} 行，保留 {len(lines)} 行，耗时 {time.monotonic()-start:.2f}s')


def check_tts_inputs(root):
    """在 root 的未连接云页验证四组 TTS 参数可手填且保留候选列表；不调用合成。"""
    class ComboInfo(ct.Structure):
        # 系统提供真实的编辑区和弹出列表句柄，不凭截图猜测下拉高度。
        _fields_ = [('size', wt.DWORD), ('item', wt.RECT), ('button', wt.RECT), ('state', wt.DWORD),
                    ('combo', wt.HWND), ('editor', wt.HWND), ('listing', wt.HWND)]

    get_info = api('GetComboBoxInfo', wt.BOOL, wt.HWND, ct.POINTER(ComboInfo))
    get_client = api('GetClientRect', wt.BOOL, wt.HWND, ct.POINTER(wt.RECT))
    top = get_parent(control(root, '音色', 'Static'))
    bottom = get_parent(control(root, '情绪', 'Static'))
    # 只读取 Python 参照中的纯字典，不执行其模块，也不加载凭据。
    tree = ast.parse((ROOT.parent/'joytool'/'cloud_page.py').read_text(encoding='utf-8'))
    table = next(ast.literal_eval(node.value) for node in tree.body if isinstance(node, ast.Assign)
                 and any(isinstance(target, ast.Name) and target.id == 'TIMBRES' for target in node.targets))
    voices = [f'{name} ({voice_id})' for voice_id, name in table.items()]
    # 候选数用于区分同一行的两个下拉框；音色表还有动态添加项，不依赖固定顺序。
    for group, expected_count, custom in [(top, None, '自定义 (123456)'), (top, 4, '44100'),
                                          (bottom, 11, '1.5'), (bottom, 7, '8')]:
        candidates = [w for w in windows(group) if label(w, True).lower() == 'combobox' and visible(w)]
        combo = one((w for w in candidates if (msg(w, 0x146) > 11 if expected_count is None else msg(w, 0x146) == expected_count)), custom)
        # 输入必须发生在系统自带的编辑子框，而非修改 ComboBox 的选项充当手输。
        editor = one((w for w in windows(combo) if label(w, True).lower() == 'edit'), 'TTS 参数输入框 '+custom)
        original = msg(combo, 0x147)  # CB_GETCURSEL：恢复原来选中的候选。
        before = contents(combo)
        if expected_count is None:  # 未联网的初始音色列表要与参照逐项同序，不只比数量。
            actual = []
            for index in range(msg(combo, 0x146)):
                chars = msg(combo, 0x149, index)  # CB_GETLBTEXTLEN：UTF-16 码元数。
                item = ct.create_unicode_buffer(chars + 1)
                msg(combo, 0x148, index, ct.addressof(item))  # CB_GETLBTEXT。
                actual.append(item.value)
            assert actual == voices and before == '小犀 (40228)'
        assert original >= 0
        msg(combo, 0x14F, 1)  # CB_SHOWDROPDOWN：检查原生下拉窗本身确实可展开和浏览。
        try:
            info = ComboInfo(size=ct.sizeof(ComboInfo))
            assert get_info(combo, ct.byref(info)) and info.editor == editor
            assert visible(info.listing) and msg(combo, 0x157)  # CB_GETDROPPEDSTATE。
            rect = wt.RECT()
            assert get_client(info.listing, ct.byref(rect))
            assert rect.bottom - rect.top >= 2 * msg(combo, 0x154, 0), ('下拉列表不足两行', custom, rect.bottom)
        finally:
            msg(combo, 0x14F, 0)
        set_text(editor, custom)
        assert contents(combo) == custom
        assert msg(combo, 0x14E, original) == original and contents(combo) == before
    print('TTS 四组参数：手动输入、候选选择和回读通过（未连接）')


def check_cloud_credentials(root, home):
    """用 home 下仅供测试的七字段配置验证 root 云页，不点击连接或使用真实服务。"""
    file = home/'credentials.json'
    keys = ('accessKeyID', 'accessKeySecret', 'appId', 'vendorId', 'sn', 'botId', 'deviceToken')
    seed = {key: f'fixture-{key}' for key in keys}
    extra = {'offline-extension': {'label': '测试保留', 'revision': 7}}
    assert not file.exists(), '首次显示云页不应擅自创建凭据文件'
    file.write_text(json.dumps({'joyinside': {**seed, **extra}}, ensure_ascii=False), encoding='utf-8')
    click(root, '显示凭据')
    click(root, '重新加载')
    body = get_parent(control(root, 'accessKeyID', 'Static'))
    edits = [w for w in windows(body) if label(w, True).lower() == 'edit']
    fields = {key: one((w for w in edits if contents(w) == seed[key]), key) for key in keys}
    saved = {key: f'离线-{key}-A' for key in keys}
    for key in keys:
        set_text(fields[key], '  '+saved[key]+'  ')
    click(root, '保存凭据')
    expected = {'joyinside': {**saved, **extra}}
    assert json.loads(file.read_text(encoding='utf-8')) == expected, '七个字段或扩展字段未正确保存'
    click(root, '重新加载')
    assert all(contents(fields[key]) == saved[key] for key in keys), '重载没有恢复保存值'
    set_text(fields['sn'], '尚未保存的设备编号')
    click(root, '隐藏凭据')
    click(root, '显示凭据')
    assert contents(fields['sn']) == '尚未保存的设备编号'
    # 只锁定本测试文件，阻止替换/写入；验证失败时 UI 和已有文件都保留原值。
    kernel = ct.WinDLL('kernel32', use_last_error=True)
    kernel.CreateFileW.argtypes = (wt.LPCWSTR, wt.DWORD, wt.DWORD, ct.c_void_p, wt.DWORD, wt.DWORD, wt.HANDLE)
    kernel.CreateFileW.restype = wt.HANDLE
    kernel.CloseHandle.argtypes = (wt.HANDLE,)
    locked = kernel.CreateFileW(str(file), 0x80000000, 1, None, 3, 0x80, None)
    assert locked and locked != ct.c_void_p(-1).value
    try:
        assert post(control(root, '保存凭据'), 0xF5, 0, 0)  # 模态错误框由此进程处理，异步点击避免等待调用返回。
        dialog = wait_for(lambda: next((w for w in windows() if owner(w) == owner(root) and visible(w)
                                        and label(w, True) == '#32770' and label(w) == '保存失败'), None), '未显示保存失败对话框')
        assert json.loads(file.read_text(encoding='utf-8')) == expected
        assert post(dialog, 16, 0, 0)  # 只关闭已验证标题与所属 PID 的错误对话框。
        wait_for(lambda: not visible(dialog), '保存错误框未关闭')
        assert contents(fields['sn']) == '尚未保存的设备编号'
        click(root, '清除 botId')
        assert contents(fields['botId']) == saved['botId'], '保存被拒时，不能清空输入框或声称已经清除'
        wait_for(lambda: any(visible(w) and '清除 botId 失败' in label(w) for w in windows(root)), '没有显示清除失败状态')
        assert json.loads(file.read_text(encoding='utf-8')) == expected
    finally:
        kernel.CloseHandle(locked)
    click(root, '清除 botId')
    wait_for(lambda: contents(fields['botId']) == '', '成功清除后没有更新 botId 输入框')
    expected['joyinside']['botId'] = ''
    assert json.loads(file.read_text(encoding='utf-8')) == expected
    assert contents(fields['sn']) == '尚未保存的设备编号', '清除 botId 不应影响其他字段的未保存输入'
    expected['joyinside']['appId'] = 731
    file.write_text(json.dumps(expected, ensure_ascii=False), encoding='utf-8')
    click(root, '重新加载')
    assert contents(fields['appId']) == '731' and contents(fields['sn']) == saved['sn'], '数字 appId 不应导致其他字段恢复默认'
    click(root, '隐藏凭据')
    print('云页凭据：保存、重载、折叠保留输入、写入受阻及清除重试通过（仅测试文件）')


def check_ini_rows(root, original_count, expected):
    """检查 root 中原有 original_count 行之后的 expected 各行；用表格导航键只读回选中行，不触发发送。"""
    table = one((w for w in windows(root) if visible(w) and label(w, True).lower() == 'syslistview32'), '命令表')
    assert msg(table, 0x1004) == original_count + len(expected)  # LVM_GETITEMCOUNT：追加而不是覆盖。
    top = get_parent(control(root, '发送本行'))  # 数据、HEX、循环所在编辑行；不点击发送按钮。
    bottom = get_parent(control(root, '删除'))  # 备注和延时所在编辑行。
    for offset, row in enumerate(reversed(expected)):
        msg(table, 0x100, 0x26 if offset else 0x23)  # WM_KEYDOWN：首次 End 选末行，之后 Up 向上检查。
        assert msg(table, 0x100c, -1, 2) == original_count + len(expected) - 1 - offset  # 实际选中行号。
        assert contents(one((w for w in windows(top) if label(w, True).lower() == 'edit'), '数据')) == row['data']
        assert sorted(contents(w) for w in windows(bottom) if label(w, True).lower() == 'edit') == sorted([row['label'], str(row['delay_ms'])])
        assert msg(control(top, 'HEX'), 0xf0) == row['hex'] and msg(control(top, '循环'), 0xf0) == row['loop']


def run(exe, count, serial):
    """验证 exe 的界面、命令表和 count 行日志；serial 为真才允许 COM44 查询。"""
    assert exe.is_file() and exe.name.lower() == 'joytool.exe'
    temp = ROOT/'target'/'test-temp'
    temp.mkdir(parents=True, exist_ok=True)
    home = Path(tempfile.mkdtemp(prefix='smoke-', dir=temp))
    print('测试目录：', home, flush=True)
    with (home/'stderr.log').open('wb') as err:
        proc = subprocess.Popen([str(exe)], cwd=home, env={**os.environ,'JOYTOOL_HOME':str(home),'RUST_BACKTRACE':'1'}, stderr=err, stdout=subprocess.DEVNULL, creationflags=subprocess.CREATE_NO_WINDOW)
        root = None
        try:
            root = wait_for(lambda: next((w for w in windows() if owner(w) == proc.pid and visible(w) and label(w).startswith('JOYTOOL')), None), '未出现主窗口', 60)
            for page, marker in [('产测','启动产测'),('音频','下发曲线'),('MCU 升级','打开串口'),('升级','选择固件'),('JOYINSIDE','批量合成')]:
                click(root, page)
                control(root, marker)
            assert not any(visible(w) and label(w) == '连接时复位' for w in windows(root))
            check_tts_inputs(root)
            check_cloud_credentials(root, home)
            click(root,'串口助手')
            click(root,'监视')
            click(root,'显示发送面板')
            file = home/'commands.json'
            before = json.loads(file.read_text(encoding='utf-8-sig'))
            click(root,'＋添加')
            row = get_parent(control(root,'删除'))
            note = one((w for w in windows(row) if visible(w) and label(w,True).lower() == 'edit' and contents(w) != '1000'), '新行备注')
            set_text(note,'OFFLINE-EDIT')
            delay = one((w for w in windows(row) if visible(w) and label(w,True).lower() == 'edit' and contents(w) == '1000'), '新行延时')
            set_text(delay,'-5')  # Python 允许保存负延时，循环时按 0 处理。
            click(root,'保存')
            after = json.loads(file.read_text(encoding='utf-8-sig'))
            assert after[:-1] == before and after[-1]['label'] == 'OFFLINE-EDIT' and not after[-1]['loop']
            assert after[-1]['delay_ms'] == -5, '负延时不应被改成 1000'
            set_text(delay,'５００')  # 全角数字按半角处理，Python int() 同样接受。
            click(root,'保存')
            assert json.loads(file.read_text(encoding='utf-8-sig'))[-1]['delay_ms'] == 500, '全角延时应按 500 保存'
            click(root,'删除')
            click(root,'保存')
            assert json.loads(file.read_text(encoding='utf-8-sig')) == before
            ini = home/'test.ini'  # 纯 CR 的 GBK 文件；编号乱序、重复覆盖、大小写、孤项及空数据。
            ini.write_bytes(('N３=t,旧\rN１０３=0,旧,9\rN2=h,0A FF\rN102=0,正号,+33\r'
                             'N1=T,中文,文本\rN101=0,中文备注,１２３\rN3=h,11\rN103=0,末条,-8\r'
                             'N4=T,空延时\rN104=0,默认,\rN105=0,缺数据,9\rN6=T,缺说明\r'
                             'N7=T,  \rN107=0,空内容,9\rn1=T,错误\rN+2=T,错误').encode('gbk'))
            expected = [dict(label=note, hex=hex_mode, data=data, delay_ms=ms, loop=True)
                        for note, hex_mode, data, ms in [('中文备注', False, '中文,文本', 123), ('正号', True, '0A FF', 1000),
                                                          ('末条', True, '11', 1000), ('默认', False, '空延时', 1000)]]  # Python 实际规则。
            saved_bytes = file.read_bytes()  # 连同编码和缩进一起检查保存前未改写文件。
            assert any(r.get('fmt') for r in before)
            choose_file(root, '导入 ini', ini)
            wait_for(lambda: '从 ini 导入 4 条命令' in contents(monitor_log(root)), 'INI 导入后窗口未恢复')
            check_ini_rows(root, len(before), expected)
            assert file.read_bytes() == saved_bytes
            click(root, '保存')
            assert json.loads(file.read_text(encoding='utf-8-sig')) == before + expected
            if serial:
                check_version(root, home)
            else:  # 离线冒烟使用随机假端口；真机模式不向已有会话注入文件故障。
                check_log_write_failure(root, home)
            click(root,'清屏')
            check_replay(root, home, count)
        finally:
            if root and owner(root) == proc.pid:
                post(root, 16, 0, 0)
            try:
                rc = proc.wait(8)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()
                raise AssertionError('测试窗口关闭超时，已终止本次启动的进程')
            assert rc == 0, f'非正常退出 {rc}，详见 {home}/stderr.log'

    # 上一实例正常退出后再开；必须由同一份 EXE 从同一隔离目录读回。
    with (home/'restart-stderr.log').open('wb') as err:
        proc = subprocess.Popen([str(exe)], cwd=home, env={**os.environ, 'JOYTOOL_HOME':str(home)}, stderr=err,
                                stdout=subprocess.DEVNULL, creationflags=subprocess.CREATE_NO_WINDOW)
        root = None  # 只允许关闭本次启动并验证过 PID 的窗口。
        try:
            root = wait_for(lambda: next((w for w in windows() if owner(w) == proc.pid and visible(w) and label(w).startswith('JOYTOOL')), None), '重启未出现主窗口', 60)
            click(root, '显示发送面板')
            check_ini_rows(root, len(before), expected)
            assert json.loads(file.read_text(encoding='utf-8-sig')) == before + expected
            print(f'INI：原有 {len(before)} 行及 fmt 不变，追加 {len(expected)} 行，保存前和重启后核对通过')
        finally:
            if root and owner(root) == proc.pid:  # 只关闭测试进程自己的主窗口。
                post(root, 16, 0, 0)
            assert proc.wait(10) == 0


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--exe', type=Path, default=ROOT/'target'/'release'/'JOYTOOL.exe')
    parser.add_argument('--lines', type=int, default=25000)
    parser.add_argument('--com44', action='store_true', help='额外允许一次不复位的 COM44 版本查询')
    args = parser.parse_args()
    if not 1 <= args.lines <= 1000000:
        parser.error('--lines 必须在 1..1000000')
    run(args.exe.resolve(), args.lines, args.com44)
