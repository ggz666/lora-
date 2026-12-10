import http.server
import socketserver
import threading
import json
import time
import socket

# --- 全局状态 ---
# 存储最新收到的 LoRa/DTU 数据
global_state = {
    "latest_msg": "",
    "timestamp": 0
}
state_lock = threading.Lock()

# --- HTTP 服务器 (用于提供网页和 API) ---
class WebRequestHandler(http.server.SimpleHTTPRequestHandler):
    def do_GET(self):
        if self.path == '/' or self.path == '/index.html':
            try:
                with open('templates/index.html', 'rb') as f:
                    content = f.read()
                self.send_response(200)
                self.send_header('Content-Type', 'text/html; charset=utf-8')
                self.send_header('Cache-Control', 'no-store, no-cache, must-revalidate, max-age=0')
                self.end_headers()
                self.wfile.write(content)
            except FileNotFoundError:
                self.send_error(404, "File not found")
            return
        
        elif self.path == '/api/data':
            # 返回最新的 DTU 数据
            self.send_response(200)
            self.send_header('Content-Type', 'application/json')
            self.send_header('Access-Control-Allow-Origin', '*')
            self.end_headers()
            
            with state_lock:
                response = json.dumps(global_state)
            self.wfile.write(response.encode('utf-8'))
        else:
            return http.server.SimpleHTTPRequestHandler.do_GET(self)

def start_http_server():
    port = 8000
    Handler = WebRequestHandler
    with socketserver.TCPServer(("0.0.0.0", port), Handler) as httpd:
        print(f"[HTTP] Web 界面服务已启动: http://127.0.0.1:{port}")
        httpd.serve_forever()

# --- TCP 服务器 (用于接收 4G DTU 数据) ---
class DTUTCPHandler(socketserver.BaseRequestHandler):
    def handle(self):
        client_address = self.client_address[0]
        print(f"[TCP] 4G DTU 已连接: {client_address}")
        while True:
            try:
                data = self.request.recv(1024)
                if not data:
                    print(f"[TCP] 4G DTU 断开连接: {client_address}")
                    break
                
                import re
                
                # 尝试解码数据 (忽略无法解码的字符)
                msg = data.decode('utf-8', errors='ignore').strip()
                print(f"[TCP] 收到数据: {msg}")
                
                if msg:
                    with state_lock:
                        global_state["latest_msg"] = msg
                        global_state["timestamp"] = time.time()
                        
                        # 解析极简 CSV 格式 (ID,LAT,LON,ALT,SPD,TIME,SOS)
                        parts = msg.split(',')
                        if len(parts) >= 7:
                            node_id = parts[0]
                            try:
                                is_sos = int(parts[6])
                            except ValueError:
                                is_sos = 0
                            if "nodes" not in global_state:
                                global_state["nodes"] = {}
                            
                            old_node = global_state["nodes"].get(node_id, {})
                            old_sos = old_node.get("sos", 0)
                            recently_resolved = old_node.get("recently_resolved", False)
                            resolved_time = old_node.get("resolved_time", 0)
                            
                            # 如果从危险变为安全，记录解除时间
                            if old_sos == 1 and is_sos == 0:
                                recently_resolved = True
                                resolved_time = time.time()
                            elif is_sos == 1:
                                recently_resolved = False # 重新遇到危险，取消解除标记
                            
                            global_state["nodes"][node_id] = {
                                "sos": is_sos,
                                "timestamp": time.time(),
                                "raw": msg,
                                "recently_resolved": recently_resolved,
                                "resolved_time": resolved_time
                            }
                        
            except ConnectionResetError:
                print(f"[TCP] 4G DTU 连接被重置: {client_address}")
                break
            except Exception as e:
                print(f"[TCP] 发生异常: {e}")
                break

def start_tcp_server():
    port = 8001
    # 允许地址重用
    socketserver.TCPServer.allow_reuse_address = True
    with socketserver.ThreadingTCPServer(("0.0.0.0", port), DTUTCPHandler) as tcpd:
        print(f"[TCP] DTU 接收服务已启动，监听端口: {port}")
        tcpd.serve_forever()

if __name__ == '__main__':
    # 启动 HTTP 线程
    http_thread = threading.Thread(target=start_http_server, daemon=True)
    http_thread.start()

    # 启动 TCP 线程 (在主线程运行)
    try:
        start_tcp_server()
    except KeyboardInterrupt:
        print("\n服务器已手动关闭")
