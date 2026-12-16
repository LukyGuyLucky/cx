@echo off
call "e:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
cd /d "F:\learning\cxpack\cx\examples\c23probe"
call :r b13_ver.cx
call :r b14_generic.cx
call :r b15_tgmath.cx
call :r b16_bitfield.cx
goto :eof

:r
echo ==== %1 ====
F:\learning\cxpack\cx\cx.exe run %1
echo exit=%ERRORLEVEL%
echo.
goto :eof
