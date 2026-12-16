@echo off
rem cx.cmd —— 独立入口，不污染全局环境
call "e:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
"F:\learning\cxpack\cx\cx.exe" %*