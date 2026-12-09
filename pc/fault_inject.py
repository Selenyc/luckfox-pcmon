"""异常测试：给板子发各种坏数据，看 pcmon 能不能扛住并恢复。

用法：先停掉 sender.py，再运行 python fault_inject.py [--host 172.32.0.93]
板子地址也可以用环境变量 PCMON_HOST 指定（和 sender.py 一样）。
每个场景之后都会发一帧正确的数据，板子日志里的 ok 计数应该随之增加。
"""
import argparse
import os
import random
import socket
import struct
import time

from protocol import HwStatus, build_frame, build_hw_frame

GOOD = HwStatus(cpu_pct_x10=500, mem_used_mb=8000, mem_total_mb=16000, gpu_pct=50, gpu_temp_c=50,
                vram_used_mb=4000, vram_total_mb=8000, net_rx_kbs=100, net_tx_kbs=10)


def main():
    ap = argparse.ArgumentParser()
    # 172.32.0.93 是 Luckfox Pico 官方固件 USB RNDIS 网卡的默认地址
    ap.add_argument("--host", default=os.environ.get("PCMON_HOST") or "172.32.0.93",
                    help="板子地址（环境变量 PCMON_HOST），默认 172.32.0.93")
    ap.add_argument("--port", type=int, default=9000)
    args = ap.parse_args()

    s = socket.create_connection((args.host, args.port), timeout=3)
    s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
    seq = 1000

    def good():
        nonlocal seq
        s.sendall(build_hw_frame(seq, GOOD))
        seq += 1
        time.sleep(0.3)

    cases = []

    random.seed(1)
    cases.append(("1. 随机乱码 500 字节", lambda: s.sendall(bytes(random.randrange(256) for _ in range(500)))))

    def half_frame():
        nonlocal seq
        f = build_hw_frame(seq, GOOD)
        seq += 1
        s.sendall(f[:5])
        time.sleep(0.5)
        s.sendall(f[5:20])
        time.sleep(0.5)
        s.sendall(f[20:])
    cases.append(("2. 一帧分三次发（半包）", half_frame))

    def bad_crc():
        f = bytearray(build_hw_frame(seq, GOOD))
        f[10] ^= 0xFF
        s.sendall(bytes(f))
    cases.append(("3. CRC 错误", bad_crc))

    cases.append(("4. 长度字段 60000", lambda: s.sendall(b"\xA5\x5A\x01\x01\x00\x00" + struct.pack(">H", 60000))))
    cases.append(("5. 未知帧类型 9", lambda: s.sendall(build_frame(9, seq, b"\x00" * 4))))
    cases.append(("6. 类型 1 但长度只有 10", lambda: s.sendall(build_frame(1, seq, b"\x00" * 10))))
    cases.append(("7. 三帧粘在一起一次发", lambda: s.sendall(b"".join(build_hw_frame(seq + i, GOOD) for i in range(3)))))

    for name, fn in cases:
        print(name)
        fn()
        if name.startswith("7"):
            seq += 3
        time.sleep(0.3)
        good()

    print("全部发完，关闭连接")
    s.close()


if __name__ == "__main__":
    main()
