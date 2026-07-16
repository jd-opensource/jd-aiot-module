@echo off
chcp 65001>nul
setlocal
cd /d "%~dp0"

echo ============================================
echo   JoyInside 云连接模拟器  ->  打包成 exe
echo   (会把 Python 环境和依赖一起打进单个 exe)
echo ============================================
echo.

echo [1/3] 安装运行依赖...
python -m pip install -r requirements.txt || goto :err

echo.
echo [2/3] 安装 PyInstaller...
python -m pip install pyinstaller || goto :err

echo.
echo [3/3] 打包中 (单文件 / 无控制台窗口, 首次较慢)...
python -m PyInstaller --noconfirm --onefile --windowed ^
  --name JoyInsideCloudSim ^
  --collect-all sounddevice ^
  --collect-all miniaudio ^
  app.py || goto :err

echo.
echo ============================================
echo   完成!  exe 路径:  dist\JoyInsideCloudSim.exe
echo   双击该 exe 即可运行; config.json 与 log\ 会生成在 exe 同目录。
echo ============================================
echo.
pause
exit /b 0

:err
echo.
echo *** 出错了, 请检查上面的报错信息 (通常是 python 不在 PATH 或依赖装失败) ***
pause
exit /b 1
