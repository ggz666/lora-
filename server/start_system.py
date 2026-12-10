import subprocess
import sys
import os
import time
import webbrowser
import threading
import shutil

# ========== 配置 ==========
BASE_DIR = os.path.dirname(os.path.abspath(__file__))
SERVER_SCRIPT = os.path.join(BASE_DIR, 'server.py')

# ========== 颜色输出 ==========
def green(t): return f"\033[92m{t}\033[0m"
def cyan(t): return f"\033[96m{t}\033[0m"
def yellow(t): return f"\033[93m{t}\033[0m"
def red(t): return f"\033[91m{t}\033[0m"
def bold(t): return f"\033[1m{t}\033[0m"

def print_banner():
    print()
    print(cyan("=" * 60))
    print(cyan("  🚀  4G 远程联合救援指挥系统 - 一键启动"))
    print(cyan("=" * 60))
    print()

def start_server():
    """启动后端服务器"""
    print(yellow("  [1/2] 启动 Python 数据处理后台..."))
    flags = subprocess.CREATE_NEW_CONSOLE if sys.platform == 'win32' else 0
    proc = subprocess.Popen(
        [sys.executable, '-u', SERVER_SCRIPT],
        cwd=BASE_DIR,
        creationflags=flags,
    )
    time.sleep(2)
    print(green("  ✅ 服务器已启动 (HTTP监听8000, TCP监听8001)"))
    return proc

def start_tunnels():
    """启动 Cpolar 穿透服务"""
    print(yellow("  [2/2] 启动内网穿透..."))
    flags = subprocess.CREATE_NEW_CONSOLE if sys.platform == 'win32' else 0
    
    # 启动 TCP 通道 (给 4G DTU)
    proc_tcp = subprocess.Popen(
        ['cpolar', 'start', 'dtu_tcp'],
        creationflags=flags,
    )
    time.sleep(1)
    
    # 启动 HTTP 通道 (给网页界面，直接分配随机免费域名)
    proc_http = subprocess.Popen(
        ['cpolar', 'http', '8000'],
        creationflags=flags,
    )
    time.sleep(2)
    print(green("  ✅ 穿透服务已在新窗口启动"))
    return [proc_tcp, proc_http]

def main():
    print_banner()

    # 第一步：启动服务器
    server_proc = start_server()
    if not server_proc:
        input("\n按回车键退出...")
        return

    # 第二步：启动穿透
    tunnel_procs = start_tunnels()

    # 第三步：自动打开本地网页和后台控制台
    print(yellow("  [3/3] 正在打开浏览器..."))
    time.sleep(1)
    # 打开雷达前台页面（本地预览）
    webbrowser.open('http://127.0.0.1:8000')
    # 打开 Cpolar 控制台页面（方便查看公网地址）
    webbrowser.open('http://127.0.0.1:4040')
    
    print()
    print(cyan("=" * 60))
    print(bold("  🎉 启动完成！"))
    print(cyan("=" * 60))
    print()
    print(f"  🌐 本地预览网页:  {cyan('http://localhost:8000')}")
    print(f"  🌍 查看公网地址:  {cyan('http://localhost:4040')}")
    print()
    
    # 获取纯数字 IP
    print(yellow("  正在解析最新 Cpolar 纯数字 IP..."))
    time.sleep(3) # 等待通道建立
    try:
        import urllib.request
        import json
        import socket
        req = urllib.request.Request("http://127.0.0.1:4040/api/tunnels")
        with urllib.request.urlopen(req) as response:
            data = json.loads(response.read().decode())
            found = False
            for tunnel in data.get('tunnels', []):
                if tunnel.get('name') == 'dtu_tcp':
                    url = tunnel.get('public_url') # e.g. tcp://12.tcp.vip.cpolar.cn:11849
                    if url.startswith('tcp://'):
                        host_port = url[6:]
                        host, port = host_port.split(':')
                        ip = socket.gethostbyname(host)
                        print(bold(green("  ========================================")))
                        print(bold(green("  👉 请在 DTU 中填入以下最新配置：")))
                        print(bold(green(f"  ✅ 服务器地址: {ip}")))
                        print(bold(green(f"  ✅ 服务器端口: {port}")))
                        print(bold(green("  ========================================")))
                        found = True
                        break
            if not found:
                print(red("  未能自动获取到 TCP 地址，请手动访问 http://localhost:4040 查看"))
    except Exception as e:
        print(red(f"  获取地址失败，请手动访问 http://localhost:4040 查看"))
        
    print()
    print(red("  ⚠️  保持所有弹出的黑窗口运行，关闭窗口将停止服务"))
    print(cyan("=" * 60))
    print()

    # 保持运行主线程
    try:
        while True:
            if server_proc.poll() is not None:
                print(red("\n  ❌ 服务器意外停止！"))
                break
            for proc in tunnel_procs:
                if proc.poll() is not None:
                    print(red("\n  ❌ 某个 Cpolar 通道意外停止！"))
                    break
            time.sleep(2)
    except KeyboardInterrupt:
        pass

    # 清理：当主窗口关闭时，把弹出来的子窗口也关掉
    print()
    print(yellow("  正在停止服务..."))
    for proc in [server_proc] + tunnel_procs:
        if proc and proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                proc.kill()
    print(green("  ✅ 所有服务已停止 👋"))
    print()

if __name__ == '__main__':
    main()
