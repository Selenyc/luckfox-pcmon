# 在 WSL 里运行：
#   make          交叉编译板子上的 pcmon（静态链接，板子是 uClibc）
#   make test     用电脑本机 gcc 编译并运行单元测试（协议、历史缓冲、告警、监视、显示）
#   make deploy   装到板子上（程序、启动脚本、设备树 overlay），然后重启服务

CROSS   ?= arm-linux-gnueabihf-
CC      := $(CROSS)gcc
HOSTCC  ?= gcc
CFLAGS  ?= -O2 -Wall -Wextra -std=gnu99
# 板子地址：172.32.0.93 是 Luckfox Pico 官方固件里 USB RNDIS 网卡的默认地址。
# 改了板子的 IP 就覆盖它：make deploy BOARD=root@<ip>
BOARD   ?= root@172.32.0.93

SRCS := src/main.c src/lcd.c src/ui.c src/protocol.c src/history.c src/alarm.c
HDRS := $(wildcard src/*.h)
SANITIZE := -fsanitize=address,undefined -g

all: pcmon

pcmon: $(SRCS) $(HDRS)
	$(CC) $(CFLAGS) -static -o $@ $(SRCS)

tests/test_protocol: tests/test_protocol.c src/protocol.c src/protocol.h
	$(HOSTCC) $(CFLAGS) $(SANITIZE) -o $@ tests/test_protocol.c src/protocol.c

tests/test_history: tests/test_history.c src/history.c src/history.h
	$(HOSTCC) $(CFLAGS) $(SANITIZE) -o $@ tests/test_history.c src/history.c

tests/test_alarm: tests/test_alarm.c src/alarm.c src/alarm.h
	$(HOSTCC) $(CFLAGS) $(SANITIZE) -o $@ tests/test_alarm.c src/alarm.c

tests/test_monitor: tests/test_monitor.c $(SRCS) $(HDRS)
	$(HOSTCC) $(CFLAGS) $(SANITIZE) -o $@ $< $(filter-out src/main.c,$(SRCS))

tests/test_display: tests/test_display.c src/lcd.c src/ui.c src/history.c $(HDRS)
	$(HOSTCC) $(CFLAGS) $(SANITIZE) -o $@ $< src/history.c

test: tests/test_protocol tests/test_history tests/test_alarm tests/test_monitor tests/test_display
	./tests/test_protocol tests/vectors.bin
	./tests/test_history
	./tests/test_alarm
	./tests/test_monitor
	./tests/test_display

# 装到板子上：程序放 /usr/bin，启动脚本放 /etc/init.d，overlay 源文件传过去用板子上的 dtc 编译
# 流程：先在本地把 pcmon 编好（deploy 依赖 pcmon）→ 停服务、备份旧二进制 → 传新文件到
#       /usr/bin/pcmon.new → 板上编译 overlay、换上新二进制、启动服务。
# dtc 或启动失败时旧二进制原样保留（或从 pcmon.bak 恢复），板子不会停在半坏的状态。
deploy: pcmon
	ssh $(BOARD) '/etc/init.d/S99pcmon stop 2>/dev/null; mkdir -p /etc/pcmon /var/log/pcmon; chmod 700 /var/log/pcmon; if [ -f /usr/bin/pcmon ]; then cp -p /usr/bin/pcmon /usr/bin/pcmon.bak; fi; true'
	scp pcmon $(BOARD):/usr/bin/pcmon.new
	scp ../scripts/S99pcmon ../scripts/S99overlay $(BOARD):/etc/init.d/
	scp dts/st7789-fbtft.dts $(BOARD):/etc/pcmon/
	ssh $(BOARD) 'cd /etc/pcmon && dtc -q -I dts -O dtb -o st7789-fbtft.dtbo st7789-fbtft.dts && \
		mv -f /usr/bin/pcmon.new /usr/bin/pcmon && \
		chmod 755 /usr/bin/pcmon /etc/init.d/S99pcmon /etc/init.d/S99overlay && \
		if /etc/init.d/S99overlay start && /etc/init.d/S99pcmon start; then \
			echo "部署完成"; \
		else \
			echo "启动失败，恢复旧二进制"; \
			if [ -f /usr/bin/pcmon.bak ]; then mv -f /usr/bin/pcmon.bak /usr/bin/pcmon; fi; \
			exit 1; \
		fi'

clean:
	rm -f pcmon tests/test_protocol tests/test_history tests/test_alarm tests/test_monitor tests/test_display

.PHONY: all test deploy clean
