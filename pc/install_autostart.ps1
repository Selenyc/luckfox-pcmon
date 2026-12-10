# 把 sender.py 注册成"登录时自动运行"的计划任务（无窗口，日志写到 ..\logs\sender.log）
#
# 用法：
#   powershell -File install_autostart.ps1             安装并立即启动
#   powershell -File install_autostart.ps1 -Uninstall  停止并删除
#
# 前提：pc\.venv 里已经装好 psutil 和 nvidia-ml-py（见 requirements.txt）

param([switch]$Uninstall)

$ErrorActionPreference = 'Stop'
$TaskName = 'pcmon-sender'

if ($Uninstall) {
    Stop-ScheduledTask -TaskName $TaskName -ErrorAction SilentlyContinue
    Unregister-ScheduledTask -TaskName $TaskName -Confirm:$false -ErrorAction SilentlyContinue
    Write-Output "已删除计划任务 $TaskName"
    return
}

$PcDir = $PSScriptRoot
$LogDir = Join-Path (Split-Path $PcDir -Parent) 'logs'
# 注意：不能用 .venv\Scripts\pythonw.exe——uv 生成的它和 python.exe 是同一个文件，
# 会拉起带控制台的 python.exe 弹黑窗口。改用基础 Python 的 pythonw.exe + run_hidden.py。
$VenvCfg = Join-Path $PcDir '.venv\pyvenv.cfg'
if (-not (Test-Path $VenvCfg)) { throw "找不到 $VenvCfg，先建虚拟环境" }
$PyHome = ((Get-Content $VenvCfg | Where-Object { $_ -match '^home\s*=' }) -replace '^home\s*=\s*', '').Trim()
$Pythonw = Join-Path $PyHome 'pythonw.exe'

if (-not (Test-Path $Pythonw)) { throw "找不到 $Pythonw，先建虚拟环境" }
New-Item -ItemType Directory -Force $LogDir | Out-Null

$action = New-ScheduledTaskAction -Execute $Pythonw `
    -Argument "run_hidden.py --log `"$LogDir\sender.log`"" -WorkingDirectory $PcDir
# 登录后延迟 15 秒再启动，等网卡和显卡驱动就绪。
$logon = New-ScheduledTaskTrigger -AtLogOn -User $env:USERNAME
$logon.Delay = 'PT15S'
# 兜底：从现在起每 1 分钟触发一次（不设结束时间）。sender 还在跑时这次触发按
# IgnoreNew 被忽略；sender 崩溃或被结束后，最多 1 分钟就会被重新拉起。
# 实测踩过的两个坑：
#  - "失败后重启"（RestartCount）不管用：进程被杀后任务记录的是"成功完成"，不会重启
#  - 把重复设在登录触发器上也不行：要等下一次登录才开始重复，本次登录内不生效
$watchdog = New-ScheduledTaskTrigger -Once -At (Get-Date) -RepetitionInterval (New-TimeSpan -Minutes 1)
$trigger = @($logon, $watchdog)
# 不限运行时长，用电池时也运行
$settings = New-ScheduledTaskSettingsSet -ExecutionTimeLimit ([TimeSpan]::Zero) `
    -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -MultipleInstances IgnoreNew
$principal = New-ScheduledTaskPrincipal -UserId $env:USERNAME -LogonType Interactive -RunLevel Limited

Register-ScheduledTask -TaskName $TaskName -Action $action -Trigger $trigger -Settings $settings `
    -Principal $principal -Description 'pcmon：把电脑硬件状态发给 Luckfox 小屏' -Force | Out-Null
Start-ScheduledTask -TaskName $TaskName
Write-Output "已注册并启动计划任务 $TaskName，日志：$LogDir\sender.log"
