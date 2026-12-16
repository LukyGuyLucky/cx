@echo off
call "e:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
cd /d "F:\learning\cxpack\cx\examples\c23probe"
set CX=F:\learning\cxpack\cx\cx.exe

call :run b09_ifdef.cx
call :run b10_file.cx
call :run b11_stderr.cx
call :run b12_windows.cx

echo ==== b10_out.txt ====
if exist b10_out.txt (type b10_out.txt) else (echo (file NOT created))
goto :eof

:run
echo ==== %1 ====
"%CX%" run %1
echo exit=%ERRORLEVEL%
echo.
goto :eof
