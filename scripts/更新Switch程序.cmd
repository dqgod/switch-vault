@echo off
chcp 65001 >nul
setlocal
title Switch Vault
cd /D "%~dp0" || exit /b 1
echo Switch Vault 0.2.6
echo 请先退出客户端，连接 USB 并在 DBI 打开 MTP。
echo 本工具只向普通 SD 卡的 switch/switch-vault 写入本项目程序和许可。
echo 新程序回读核验后，原有 0.1.0、0.1.2、0.2.0、0.2.1、0.2.2、0.2.3、0.2.4-rc1、0.2.4 或 0.2.5 程序会保留为带摘要的 .nro 备份。
echo 配对、配置、下载和游戏进度都会保留。中断时可使用同一发行包重试。
choice /M "现在安装或更新客户端吗"
if not "%errorlevel%"=="1" exit /b
set "CHECK=%TEMP%\SwitchVault-Verify"
powershell.exe -NoProfile -File ".\scripts\deploy-switch.ps1" -Package ".\switch\switch-vault" -VerifyDirectory "%CHECK%" -ChecksumFile ".\SHA256SUMS.txt" -Deploy
if errorlevel 1 (
 echo 本次未完成核验，请保留现有文件。检查连接后可以用同一发行包重试。
 echo 如提示文件冲突或摘要不一致，请保留上方信息，不要手动覆盖。
 pause
 exit /b 1
)
echo 程序已回读核验。可以退出 DBI，启动 switch-vault.nro。
pause
