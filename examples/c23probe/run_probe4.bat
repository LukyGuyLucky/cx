@echo off
call "e:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
cd /d "F:\learning\cxpack\cx\examples\c23probe"
echo ==== b13b ====
F:\learning\cxpack\cx\cx.exe run b13b_ver.cx
echo exit=%ERRORLEVEL%
echo.
echo ==== b16b ====
F:\learning\cxpack\cx\cx.exe run b16b_bits.cx
echo exit=%ERRORLEVEL%
echo.
