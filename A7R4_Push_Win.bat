@echo off
chcp 65001 >nul
title Sony A7R4 扩展菜单 V2.0 一键注入
cd /d "%~dp0"
python "%~dp0push_a7r4.py"
echo.
pause
