"""离线验证编译工具的串口交接。复制待测 EXE，使用假 PowerShell 和不存在的端口，不运行 ESP-IDF。"""
import argparse
import ctypes as ct
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import uuid

import windows_smoke as ui

# 子进程只记录参数和输出；不执行传入命令。测试线程通过 release 文件控制何时结束。
STUB = r'''
/// 离线替身：记录工作目录和参数，模拟两条输出及退出码，绝不运行工具链。
fn main()
{
    let folder = std::env::current_dir().unwrap(); // 只在测试工程内写入证据。
    assert!(folder.join("test-project-only").is_file());
    let args = std::env::args().skip(1).collect::<Vec<_>>().join("\n"); // 调用方传递的原始参数。
    std::fs::write(folder.join("invocation"), args).unwrap();
    println!("stdout-marker");
    eprintln!("stderr-marker");
    let start = std::time::Instant::now(); // 父测试异常退出时替身也会自行结束。
    while !folder.join("release").exists() && start.elapsed().as_secs() < 10
    {
        std::thread::sleep(std::time::Duration::from_millis(20));
    }
    std::process::exit(37);
}
'''


def run(source):
    """用 source 启动隔离窗口，验证无效目录、纯编译及烧录任务失败时的监视状态。"""
    temp = ui.ROOT/'target'/'test-temp'
    temp.mkdir(parents=True, exist_ok=True)
    home = Path(tempfile.mkdtemp(prefix='build-recovery-', dir=temp))
    project = home/'fixture'
    project.mkdir()
    (project/'test-project-only').touch()
    stub = home/'stub.rs'
    stub.write_text(STUB, encoding='utf-8')
    subprocess.run(['rustc', str(stub), '-o', str(home/'powershell.exe')], cwd=home, check=True)
    exe = Path(shutil.copyfile(source.resolve(), home/'JOYTOOL.exe'))
    port = 'JOYTOOL_ABSENT_' + uuid.uuid4().hex
    environment = dict(os.environ, JOYTOOL_HOME=str(home), PATH=str(home))
    print('测试目录:', home, flush=True)
    root = None
    with (home/'stderr.log').open('wb') as err:
        proc = subprocess.Popen([str(exe)], cwd=home, env=environment, stderr=err, creationflags=subprocess.CREATE_NO_WINDOW)
        try:
            root = ui.wait_for(lambda: next((w for w in ui.windows() if ui.owner(w) == proc.pid and ui.visible(w) and ui.label(w).startswith('JOYTOOL')), None), '主窗口未出现', 50)
            project_row = ui.get_parent(ui.control(root,'选择目录'))
            style = ui.api('GetWindowLongW', ui.wt.LONG, ui.wt.HWND, ct.c_int)  # 同行的日志文件框是只读框。
            field = ui.one((w for w in ui.windows(project_row) if ui.label(w,True).lower() == 'edit' and not style(w,-16) & 0x800), '工程目录')
            serial_row = ui.get_parent(ui.control(root,'连接时复位'))
            combo = ui.one((w for w in ui.windows(serial_row) if ui.label(w,True).lower() == 'combobox' and ui.contents(w) != '115200'), '端口框')
            # 先选中随机假端口并回读；严禁对原本自动选中的真实端口点连接。
            buffer = ct.create_unicode_buffer(port)
            index = ui.msg(combo, 0x143, 0, ct.addressof(buffer))
            assert index >= 0 and ui.msg(combo, 0x14e, index) == index
            assert ui.contents(combo) == port and ui.msg(ui.control(serial_row,'连接时复位'),0xf0) == 0
            ui.click(serial_row, '连接')
            log = ui.monitor_log(root)
            ui.wait_for(lambda: port in ui.contents(log), '未进入等待假端口状态')
            first = set((home/'logs').glob('serial-*.log'))
            assert len(first) == 1
            ui.set_text(field, str(project))
            ui.click(root, '烧录')  # 工程故意没有 CMakeLists.txt；连替身进程也不应启动。
            ui.wait_for(lambda: '不是 ESP-IDF 工程目录' in ui.contents(log), '缺少无效目录提示')
            assert '释放端口' not in ui.contents(log) and ui.control(serial_row,'断开'), '预检失败不应该中断原来的监视'
            assert not (project/'invocation').exists() and first == set((home/'logs').glob('serial-*.log'))
            print('无效工程：未释放端口，未创建新日志，未启动子进程')
            (project/'CMakeLists.txt').touch()
            enabled = ui.api('IsWindowEnabled',ui.wt.BOOL,ui.wt.HWND)
            for name, releases in [('编译', False), ('编译+烧录', True)]:
                # 两个文件均为本次测试创建的临时协调文件，删除后开始下一轮。
                (project/'invocation').unlink(missing_ok=True)
                (project/'release').unlink(missing_ok=True)
                ui.click(root,name)
                ui.wait_for(lambda:(project/'invocation').exists(), '隔离替身没有被调用')
                invocation = (project/'invocation').read_text(encoding='utf-8')
                assert ('-p ' in invocation) == releases
                if releases:
                    assert port in invocation and not enabled(ui.control(serial_row,'连接'))
                else:
                    assert enabled(ui.control(serial_row,'断开')), '纯编译不该锁住监视连接'
                    ui.click(root, '显示发送面板')
                    ui.click(root, '发送')  # 假端口永远未连接，实际字节写入次数必须为零。
                    ui.click(root, '循环发送')
                    assert '未连接, 无法发送' in ui.contents(log) and '未连接, 无法循环发送' in ui.contents(log)
                    assert 'PC-TX>' not in ui.contents(log)
                    ui.click(root, '隐藏发送面板')
                (project/'release').touch()
                ui.wait_for(lambda:f'{name}失败 (退出码 37)' in ui.contents(log), '没有正确显示子进程退出码')
                ui.wait_for(lambda:enabled(ui.control(root, '编译')), '工具按钮未恢复')
                assert enabled(ui.control(serial_row,'断开')) and ui.contents(combo) == port
                assert 'stdout-marker' in ui.contents(log) and 'stderr-marker' in ui.contents(log)
                assert len(list((home/'logs').glob('serial-*.log'))) == (2 if releases else 1)
                print(f'{name}失败：退出码 37，stdout/stderr 均可见，端口监视与按钮状态正确')
            ui.click(serial_row, '断开')
            (project/'invocation').unlink()
            (project/'release').unlink()
            ui.click(root, '烧录')
            ui.wait_for(lambda:(project/'invocation').exists(), '无监视时替身没有启动')
            assert not enabled(ui.control(serial_row,'连接')), '即使原来未监视，烧录期间也不应抢占端口'
            (project/'release').touch()
            ui.wait_for(lambda: '=== 烧录失败 (退出码 37)' in ui.contents(log), '未报告烧录退出码')
            assert enabled(ui.control(serial_row,'连接')) and len(list((home/'logs').glob('serial-*.log'))) == 2
            print('开始时未监视：占用期间不可抢口，任务结束后不擅自连接')
            assert ui.contents(combo) == port and ui.msg(ui.control(serial_row,'连接时复位'),0xf0) == 0
            ui.click(serial_row, '连接')
            # 固定名称仍在测试目录内，但此文件不是有效 PE；不能调用真实 PowerShell。
            (home/'powershell.exe').write_bytes(b'JOYTOOL deliberately invalid test image')
            ui.click(root, '烧录')
            ui.wait_for(lambda: '烧录 启动失败:' in ui.contents(log), '启动子进程失败没有回到 UI')
            assert enabled(ui.control(root, '编译')) and enabled(ui.control(serial_row, '断开'))
            assert len(list((home/'logs').glob('serial-*.log'))) == 4
            print('子进程创建失败：原监视恢复一次，按钮可用，未调用真实 PowerShell')
        finally:
            (project/'release').touch()
            if root and ui.owner(root) == proc.pid:
                ui.post(root, 16, 0, 0)
            try:
                rc = proc.wait(timeout=8)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()
                raise AssertionError('测试窗口退出超时')
            assert rc == 0, f'窗口异常退出 {rc}'


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--exe', type=Path, default=ui.ROOT/'target'/'release'/'JOYTOOL.exe')
    run(parser.parse_args().exe)
