@echo off
rem 救援指挥中心一键启动 / Rescue command center launcher
rem 需先安装 Python 3.9+ 与 cpolar 客户端（见 README）
cd /d "%~dp0"
python start_system.py
if errorlevel 1 pause
