# F:\learning\cxpack\cx\rebuild.ps1   —— 本地工具，不入库
param([string]$Probe)

cmake --build build --config Release --target cx
if ($LASTEXITCODE -ne 0) {
    Write-Host "BUILD FAILED — cx.exe NOT copied" -ForegroundColor Red
    exit $LASTEXITCODE
}

Copy-Item .\build\Release\cx.exe .\cx.exe -Force
Write-Host ("synced cx.exe <- build\Release  ({0})" -f (Get-Item .\cx.exe).LastWriteTime)

if ($Probe) {
    Push-Location 'F:\learning\cxpack\probes\cmacros'
    cmd /c "cx $Probe > o.txt 2> e.txt"
    "exit=$LASTEXITCODE"
    Get-Content e.txt
    Pop-Location
}