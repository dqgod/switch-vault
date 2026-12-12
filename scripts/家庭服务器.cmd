@echo off
setlocal EnableExtensions DisableDelayedExpansion
chcp 65001 >nul
title Switch Vault
set "HELPER=%~dp0scripts\manage-server.ps1"
if not exist "%HELPER%" set "HELPER=%~dp0manage-server.ps1"
if not exist "%HELPER%" (
 echo 未找到管理助手，请先完整解压发行包。
 pause
 exit /b 1
)
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -File "%HELPER%"
if errorlevel 1 (
 echo 管理助手运行失败。请保留上方提示，也可以通过浏览器直接打开家庭服务器。
 pause
 exit /b 1
)
