param(
    [Parameter(Mandatory=$true)][string]$Source,
    [Parameter(Mandatory=$true)][string]$Output
)

$repo = Split-Path $PSScriptRoot -Parent
$exe  = Join-Path $repo 'build\Release\cx.exe'
$tmp  = Join-Path $repo 'tmp\gen-checks.out'
New-Item -ItemType Directory -Force (Split-Path $tmp) | Out-Null

cmd /c "`"$exe`" -typecheck `"$Source`" -Wno-unused --error-limit=0 > `"$tmp`" 2>&1"

$diags = @{}
foreach ($line in Get-Content $tmp) {
    if ($line -match '^.+?:(\d+):(\d+): (error|warning|note): (.+)$') {
        $ln = [int]$Matches[1]
        if (-not $diags.ContainsKey($ln)) { $diags[$ln] = @() }
        $diags[$ln] += [pscustomobject]@{ Col = [int]$Matches[2]; Sev = $Matches[3]; Msg = $Matches[4] }
    }
}

$body = Get-Content $Source
$out  = New-Object System.Collections.Generic.List[string]

if ($diags.Count -gt 0) {
    $out.Add('// RUN: %not %cx -typecheck %s -Wno-unused --error-limit=0 2>&1 | %FileCheck %s')
} else {
    $out.Add('// RUN: %cx -typecheck %s -Wno-unused')
}
$out.Add('')

for ($i = 0; $i -lt $body.Count; $i++) {
    $ln = $i + 1
    if ($diags.ContainsKey($ln)) {
        $group = @($diags[$ln] | Sort-Object Col)
        for ($j = 0; $j -lt $group.Count; $j++) {
            $d = $group[$j]
            $out.Add("// CHECK: [[@LINE+$($group.Count - $j)]]:$($d.Col): $($d.Sev): $($d.Msg)")
        }
    }
    $out.Add($body[$i])
}

$full = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Output)
[System.IO.File]::WriteAllLines($full, $out, (New-Object System.Text.UTF8Encoding $false))
Write-Host "wrote $Output"
