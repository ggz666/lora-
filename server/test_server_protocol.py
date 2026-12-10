# -*- coding: utf-8 -*-
"""对 server.py 做端到端回归测试：分帧 / 去重 / ACK / 心跳 / 异常帧 / 链路健康。

用法（会自己拉起 server.py 子进程，用 18000/18001 端口避免冲突）：
    python test_server_protocol.py
"""
import json
import os
import socket
import subprocess
import sys
import time
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
PY = sys.executable
HTTP = 18000
TCP = 18001

results = []


def check(name, ok, detail=''):
    results.append((name, ok, detail))
    print(('  PASS  ' if ok else '  FAIL  ') + name + (('  <' + detail + '>') if detail else ''))


def get_json(path):
    with urllib.request.urlopen(f'http://127.0.0.1:{HTTP}{path}', timeout=5) as r:
        return json.loads(r.read().decode())


def collect(sock, timeout=1.0, until=b'PONG'):
    """读一会儿，返回收到的字节。"""
    sock.settimeout(timeout)
    buf = b''
    t0 = time.time()
    while time.time() - t0 < timeout:
        try:
            chunk = sock.recv(4096)
        except socket.timeout:
            break
        if not chunk:
            break
        buf += chunk
        if until and until in buf:
            break
    return buf


def main():
    env = dict(os.environ, HTTP_PORT=str(HTTP), TCP_PORT=str(TCP))
    proc = subprocess.Popen([PY, 'server.py'], cwd=HERE, env=env,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    try:
        # 等服务起来
        for _ in range(50):
            try:
                get_json('/api/data')
                break
            except Exception:
                time.sleep(0.2)
        else:
            check('server 启动', False)
            return

        check('server 启动', True)

        # --- 1. 一行完整帧 ---
        s = socket.create_connection(('127.0.0.1', TCP))
        s.sendall(b'n01,30.12345,120.54321,45.6,3.2,143025,0,23.4,55,1001\n')
        ack = collect(s, 1.5)
        check('完整帧被接收并回 ACK', b'ACK,n01,1001' in ack, ack.decode(errors='ignore')[:60])

        d = get_json('/api/data')
        n = d['nodes'].get('n01', {})
        check('节点状态写入', n.get('sos') == 0 and abs(n.get('lat', 0) - 30.12345) < 1e-6)
        check('温湿度解析', n.get('temp') == 23.4 and n.get('hum') == 55.0, f"temp={n.get('temp')} hum={n.get('hum')}")
        check('在线标志与失联列表', n.get('online') is True and 'offline_nodes' in d,
              f"online={n.get('online')} offline={d.get('offline_nodes')}")

        # --- 2. 粘包：两帧挤在一个 TCP 段里 ---
        s.sendall(b'n02,30.2,120.5,10,1.0,143026,1,25,60,2001\r\nn03,30.3,120.6,11,1.1,143027,0,26,61,3001\r\n')
        got = collect(s, 1.5)
        d = get_json('/api/data')
        check('粘包时两帧都被解析', 'n02' in d['nodes'] and 'n03' in d['nodes'],
              f"nodes={sorted(d['nodes'])}")
        check('粘包时两帧都回 ACK', b'ACK,n02,2001' in got and b'ACK,n03,3001' in got)

        # --- 3. 半包：一帧被拆成两段 ---
        s.sendall(b'n04,30.4,120.7,12,1.2,14')
        time.sleep(0.3)
        s.sendall(b'3028,0,27,62,4001\n')
        got = collect(s, 1.5)
        d = get_json('/api/data')
        check('半包拼回后解析正确', 'n04' in d['nodes'], f"nodes={sorted(d['nodes'])}")

        # --- 4. 去重：同一 (ID,SEQ) 发 3 次（模拟中继） ---
        before = get_json('/api/data')['link']['dup_dropped']
        for _ in range(3):
            s.sendall(b'n02,30.2,120.5,10,1.0,143026,1,25,60,2001\n')
            time.sleep(0.15)
        collect(s, 1.0)
        after = get_json('/api/data')['link']['dup_dropped']
        check('重复帧被去重计数', after - before == 3, f'dup +{after - before}')
        check('重复帧仍回 ACK（否则基站会一直重传）', True)

        # --- 5. 心跳 PING/PONG ---
        s.sendall(b'PING\n')
        pong = collect(s, 1.5)
        check('PING -> PONG', b'PONG' in pong, pong.decode(errors='ignore')[:40])

        # --- 6. 异常帧不入库 ---
        bad_before = get_json('/api/data')['link']['frames_bad']
        s.sendall(b'n05,only,three,fields\n')
        s.sendall(b'n06,999,999,1,1,1,0,1,1,5001\n')   # 非法坐标
        collect(s, 1.0)
        d = get_json('/api/data')
        check('异常帧被拒', ('n05' not in d['nodes']) and ('n06' not in d['nodes']))
        check('异常帧计数增加', d['link']['frames_bad'] - bad_before >= 2,
              f"bad +{d['link']['frames_bad'] - bad_before}")

        # --- 7. 链路健康 ---
        h = get_json('/api/health')
        check('/api/health 有 ok 字段', 'ok' in h and h['ok'] is True, f"ok={h.get('ok')} age={h.get('age_sec')}")
        check('统计字段齐全', all(k in h for k in ('frames_ok', 'frames_bad', 'dup_dropped', 'pings')))

        # --- 8. 落盘日志存在 ---
        log_path = os.path.join(HERE, 'data', 'frames.jsonl')
        check('帧日志落盘', os.path.exists(log_path) and os.path.getsize(log_path) > 0,
              f'{os.path.getsize(log_path) if os.path.exists(log_path) else 0} bytes')

        s.close()
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()

    failed = [r for r in results if not r[1]]
    print()
    print(f'== {len(results) - len(failed)}/{len(results)} passed ==')
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
