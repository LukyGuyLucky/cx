@echo off
call "e:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
cd /d "F:\learning\cxpack\cx\examples\c23probe"
echo ==== b17_static1 ====
F:\learning\cxpack\cx\cx.exe run b17_static1.cx
echo exit=%ERRORLEVEL%
echo.
echo ==== b18_static0 ====
F:\learning\cxpack\cx\cx.exe run b18_static0.cx
echo exit=%ERRORLEVEL%
echo.
echo ==== b19_c11kw ====
F:\learning\cxpack\cx\cx.exe run b19_c11kw.cx
echo exit=%ERRORLEVEL%
echo.
echo ==== b20_bit7 ====
F:\learning\cxpack\cx\cx.exe run b20_bit7.cx
echo exit=%ERRORLEVEL%
echo.
