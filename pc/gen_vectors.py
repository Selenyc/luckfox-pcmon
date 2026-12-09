"""生成测试向量文件，给 C 端单元测试用，用来确认两边对帧格式的理解一致。

输出几帧连在一起的二进制文件（同时也测了粘包）：
  帧 1: type 1，seq=1，下面 VEC1 的值
  帧 2: type 1，seq=65535，下面 VEC2 的值（各字段取边界值）
  帧 3: type 2，seq=2，SENS1
  帧 4: type 2，seq=3，SENS2（全部"没有数据"）
C 测试里写死了同样的期望值。
"""
import sys
from pathlib import Path

from protocol import HwStatus, Sensors, build_hw_frame, build_sensors_frame

VEC1 = HwStatus(123, 0xFFFF, 14567, 31890, 42, 61, 3499, 16303, 1234, 56)
VEC2 = HwStatus(1000, 755, 0xFFFFFFFF, 0xFFFFFFFF, 100, 0xFF, 0xFFFF, 0xFFFF, 0xFFFFFFFF, 0)
SENS1 = Sensors(523, 5615, 3240, 2730, 35)
SENS2 = Sensors()


def main():
    out = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parent.parent / "board/tests/vectors.bin"
    data = (build_hw_frame(1, VEC1) + build_hw_frame(65535, VEC2)
            + build_sensors_frame(2, SENS1) + build_sensors_frame(3, SENS2))
    out.write_bytes(data)
    print(f"写入 {out}，{len(data)} 字节")


if __name__ == "__main__":
    main()
