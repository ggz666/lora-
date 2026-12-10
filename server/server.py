"""
救援指挥中心 —— TCP 数据接入 + HTTP 网页/API

协议 v2（向后兼容 v1）：
    数据帧 <ID>,<LAT>,<LON>,<ALT>,<SPD>,<TIME>,<SOS>[,<TEMP>,<HUM>,<SEQ>]\n
    心跳   PING\n            -> 服务端回 PONG\n
    确认   ACK,<ID>,<SEQ>\n  -> 服务端在收到合法数据帧后回给基站

相比 v1 的改动（都是为了「别把救命帧弄丢」）：
  1. 按 \\n 行分帧：解决 TCP 粘包/半包导致整条报警被吞的问题；
  2. (ID, SEQ) 去重窗口：中继 3 次不再产生重复告警；
  3. 每帧回 ACK：基站据此停止重传，并广播给节点让它们停止接力；
  4. 链路健康度：暴露 last_rx / frames_ok / frames_bad / dup，能区分
     「全员安全」和「网关掉线」；
  5. 每帧落盘 JSONL：重启不丢历史，事后可复盘。

用法：
    python server.py
"""

import http.server
import socketserver
import threading
import json
import time
import os
import re
import socket

# ---------------- 配置 ----------------
HTTP_PORT = int(os.environ.get('HTTP_PORT', 8000))
TCP_PORT = int(os.environ.get('TCP_PORT', 8001))
FRAME_MIN_FIELDS = 7          # ID,LAT,LON,ALT,SPD,TIME,SOS
DEDUP_TTL_SEC = 180           # 同一 (ID,SEQ) 的去重窗口
OFFLINE_SEC = 60              # 超过这么久没上报就认为该节点失联（正常 10 s 一帧，SOS 已确认时 30 s）
LOG_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'data')
FRAME_LOG = os.path.join(LOG_DIR, 'frames.jsonl')
# 可选白名单：ALLOWED_IDS="n01,n02,base-01"。留空表示不限制（联调用）。
ALLOWED_IDS = {s.strip() for s in os.environ.get('ALLOWED_IDS', '').split(',') if s.strip()}

# ---------------- 全局状态 ----------------
global_state = {
    "latest_msg": "",
    "timestamp": 0,
    "nodes": {},
    "link": {
        "last_rx": 0,          # 最近一次收到合法帧的时间
        "frames_ok": 0,
        "frames_bad": 0,
        "dup_dropped": 0,
        "pings": 0,
        "clients": 0,
        "started_at": time.time(),
    },
}
state_lock = threading.Lock()
log_lock = threading.Lock()
seen_frames = {}               # (id, seq) -> 首次到达时间


# ---------------- 工具函数 ----------------
def _f(value, default=0.0):
    try:
        return float(value)
    except (TypeError, ValueError):
        return default


def _i(value, default=0):
    try:
        return int(float(value))
    except (TypeError, ValueError):
        return default


def _append_log(record):
    """把每一帧原样落盘，便于事后复盘。失败不影响主链路。"""
    try:
        os.makedirs(LOG_DIR, exist_ok=True)
        with log_lock, open(FRAME_LOG, 'a', encoding='utf-8') as f:
            f.write(json.dumps(record, ensure_ascii=False) + '\n')
    except OSError:
        pass


def _dedupe_hit(node_id, seq):
    """(ID,SEQ) 去重：返回 True 表示这是重复帧。seq 缺失时不去重（v1 帧）。"""
    if seq is None:
        return False
    now = time.time()
    # 顺手清理过期条目，避免无限增长
    if len(seen_frames) > 4096:
        for key, ts in list(seen_frames.items()):
            if now - ts > DEDUP_TTL_SEC:
                del seen_frames[key]
    key = (node_id, seq)
    first = seen_frames.get(key)
    if first is not None and (now - first) < DEDUP_TTL_SEC:
        return True
    seen_frames[key] = now
    return False


def _update_nodes(node_id, fields, raw, now):
    """把一帧数据合并进该节点的状态。fields 已按位置解析。"""
    nodes = global_state["nodes"]
    old = nodes.get(node_id, {})
    sos = fields['sos']
    recently_resolved = old.get("recently_resolved", False)
    resolved_time = old.get("resolved_time", 0)

    if old.get("sos") == 1 and sos == 0:
        recently_resolved = True
        resolved_time = now
    elif sos == 1:
        recently_resolved = False

    nodes[node_id] = {
        "sos": sos,
        "timestamp": now,
        "raw": raw,
        "lat": fields['lat'],
        "lon": fields['lon'],
        "alt": fields['alt'],
        "speed": fields['speed'],
        "hhmmss": fields['time'],
        "temp": fields['temp'],
        "hum": fields['hum'],
        "seq": fields['seq'],
        "recently_resolved": recently_resolved,
        "resolved_time": resolved_time,
    }


def handle_line(line, reply):
    """
    处理一行数据。reply(bytes) 用于向对端写 ACK/PONG。
    返回 'data' / 'ping' / 'bad' / 'ignored'。
    """
    line = line.strip()
    if not line:
        return 'ignored'

    # --- 心跳 ---
    if line == 'PING':
        with state_lock:
            global_state["link"]["pings"] += 1
        reply(b'PONG\n')
        return 'ping'

    # --- 非数据帧（例如节点把 ACK 又回了上来）直接忽略 ---
    if not re.match(r'^[^,\s]{1,31},', line):
        with state_lock:
            global_state["link"]["frames_bad"] += 1
        return 'bad'

    parts = line.split(',')
    if len(parts) < FRAME_MIN_FIELDS:
        # 半包被切成两段时会出现这种情况，现在有行缓冲兜底，这里只做兜底计数
        with state_lock:
            global_state["link"]["frames_bad"] += 1
        return 'bad'

    node_id = parts[0].strip()
    if not node_id or len(node_id) > 31:
        with state_lock:
            global_state["link"]["frames_bad"] += 1
        return 'bad'

    if ALLOWED_IDS and node_id not in ALLOWED_IDS:
        with state_lock:
            global_state["link"]["frames_bad"] += 1
        return 'bad'

    fields = {
        'lat': _f(parts[1]),
        'lon': _f(parts[2]),
        'alt': _f(parts[3]),
        'speed': _f(parts[4]),
        'time': parts[5].strip(),
        'sos': 1 if _i(parts[6]) == 1 else 0,
        'temp': _f(parts[7]) if len(parts) > 7 and parts[7] else None,
        'hum': _f(parts[8]) if len(parts) > 8 and parts[8] else None,
        'seq': _i(parts[9]) if len(parts) > 9 and parts[9] != '' else None,
    }

    # 坐标合法性：0,0 一般表示 GPS 还没定位
    if abs(fields['lat']) > 90 or abs(fields['lon']) > 180:
        with state_lock:
            global_state["link"]["frames_bad"] += 1
        return 'bad'

    now = time.time()
    duplicate = _dedupe_hit(node_id, fields['seq'])

    with state_lock:
        if duplicate:
            # 重传/中继造成的重复帧：不刷新状态，但依然回 ACK，
            # 否则基站会一直重传、节点会一直接力。
            global_state["link"]["dup_dropped"] += 1
        else:
            _update_nodes(node_id, fields, line, now)
            global_state["latest_msg"] = line
            global_state["timestamp"] = now
            global_state["link"]["frames_ok"] += 1
        global_state["link"]["last_rx"] = now

    if not duplicate:
        _append_log({
            "ts": now,
            "id": node_id,
            "raw": line,
            "sos": fields['sos'],
            "temp": fields['temp'],
            "hum": fields['hum'],
            "seq": fields['seq'],
            "dup": False,
        })

    if fields['seq'] is not None:
        reply(("ACK,%s,%d\n" % (node_id, fields['seq'])).encode('utf-8'))
    return 'data'


# ---------------- HTTP 服务器 ----------------
class WebRequestHandler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass  # 不刷屏

    def do_GET(self):
        if self.path == '/' or self.path == '/index.html':
            try:
                with open('templates/index.html', 'rb') as f:
                    content = f.read()
            except FileNotFoundError:
                self.send_error(404, "templates/index.html not found")
                return
            self.send_response(200)
            self.send_header('Content-Type', 'text/html; charset=utf-8')
            self.send_header('Cache-Control', 'no-store, no-cache, must-revalidate, max-age=0')
            self.end_headers()
            self.wfile.write(content)
            return

        if self.path == '/api/data':
            with state_lock:
                body_obj = dict(global_state)
                now = time.time()
                nodes = {}
                offline = []
                for node_id, st in global_state["nodes"].items():
                    item = dict(st)
                    # 工牌最怕「人没动静了也没人知道」：这里给出在线/失联判断，
                    # 前端可以据此把失联节点标灰并提示「请确认人员状态」。
                    item["online"] = (now - st.get("timestamp", 0)) < OFFLINE_SEC
                    item["age_sec"] = round(now - st.get("timestamp", 0), 1)
                    nodes[node_id] = item
                    if not item["online"]:
                        offline.append(node_id)
                body_obj["nodes"] = nodes
                body_obj["offline_nodes"] = sorted(offline)
                body = json.dumps(body_obj, ensure_ascii=False).encode('utf-8')
            self.send_response(200)
            self.send_header('Content-Type', 'application/json; charset=utf-8')
            self.send_header('Access-Control-Allow-Origin', '*')
            self.end_headers()
            self.wfile.write(body)
            return

        if self.path == '/api/health':
            with state_lock:
                link = dict(global_state["link"])
                now = time.time()
                offline = [nid for nid, st in global_state["nodes"].items()
                           if (now - st.get("timestamp", 0)) >= OFFLINE_SEC]
                link['offline_nodes'] = sorted(offline)
                link['offline_count'] = len(offline)
            link['age_sec'] = (now - link['last_rx']) if link['last_rx'] else None
            link['uptime_sec'] = now - link['started_at']
            # 60 秒没有任何合法帧就认为链路不健康
            link['ok'] = bool(link['last_rx'] and (now - link['last_rx']) < 60)
            body = json.dumps(link, ensure_ascii=False).encode('utf-8')
            self.send_response(200)
            self.send_header('Content-Type', 'application/json; charset=utf-8')
            self.send_header('Access-Control-Allow-Origin', '*')
            self.end_headers()
            self.wfile.write(body)
            return

        return http.server.SimpleHTTPRequestHandler.do_GET(self)


def start_http_server():
    socketserver.TCPServer.allow_reuse_address = True
    with socketserver.TCPServer(("0.0.0.0", HTTP_PORT), WebRequestHandler) as httpd:
        print(f"[HTTP] Web 界面与 API 已启动: http://127.0.0.1:{HTTP_PORT}")
        httpd.serve_forever()


# ---------------- TCP 服务器（接收 4G DTU） ----------------
class DTUTCPHandler(socketserver.BaseRequestHandler):
    def handle(self):
        peer = self.client_address[0]
        peer_port = self.client_address[1]
        print(f"[TCP] DTU 已连接: {peer}:{peer_port}")
        with state_lock:
            global_state["link"]["clients"] += 1

        buf = ''
        try:
            self.request.settimeout(120)
            while True:
                data = self.request.recv(1024)
                if not data:
                    print(f"[TCP] DTU 断开: {peer}:{peer_port}")
                    break

                # 关键：按行缓冲，而不是假设「一次 recv 就是一帧」
                buf += data.decode('utf-8', errors='ignore')
                while '\n' in buf:
                    line, buf = buf.split('\n', 1)
                    kind = handle_line(line, self._reply)
                    if kind == 'data':
                        print(f"[TCP] 收到帧: {line.strip()}")
                    elif kind == 'bad':
                        print(f"[TCP] 丢弃异常行: {line.strip()[:80]}")

                # 防止对端一直不发换行导致内存膨胀
                if len(buf) > 4096:
                    print("[TCP] 行缓冲超长，丢弃")
                    with state_lock:
                        global_state["link"]["frames_bad"] += 1
                    buf = ''

        except socket.timeout:
            print(f"[TCP] DTU 超时断开: {peer}:{peer_port}")
        except ConnectionResetError:
            print(f"[TCP] DTU 连接被重置: {peer}:{peer_port}")
        except Exception as e:
            print(f"[TCP] 发生异常: {e}")
        finally:
            with state_lock:
                global_state["link"]["clients"] = max(0, global_state["link"]["clients"] - 1)

    def _reply(self, payload):
        try:
            self.request.sendall(payload)
        except OSError:
            pass


def start_tcp_server():
    socketserver.TCPServer.allow_reuse_address = True
    with socketserver.ThreadingTCPServer(("0.0.0.0", TCP_PORT), DTUTCPHandler) as tcpd:
        tcpd.daemon_threads = True
        print(f"[TCP] DTU 接收服务已启动，监听端口: {TCP_PORT}")
        tcpd.serve_forever()


if __name__ == '__main__':
    threading.Thread(target=start_http_server, daemon=True).start()
    try:
        start_tcp_server()
    except KeyboardInterrupt:
        print("\n服务器已手动关闭")
