@echo off
call "e:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
cd /d "F:\learning\cxpack\cx\examples\c23probe"
set CX=F:\learning\cxpack\cx\cx.exe

echo ==== ENV CHECK ====
echo VSINSTALLDIR      = %VSINSTALLDIR%
echo VCToolsInstallDir = %VCToolsInstallDir%
echo WindowsSdkDir     = %WindowsSdkDir%
where link.exe
where clang-cl.exe
echo.

call :run a01_doc_atoi.cx
call :run b01_atoi.cx
call :run b02_abs.cx
call :run b03_printf.cx
call :run b06_fnmacro.cx
call :run b07_puts.cx
call :run b08_strlen.cx
goto :eof

:run
echo ==== %1 ====
"%CX%" run %1
echo exit=%ERRORLEVEL%
echo.
goto :eof
