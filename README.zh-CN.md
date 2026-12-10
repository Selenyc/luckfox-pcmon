# pcmon

[![CI](https://github.com/Selenyc/luckfox-pcmon/actions/workflows/ci.yml/badge.svg)](https://github.com/Selenyc/luckfox-pcmon/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/release/Selenyc/luckfox-pcmon)](https://github.com/Selenyc/luckfox-pcmon/releases/latest)

[English](README.md) | [简体中文](README.zh-CN.md)

pcmon 把电脑的硬件状态显示在一块小屏上。电脑上的 Python 脚本每秒采集一次 CPU、内存、GPU、
显存和网速，通过 USB 虚拟网卡（RNDIS）用 TCP 发给 Luckfox Pico Mini B，板子上的 C 程序
把它画在 2.4 寸 ST7789 屏上。

电脑端还可以开一个本机 HTTP 接口，同一台机器上的其他程序可以往屏幕推一整屏图像，显示几秒后
自动切回监控页。这个接口默认是关的，要显式开启才监听。

## 屏幕上有什么

- CPU 和 GPU：占用、温度、功耗、频率、风扇，带一条占用进度条
- 内存和显存占用
- 下行、上行网速
- 最近 60 秒的 CPU/GPU 占用曲线和温度曲线
- 温度超过 75℃ 变黄，超过 85℃ 变红，带 3℃ 回差，不会在阈值附近来回闪
- 底部一行状态：帧序号、丢帧数、CRC 错误数；3 秒没收到有效帧就整屏变灰，显示 `DISCONNECTED`。
  它的意思是遥测超时：多数情况是链路断了或卡住，但 TCP 连接还连着、电脑端却没发来可用数据时也会这样

电脑端读不到的项显示 `--`，不会一直显示旧值。

## 需要什么

- 一块跑官方固件的 Luckfox Pico Mini B（RV1103），能通过 USB RNDIS 连上，默认地址 `172.32.0.93`
- 一块 2.4 寸 ST7789 屏，240×320，SPI 接口
- 一台装了 Python 3.11 或更新版本的电脑。发送程序在 Windows、Linux、macOS 上都能跑，但能读到
  哪些数据取决于装了什么：
  - CPU 占用、内存、网速只要 `psutil`
  - GPU 占用、温度、显存、功耗、频率、风扇需要 NVIDIA 显卡 + 正常工作的驱动 + NVML（`nvidia-ml-py`）
  - CPU 温度、功耗、频率是从 MSI Afterburner 的共享内存读的，需要 Windows 上跑着 Afterburner；
    没有的话这三项显示 `--`

  详见[平台说明](#平台说明)

### 接线

引脚名以板子丝印为准。板子是 3.3V 系统：屏幕 VCC 接板子的 3.3V，GND 接板子 GND，不要接 5V。
信号脚都是 3.3V CMOS，常见的 ST7789 模块引脚也是 3.3V 逻辑，直接连即可，不用电平转换。

| 屏幕引脚 | 板子引脚 |
|---|---|
| VCC | 3.3V |
| GND | GND |
| SCL | GPIO1_C1 (SPI0_CLK) |
| SDA | GPIO1_C2 (SPI0_MOSI) |
| CS | GPIO1_C0 (SPI0_CS0) |
| DC | GPIO1_C4 (gpio52) |
| RES | GPIO1_C5 (gpio53) |
| BLK | GPIO1_D0 (gpio56) |

## 从 Releases 下载安装

到 [GitHub Releases](https://github.com/Selenyc/luckfox-pcmon/releases) 下载对应版本的文件。
一个 Release 只有两个文件：

- `luckfox-pcmon-v1.0.1-windows-pc.zip`：电脑端
- `SHA256SUMS.txt`：上面这个归档的 SHA-256

Linux 可用 `sha256sum -c SHA256SUMS.txt` 校验，Windows 可用 `Get-FileHash -Algorithm SHA256`
计算后与对应条目核对。

**Release 里没有预编译好的板端二进制。** 板端程序静态链接了 Ubuntu 的 glibc，分发这种二进制
需要随包附上 glibc 的完整 LGPL 2.1 对应源码材料，所以这里只发电脑端预打包和源码：板端程序请
自己用 `make -C board` 交叉编译，见[板子端构建和部署](#板子端构建和部署)。GitHub 给每个 Release
自动附带的源码归档足够完成编译。

### Windows PC 端 Python 运行包（`.zip`）

解压 `luckfox-pcmon-v1.0.1-windows-pc.zip`，安装 Python 3.11 或更新版本，再按
[电脑端运行](#电脑端运行)安装依赖、启动发送程序。板子改过地址时，用 `--host` 或 `PCMON_HOST`
指向新地址。读不到 MSI Afterburner 数据时，CPU 温度、功耗和频率显示 `--`。NVML 不可用时，
GPU 和显存读数显示 `--`。CPU 占用、内存和网速仍由 psutil 提供。

版本改动见 [CHANGELOG.md](CHANGELOG.md)。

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
新类型也不会把旧板子程序搞坏。字段表见 [docs/design.md](https://github.com/Selenyc/luckfox-pcmon/blob/main/docs/design.md)。

显示有两种后端，用 `-b` 选：

- `fb`（开机有 `/dev/fb0` 就用这个）：设备树 overlay 把屏幕交给内核 fbtft 驱动，程序只往 `/dev/fb0` 写像素
- `spi`：程序自己当驱动，sysfs 控制 GPIO，spidev 发数据和初始化命令

## 板子端构建和部署

板端程序需要交叉编译、静态链接。Linux 或 WSL 可以用 `arm-linux-gnueabihf-gcc`
（`apt install gcc-arm-linux-gnueabihf`），也可以把 `CROSS` 设为兼容 SDK 工具链的前缀。
`make test` 用本机 GCC 跑 ASan 和 UBSan 单测。

```bash
cd board
make test        # 本机单元测试，带 ASan 和 UBSan
make             # 交叉编译 board/pcmon
make deploy      # 传程序、启动脚本、overlay 源文件到板子，然后重启服务
```

`make deploy` 会先在本地把程序编好，把板上旧的 `/usr/bin/pcmon` 备份成 `/usr/bin/pcmon.bak`，
新程序先传到 `/usr/bin/pcmon.new`，等 overlay 编译通过才换上去；服务启动失败时把备份恢复回去。
它默认连 `root@172.32.0.93`。改过板子地址时，先设置板上的 `/etc/pcmon/listen-ip`，
再指定 SSH 地址。

```bash
make deploy BOARD=root@<ip>
```

不想用 `make deploy`，可以手动装：把 `board/pcmon`、`scripts/S99pcmon`、`scripts/S99overlay`、
`board/dts/st7789-fbtft.dts` 传到板子，用 root 执行：

```sh
if [ -x /etc/init.d/S99pcmon ]; then /etc/init.d/S99pcmon stop; fi
mkdir -p /etc/pcmon /var/log/pcmon && chmod 700 /var/log/pcmon
cp pcmon /usr/bin/pcmon
cp S99pcmon S99overlay /etc/init.d/
cp st7789-fbtft.dts /etc/pcmon/
chmod 755 /usr/bin/pcmon /etc/init.d/S99pcmon /etc/init.d/S99overlay
```

先在板子固件中打开 SPI0。SPI 后端需要 `/dev/spidev0.0` 和 sysfs GPIO 支持。

用 framebuffer 后端时，固件需要支持 fbtft/ST7789 和 Luckfox 的 configfs overlay 接口，
GPIO1 的 phandle 也要和仓库里的 DTS 一致。板上装好 `dtc` 后，先编译并加载 overlay，再启动服务。
`/dev/fb0` 已经存在时 `S99overlay` 会拒绝加载，避免把别的显示设备当成这块屏：

```sh
dtc -q -I dts -O dtb -o /etc/pcmon/st7789-fbtft.dtbo /etc/pcmon/st7789-fbtft.dts &&
  /etc/init.d/S99overlay start && /etc/init.d/S99pcmon start
```

直接用 SPI 时，无需生成 DTBO。已经启用 framebuffer 的话，先停服务、卸载 overlay，再把 DTBO
改名，避免下次开机重新加载。

```sh
/etc/init.d/S99pcmon stop && /etc/init.d/S99overlay stop &&
  mv /etc/pcmon/st7789-fbtft.dtbo /etc/pcmon/st7789-fbtft.dtbo.disabled
```

确认 `/dev/spidev0.0` 可用后，执行 `/etc/init.d/S99pcmon start` 即可用 SPI 启动。
如果改过板子的 RNDIS IPv4 地址，启动服务前把新地址单独写进 `/etc/pcmon/listen-ip`。
手动启动时也可以用 `pcmon -a <板端IP>` 指定监听地址。

板子上：

```sh
/etc/init.d/S99pcmon {start|stop|restart|status}     # pcmon + 守护循环
/etc/init.d/S99overlay {start|stop|status}           # 加载/撤回 fbtft overlay
cat /var/log/pcmon/pcmon.log                        # 守护记录和每分钟统计
cat /var/log/pcmon/overlay.log                      # overlay 加载和撤回

pcmon -b fb -p 9000 -t 3       # 手动运行：后端、端口、断线判定秒数
pcmon -b spi -s 10000000       # 只有 spi 后端能指定频率
pcmon -b fb -B 100             # 性能测试：假数据连续画 100 帧，打印耗时后退出
```

pcmon 退出后，守护循环等 2 秒再启动；`stop` 按 `/var/run/pcmon.pid` 里记的进程号精准停，
不再 `killall`。日志在 `/var/log/pcmon`（权限 700，只有 root 能进）。

### 网络

板端在 TCP 9000 上监听，没有任何鉴权：能连到这个地址的东西都能往屏幕上画。只在电脑和板子之间
那条隔离的 USB RNDIS 点对点链路上用，不要暴露到共享网络里。

`172.32.0.93` 是 Luckfox Pico 官方固件里 USB RNDIS 网卡的默认地址，它不属于 RFC 1918 私网网段，
路由器和代理不会把它当私网地址对待：只把它配在 RNDIS 网卡上，不要加成通用路由。
电脑端需要手动设置 RNDIS 地址时，可以用 `172.32.0.100`（示例），掩码 `255.255.255.0`，
请选和板子同一网段且未被占用的地址。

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
| `--enable-http` | `PCMON_ENABLE_HTTP` | 关 | 开启本机推图 HTTP 接口 |
| `--api-port` | | `9001` | 本机 HTTP 端口，只在接口开启时生效，0 表示不开 |
| `--api-token` | `PCMON_API_TOKEN` | 空 | 本机 HTTP 接口的访问令牌 |
| `--log` | | 控制台 | 日志文件路径 |
| `-v` | | 关 | 每帧打一条日志 |

默认情况下发送程序只采集和发送，不监听任何本机端口。

默认不绑定源地址。`172.32.0.100` 是电脑端 RNDIS 示例地址，绑定本机网卡没有的地址会报
WinError 10049。如果你所在的网络有透明代理，它可能会照样接受发往 `172.32.x.x` 的连接然后把
数据丢掉，程序以为连上了，板子却什么都不显示。
这种情况下用 `--bind` 指定本机 USB 网卡地址：网卡不在时连接会立刻失败，而不是假装连上。

重连等待时间 5、10、20、40、60 秒递增，封顶 60 秒。同一种连接错误只在第一次记完整日志，
之后每 10 分钟汇总一条，这样长时间断线不会把断线起点的记录挤掉。

## 本机 HTTP 推图接口

这个接口**默认是关的**，要用 `--enable-http`（或 `PCMON_ENABLE_HTTP=1`）显式开启。
开启后只监听 `127.0.0.1:9001`，机器外面连不上。用 `install_autostart.ps1` 注册的计划任务
运行时，可以设置用户环境变量 `PCMON_ENABLE_HTTP=1`，或者在任务的参数里加 `--enable-http`。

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

- 不加 `--enable-http` / `PCMON_ENABLE_HTTP=1` 时根本不监听
- 端口只绑 `127.0.0.1`，局域网里的其他机器连不上
- 设了 `--api-token` / `PCMON_API_TOKEN` 之后，每个请求都要带 `X-API-Token: <token>` 或
  `Authorization: Bearer <token>`，不带或不对一律 401；令牌比较用定长时间算法
- 不设令牌时，本机任何程序都能推图
- `Content-Length` 超过 2 MB 一律 413 并断开，请求体不会被读进内存
- 每个连接有 5 秒 socket 超时，对方开了连接又不出数据也占不住请求线程
- `Content-Length`、`hold`、`mode` 不是整数时回 400，请求不会进发送队列

推图队列最多 4 项，满了丢最旧的，屏幕最后显示的总是最新那一帧。推图请求会立刻唤醒发送
循环，不用等下一个 1 秒的采样节拍。

## 平台说明

各平台跑的是同一个 `sender.py`，区别只在于能读到哪些传感器。

Windows：

- CPU、内存、网速来自 psutil
- GPU 占用、温度、显存、功耗、频率、风扇来自 NVML（`nvidia-ml-py`），需要 NVIDIA 显卡和驱动
- CPU 温度、功耗、频率来自 MSI Afterburner 的共享内存（`afterburner.py`）。Windows 下
  读 CPU 温度另外需要内核驱动，而 Afterburner 本来就在后台跑，普通权限读它的共享内存
  就行。Afterburner 没运行时这三项发"没有数据"，屏幕上显示 `--`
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
它的许可证是 SIL Open Font License 1.1。Windows PC 端运行包附带 `THIRD_PARTY_NOTICES.md`，其中有版权
声明和完整许可文本。[第三方许可声明](https://github.com/Selenyc/luckfox-pcmon/blob/main/THIRD_PARTY_NOTICES.md)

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
                                   # （默认关闭、请求体上限 2 MB、5 秒超时）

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
