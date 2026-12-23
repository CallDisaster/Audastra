@echo off
chcp 65001 >nul
rem 只帮两边找到对方，不转发内容。窗口关掉就停了。
cd /d "%~dp0"
title Audastra 联机服务器（只握手）
set "PYTHON=py -3"
if exist "python\python.exe" set "PYTHON=python\python.exe"
%PYTHON% audastra_relay.py --handshake-only
echo.
echo 服务器停了。上面说找不到 py 的话，请先安装 Python 3.11 以上。按任意键关闭窗口。
pause >nul
