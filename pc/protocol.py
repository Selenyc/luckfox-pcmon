"""电脑和板子之间的二进制帧格式，和 board/src/protocol.c 是同一份格式（见 docs/design.md）。

| A5 5A | ver(1) | type(1) | seq(2) | len(2) | payload(len) | crc16(2) |
多字节字段一律大端；CRC-16/CCITT-FALSE 覆盖 ver 到 payload 末尾。
"""
import binascii
import math
import struct
from dataclasses import dataclass
from typing import Optional

MAGIC = b"\xA5\x5A"
VERSION = 1
MAX_PAYLOAD = 1024
TYPE_HW = 1
TYPE_SENSORS = 2
TYPE_IMG_CHUNK = 3
TYPE_IMG_COMMIT = 4
TYPE_MODE = 5

IMG_WIDTH = 240
IMG_HEIGHT = 320
IMG_ROW_BYTES = IMG_WIDTH * 2
IMG_FRAME_BYTES = IMG_WIDTH * IMG_HEIGHT * 2
IMG_CHUNK_ROWS = 2  # 2 行 = 960 字节 + 4 字节头 = 964 <= MAX_PAYLOAD(1024)

# type 1 硬件状态的 payload：大端，26 字节
HW_FORMAT = ">HHIIBBHHII"
HW_PAYLOAD_LEN = struct.calcsize(HW_FORMAT)
assert HW_PAYLOAD_LEN == 26

NO_CPU_TEMP = 0xFFFF
NO_GPU_TEMP = 0xFF

# type 2 传感器扩展的 payload：大端，9 字节。
# 以后加字段只往后追加，板子只要求 len >= 9，旧程序遇到更长的 payload 也能解出前面的部分。
SENS_FORMAT = ">HHHHB"
SENS_PAYLOAD_LEN = struct.calcsize(SENS_FORMAT)
assert SENS_PAYLOAD_LEN == 9
NO_U16 = 0xFFFF  # u16 字段没有数据
NO_U8 = 0xFF     # u8 字段没有数据


def crc16_ccitt(data: bytes) -> int:
    return binascii.crc_hqx(data, 0xFFFF)


def build_frame(frame_type: int, seq: int, payload: bytes) -> bytes:
    if len(payload) > MAX_PAYLOAD:
        raise ValueError(f"payload 太长: {len(payload)}")
    body = struct.pack(">BBHH", VERSION, frame_type, seq & 0xFFFF, len(payload)) + payload
    return MAGIC + body + struct.pack(">H", crc16_ccitt(body))


@dataclass
class HwStatus:
    cpu_pct_x10: int = 0
    cpu_temp_x10: int = NO_CPU_TEMP
    mem_used_mb: int = 0
    mem_total_mb: int = 0
    gpu_pct: int = 0
    gpu_temp_c: int = NO_GPU_TEMP
    vram_used_mb: int = 0
    vram_total_mb: int = 0
    net_rx_kbs: int = 0
    net_tx_kbs: int = 0

    def pack(self) -> bytes:
        def clamp(v, hi, missing=0):
            if isinstance(v, float) and not math.isfinite(v):
                return missing
            return max(0, min(int(v), hi))

        return struct.pack(
            HW_FORMAT,
            clamp(self.cpu_pct_x10, 1000),
            clamp(self.cpu_temp_x10, NO_CPU_TEMP, NO_CPU_TEMP),
            clamp(self.mem_used_mb, 0xFFFFFFFF),
            clamp(self.mem_total_mb, 0xFFFFFFFF),
            clamp(self.gpu_pct, 100),
            clamp(self.gpu_temp_c, NO_GPU_TEMP, NO_GPU_TEMP),
            clamp(self.vram_used_mb, 0xFFFF),
            clamp(self.vram_total_mb, 0xFFFF),
            clamp(self.net_rx_kbs, 0xFFFFFFFF),
            clamp(self.net_tx_kbs, 0xFFFFFFFF),
        )


def build_hw_frame(seq: int, hw: HwStatus) -> bytes:
    return build_frame(TYPE_HW, seq, hw.pack())


@dataclass
class Sensors:
    """type 2：功耗、频率、风扇。None 表示没有数据，打包成 NO_U16 / NO_U8。"""
    cpu_power_x10: Optional[int] = None  # CPU 封装功耗 ×10，单位 W
    cpu_clock_mhz: Optional[int] = None
    gpu_power_x10: Optional[int] = None
    gpu_clock_mhz: Optional[int] = None
    gpu_fan_pct: Optional[int] = None

    def pack(self) -> bytes:
        # 真实数据最多到"没有数据"标记减一，避免一个很大的真实值被当成"没有数据"
        def optional(v, missing):
            if v is None or (isinstance(v, float) and not math.isfinite(v)):
                return missing
            return max(0, min(round(v), missing - 1))

        return struct.pack(
            SENS_FORMAT,
            optional(self.cpu_power_x10, NO_U16),
            optional(self.cpu_clock_mhz, NO_U16),
            optional(self.gpu_power_x10, NO_U16),
            optional(self.gpu_clock_mhz, NO_U16),
            optional(self.gpu_fan_pct, NO_U8),
        )


def build_sensors_frame(seq: int, s: Sensors) -> bytes:
    return build_frame(TYPE_SENSORS, seq, s.pack())


def build_image_frames(seq_start: int, rgb565_be: bytes, hold_sec: int = 15) -> tuple[bytes, int]:
    """把 240x320 大端 RGB565 图像切分为多帧 IMG_CHUNK + 1 帧 IMG_COMMIT。

    返回 (合并后的字节流, 消耗后的下一个 seq)。
    """
    if len(rgb565_be) != IMG_FRAME_BYTES:
        raise ValueError(f"图像字节数应为 {IMG_FRAME_BYTES}，实际 {len(rgb565_be)}")
    chunks = []
    seq = seq_start & 0xFFFF
    for y in range(0, IMG_HEIGHT, IMG_CHUNK_ROWS):
        rows = min(IMG_CHUNK_ROWS, IMG_HEIGHT - y)
        start = y * IMG_ROW_BYTES
        end = start + rows * IMG_ROW_BYTES
        payload = struct.pack(">HH", y, rows) + rgb565_be[start:end]
        chunks.append(build_frame(TYPE_IMG_CHUNK, seq, payload))
        seq = (seq + 1) & 0xFFFF
    commit_payload = struct.pack(">H", max(0, min(int(hold_sec), 0xFFFF)))
    chunks.append(build_frame(TYPE_IMG_COMMIT, seq, commit_payload))
    seq = (seq + 1) & 0xFFFF
    return b"".join(chunks), seq


def build_mode_frame(seq: int, mode: int) -> bytes:
    """mode: 0=切回硬件页，1=切到最近一张图像常驻页"""
    return build_frame(TYPE_MODE, seq, struct.pack(">B", 1 if mode else 0))
