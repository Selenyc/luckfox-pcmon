# 无窗口启动 sender.py，供计划任务用。
#
# 为什么需要它：uv 建的 venv 里 Scripts\pythonw.exe 和 python.exe 是同一个文件，
# 实际会拉起带控制台的 python.exe，于是弹黑窗口。所以计划任务改为直接用基础
# Python 的 pythonw.exe 运行本脚本，这里再手动把 venv 的 site-packages 加进来。
import runpy
import site
import sys
from pathlib import Path

def main():
    here = Path(__file__).resolve().parent
    site.addsitedir(str(here / ".venv" / "Lib" / "site-packages"))
    sys.path.insert(0, str(here))
    sys.argv = [str(here / "sender.py")] + sys.argv[1:]
    runpy.run_path(str(here / "sender.py"), run_name="__main__")


if __name__ == "__main__":
    main()
