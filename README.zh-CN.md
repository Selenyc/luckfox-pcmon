# pcmon

[English](README.md) | [简体中文](README.zh-CN.md)

pcmon 把电脑的硬件状态显示在一块小屏上。电脑上的 Python 脚本每秒采集一次 CPU、内存、GPU、
显存和网速，通过 USB 虚拟网卡（RNDIS）用 TCP 发给 Luckfox Pico Mini B，板子上的 C 程序
把它画在 2.4 寸 ST7789 屏上。

电脑端还开了一个本机 HTTP 接口，同一台机器上的其他程序可以往屏幕推一整屏图像，显示几秒后
自动切回监控页。

## 屏幕上有什么

- CPU 和 GPU：占用、温度、功耗、频率、风扇，带一条占用进度条
- 内存和显存占用
- 下行、上行网速
- 最近 60 秒的 CPU/GPU 占用曲线和温度曲线
- 温度超过 75℃ 变黄，超过 85℃ 变红，带 3℃ 回差，不会在阈值附近来回闪
- 底部一行状态：帧序号、丢帧数、CRC 错误数；3 秒没收到有效帧就整屏变灰，显示 `DISCONNECTED`

电脑端读不到的项显示 `--`，不会一直显示旧值。

## 需要什么

- 一块跑官方固件的 Luckfox Pico Mini B（RV1103），能通过 USB RNDIS 连上，默认地址 `172.32.0.93`
- 一块 2.4 寸 ST7789 屏，240×320，SPI 接口
- 一台电脑。Windows 功能完整，Linux 和 macOS 能跑但少几项数据，见[平台说明](#平台说明)

### 接线

引脚名以板子丝印为准。

| 屏幕引脚 | 板子引脚 |
|---|---|
| SCL | GPIO1_C1 (SPI0_CLK) |
| SDA | GPIO1_C2 (SPI0_MOSI) |
| CS | GPIO1_C0 (SPI0_CS0) |
| DC | GPIO1_C4 (gpio52) |
| RES | GPIO1_C5 (gpio53) |
| BLK | GPIO1_D0 (gpio56) |

## 工作方式

```
pc/sender.py ──TCP 9000──▶ board/pcmon ──SPI 或 /dev/fb0──▶ ST7789
```

板子是服务端，同一时间只服务一个连接，新连接会顶掉旧连接，所以拔线重插不用重启。
主循环用 `poll()`，超时 1 秒，计时用单调时钟（板子没有 RTC，系统时间不可信）。

帧是二进制、大端，带 CRC-16/CCITT-FALSE 校验：

```
| A5 5A | version(1) | type(1) | seq(2) | len(2) | payload(len) | crc16(2) |
```

一共 5 种帧类型：硬件状态（payload 26 字节）、传感器（功耗、频率、风扇）、图像分片、
图像提交、显示模式切换。CRC 对得上但类型不认识的帧直接跳过，不算错，这样电脑端以后加
新类型也不会把旧板子程序搞坏。字段表见 [docs/design.md](docs/design.md)。

显示有两种后端，用 `-b` 选：

- `fb`（开机有 `/dev/fb0` 就用这个）：设备树 overlay 把屏幕交给内核 fbtft 驱动，程序只往 `/dev/fb0` 写像素
- `spi`：程序自己当驱动，sysfs 控制 GPIO，spidev 发数据和初始化命令

## 板子端构建和部署

板子上的程序是交叉编译、静态链接的（板子是 uClibc），工具链 `arm-linux-gnueabihf-gcc`
来自 Luckfox SDK。`make test` 只用本机 gcc，所以单元测试在任何有 gcc 的 Linux 环境里都能跑。

```bash
cd board
make test        # 本机单元测试，带 ASan 和 UBSan
make             # 交叉编译 board/pcmon
make deploy      # 传程序、启动脚本、overlay 源文件到板子，然后重启服务
```

`make deploy` 默认连 `root@172.32.0.93`，改了板子地址就覆盖：

```bash
make deploy BOARD=root@<ip>
```

板子上：

```sh
/etc/init.d/S99pcmon {start|stop|restart|status}     # pcmon + 守护循环
/etc/init.d/S99overlay {start|stop|status}           # 加载/撤回 fbtft overlay
cat /tmp/pcmon.log                                   # 守护记录和每分钟统计

pcmon -b fb -p 9000 -t 3       # 手动运行：后端、端口、断线判定秒数
pcmon -b spi -s 10000000       # 只有 spi 后端能指定频率
pcmon -b fb -B 100             # 性能测试：假数据连续画 100 帧，打印耗时后退出
```

pcmon 崩了或被杀了，守护循环 2 秒内重新拉起。想永久不用 fb 后端，删掉
`/etc/pcmon/st7789-fbtft.dtbo` 再重启。

## 电脑端运行

```powershell
cd pc
python -m venv .venv
.venv\Scripts\python.exe -m pip install -r requirements.txt

.venv\Scripts\python.exe sender.py -v          # 前台运行，日志打到控制台
powershell -File install_autostart.ps1         # 登录自启，无窗口，日志在 ..\logs\sender.log
powershell -File install_autostart.ps1 -Uninstall
```

`sender.py` 的参数：

| 参数 | 环境变量 | 默认 | 含义 |
|---|---|---|---|
| `--host` | `PCMON_HOST` | `172.32.0.93` | 板子地址（官方固件 RNDIS 默认地址） |
| `--port` | | `9000` | 板子上的 TCP 端口 |
| `--bind` | `PCMON_BIND` | 不绑定 | 本机源地址 |
| `--interval` | | `1.0` | 采样间隔秒数 |
| `--api-port` | | `9001` | 本机 HTTP 端口，0 表示关闭 |
| `--api-token` | `PCMON_API_TOKEN` | 空 | 本机 HTTP 接口的访问令牌 |
| `--log` | | 控制台 | 日志文件路径 |
| `-v` | | 关 | 每帧打一条日志 |

关于 `--bind`：默认不绑定源地址，因为 `172.32.0.100` 只存在于插了 USB 网卡的那台机器上，
绑一个不存在的地址会直接报 WinError 10049。但如果你所在的网络有透明代理，它会照单全收
地接受发往 `172.32.x.x` 的连接然后把数据丢掉，程序以为连上了，板子却什么都不显示。
这种情况下用 `--bind` 指定本机 USB 网卡地址：网卡不在时连接会立刻失败，而不是假装连上。

重连等待时间 5、10、20、40、60 秒递增，封顶 60 秒。同一种连接错误只在第一次记完整日志，
之后每 10 分钟汇总一条，这样长时间断线不会把断线起点的记录挤掉。

## 本机 HTTP 推图接口

`sender.py` 只监听 `127.0.0.1:9001`，机器外面连不上。

| 方法 | 路径 | 请求体 / 查询参数 |
|---|---|---|
| GET | `/health` | 返回 `{"ok": true, "connected": 是否连着板子}` |
| GET | `/metrics` | 返回最近一次采集到的全部数值 |
| POST | `/image?hold=15` | 请求体正好 153600 字节：240×320 大端 RGB565 |
| POST | `/mode?mode=0` 或 `1` | 无请求体；0 切回监控页，1 切到最近一张图 |

```powershell
# 推一帧，显示 10 秒
Invoke-WebRequest -Uri "http://127.0.0.1:9001/image?hold=10" -Method Post -InFile frame.rgb565
# 切回监控页
Invoke-WebRequest -Uri "http://127.0.0.1:9001/mode?mode=0" -Method Post
```

安全边界：

- 端口只绑 `127.0.0.1`，局域网里的其他机器连不上
- 设了 `--api-token` / `PCMON_API_TOKEN` 之后，每个请求都要带 `X-API-Token: <token>` 或
  `Authorization: Bearer <token>`，不带或不对一律 401；令牌比较用定长时间算法
- 不设令牌时，本机任何程序都能推图，这是默认行为
- `Content-Length`、`hold`、`mode` 不是整数时回 400，请求不会进发送队列

推图队列最多 4 项，满了丢最旧的，屏幕最后显示的总是最新那一帧。推图请求会立刻唤醒发送
循环，不用等下一个 1 秒的采样节拍。

## 平台说明

Windows 是完整支持的平台：

- CPU、内存、网速来自 psutil
- GPU 占用、温度、显存、功耗、频率、风扇来自 NVML（`nvidia-ml-py`）
- CPU 温度、功耗、频率来自 MSI Afterburner 的共享内存（`afterburner.py`）。Windows 下
  读 CPU 温度另外需要内核驱动，而 Afterburner 本来就在后台跑，普通权限读它的共享内存
  就行。Afterburner 没运行时这三项发"没有数据"
- `install_autostart.ps1` 注册计划任务：登录后 15 秒启动，另外每 1 分钟触发一次做看门狗

Linux 和 macOS 跑的是同一个 `sender.py`，区别有这些：

- `afterburner.py` 在非 Windows 上什么都不返回，CPU 温度、功耗、频率显示 `--`
- 有 NVIDIA 驱动并装了 `nvidia-ml-py` 时 NVML 正常工作，否则 GPU 那几项显示 `--`
- 没有自启脚本，用 systemd、launchd 或者你自己习惯的方式
- 板子端需要交叉工具链，本机单元测试只要普通 gcc

## 字体和许可证

代码是 MIT 许可，见 [LICENSE](LICENSE)。

`board/src/font.h` 是生成的，不是手写的。`pc/gen_font.py` 用一个开源等宽字体把
ASCII 32~126 渲染成两套点阵：8×16 和 16×32。仓库里这份是用 **Cascadia Mono** 生成的，
它的许可证是 SIL Open Font License 1.1。字体文件本身没有放进这个仓库。

换一个字体重新生成：

```bash
cd pc
python -m pip install -r requirements-dev.txt   # 装 Pillow
python gen_font.py                              # 按候选列表找系统里装了的字体
python gen_font.py --font /path/to/SomeMono.ttf # 或者直接指定
```

脚本会依次找 Cascadia Mono、DejaVu Sans Mono、Liberation Mono、JetBrains Mono。
字号是自动定的：往下试到最宽的字符不超出格子为止；生成的文件头里会写明用的哪个字体、
什么许可证。

## 测试

```bash
cd pc
python -m unittest discover -v     # 协议、退避和日志节流、本机 HTTP 接口

cd ../board
make test                          # C 端本机测试，带 ASan 和 UBSan
```

## 目录

```
board/    板子端 C 程序
  src/      main.c lcd.c ui.c protocol.c history.c alarm.c，生成的 font.h
  tests/    本机单元测试和入库的测试向量
  dts/      st7789-fbtft.dts，fb 后端用的设备树 overlay
pc/       电脑端 Python
  sender.py            采集、发送、本机推图接口、单实例
  protocol.py          帧格式，和 board/src/protocol.c 是同一份
  afterburner.py       读 MSI Afterburner 的共享内存
  fault_inject.py      故意给板子发坏数据
  gen_font.py          生成 board/src/font.h
  gen_vectors.py       生成 board/tests/vectors.bin
  run_hidden.py        无窗口启动 sender.py
  install_autostart.ps1  Windows 计划任务
scripts/  S99overlay 和 S99pcmon，装到板子的 /etc/init.d
docs/     design.md
```
