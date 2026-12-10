"""
DTU 模拟器 —— 没有 4G DTU 硬件也能验证指挥中心。

它会像基站那样：
  1. 连上 server.py 的 TCP 端口；
  2. 周期性发送节点 CSV 帧（协议 v2，带 SEQ）；
  3. 读回 ACK / PONG，并按基站的规则打印重传提示。

用法：
    python server.py                 # 另开一个窗口先起服务
    python simulate_dtu.py           # 默认造 2 个节点，3 秒一帧
    python simulate_dtu.py --nodes 5 --interval 2
    python simulate_dtu.py --sos n02 # 让 n02 一直发 SOS
"""

import argparse
import random
import socket
import threading
import time


def parse_args():
    p = argparse.ArgumentParser(description='DTU 模拟器：向指挥中心灌入测试帧')
    p.add_argument('--host', default='127.0.0.1')
    p.add_argument('--port', type=int, default=8001)
    p.add_argument('--nodes', type=int, default=2, help='模拟的节点数量')
    p.add_argument('--interval', type=float, default=3.0, help='每帧间隔秒数')
    p.add_argument('--sos', default='', help='让这个 ID 一直发 SOS（逗号分隔可多个）')
    return p.parse_args()


def main():
    args = parse_args()
    sos_ids = {s.strip() for s in args.sos.split(',') if s.strip()}
    seqs = {}
    stop = threading.Event()

    def reader(sock):
        buf = b''
        while not stop.is_set():
            try:
                chunk = sock.recv(1024)
            except OSError:
                return
            if not chunk:
                return
            buf += chunk
            while b'\n' in buf:
                line, buf = buf.split(b'\n', 1)
                text = line.decode('utf-8', 'ignore').strip()
                if not text:
                    continue
                if text.startswith('ACK,'):
                    print(f'  <- ACK   {text}')
                elif text == 'PONG':
                    print('  <- PONG  链路心跳正常')
                else:
                    print(f'  <- 其他  {text}')

    sock = socket.create_connection((args.host, args.port), timeout=5)
    print(f'已连接 {args.host}:{args.port}，模拟 {args.nodes} 个节点')
    threading.Thread(target=reader, args=(sock,), daemon=True).start()

    base_lat, base_lon = 30.12345, 120.54321
    try:
        tick = 0
        while True:
            for i in range(args.nodes):
                node_id = f'n{i + 1:02d}'
                seq = seqs.get(node_id, 0)
                seqs[node_id] = (seq + 1) % 10000

                lat = base_lat + random.uniform(-0.0008, 0.0008)
                lon = base_lon + random.uniform(-0.0008, 0.0008)
                alt = random.uniform(40, 50)
                speed = random.uniform(0, 4) if tick % 3 else 0.0
                hhmmss = time.strftime('%H%M%S')
                sos = 1 if node_id in sos_ids else 0
                temp = 22 + random.uniform(-2, 4)
                hum = 55 + random.uniform(-5, 5)

                frame = (f'{node_id},{lat:.5f},{lon:.5f},{alt:.1f},{speed:.1f},'
                         f'{hhmmss},{sos},{temp:.1f},{hum:.0f},{seq}')
                sock.sendall((frame + '\r\n').encode('utf-8'))
                print(f'  -> 发送  {frame}')

            # 每隔几轮发一次心跳，和固件行为一致
            if tick % 5 == 0:
                sock.sendall(b'PING\r\n')
                print('  -> PING')

            tick += 1
            time.sleep(args.interval)
    except KeyboardInterrupt:
        print('\n已停止')
    finally:
        stop.set()
        sock.close()


if __name__ == '__main__':
    main()
