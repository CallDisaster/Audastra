@echo off
chcp 65001 >nul
rem 直连不了的，内容也由它转发。后面两个数是一个房间、全部加起来每秒最多多少 KB。窗口关掉就停了。
cd /d "%~dp0"
title Audastra 联机服务器（握手加中转）
set "PYTHON=py -3"
if exist "python\python.exe" set "PYTHON=python\python.exe"
%PYTHON% audastra_relay.py --room-kbps 512 --total-kbps 4096
echo.
echo 服务器停了。上面说找不到 py 的话，请先安装 Python 3.11 以上。按任意键关闭窗口。
pause >nul
