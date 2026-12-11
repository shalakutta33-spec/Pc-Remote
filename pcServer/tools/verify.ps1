# End-to-end check of pc_remote_server: dump path, then live TCP path.
#
#   powershell -File tools\verify.ps1 -Seconds 6
#
# Exits non-zero on the first failure. Leaves test.h264 and first_idr.h264
# next to the build for inspection.

param(
    [int]$Seconds = 6,
    [int]$Port = 8899,
    [int]$Frames = 120,
    [int]$Monitor = 0
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$exe = Join-Path $root "build\pc_remote_server.exe"
$dump = Join-Path $root "test.h264"
$idr = Join-Path $root "first_idr.h264"
$log = Join-Path $root "verify_server.log"

if (-not (Test-Path $exe)) {
    Write-Host "FAIL: $exe not built" -ForegroundColor Red
    exit 1
}

function Fail($msg) {
    Write-Host "FAIL: $msg" -ForegroundColor Red
    exit 1
}

# ---------------------------------------------------------------- dump path --
Write-Host "`n[1/3] capture -> encode -> Annex-B file" -ForegroundColor Cyan
if (Test-Path $dump) { Remove-Item $dump }
& $exe --dump $dump --frames $Frames --monitor $Monitor
if ($LASTEXITCODE -ne 0) { Fail "server exited $LASTEXITCODE in dump mode" }
if (-not (Test-Path $dump)) { Fail "no dump produced" }
if ((Get-Item $dump).Length -eq 0) { Fail "dump is empty" }

Write-Host "`n[2/3] bitstream validation" -ForegroundColor Cyan
python "$PSScriptRoot\nal_check.py" $dump
if ($LASTEXITCODE -ne 0) { Fail "nal_check rejected the dump" }

# ------------------------------------------------------------- streaming path --
Write-Host "`n[3/3] TCP stream + protocol probe" -ForegroundColor Cyan
if (Test-Path $log) { Remove-Item $log }

$proc = Start-Process -FilePath $exe `
    -ArgumentList "--port", $Port, "--monitor", $Monitor, "--fps", "60" `
    -RedirectStandardOutput $log -RedirectStandardError "$log.err" `
    -PassThru -WindowStyle Hidden

Start-Sleep -Seconds 2
if ($proc.HasExited) {
    Get-Content $log -ErrorAction SilentlyContinue | Select-Object -Last 10
    Fail "server exited before the probe connected"
}

$failed = $false
try {
    python "$PSScriptRoot\stream_probe.py" --host 127.0.0.1 --port $Port --seconds $Seconds --save $idr
    if ($LASTEXITCODE -ne 0) { $failed = $true }
}
finally {
    if (-not $proc.HasExited) { Stop-Process -Id $proc.Id -Force }
}

if ($failed) {
    Write-Host "`nserver log:" -ForegroundColor Yellow
    Get-Content $log -ErrorAction SilentlyContinue | Select-Object -Last 25
    Fail "stream probe rejected the server"
}

Write-Host "`nALL CHECKS PASSED" -ForegroundColor Green
Write-Host "  dump : $dump"
Write-Host "  idr  : $idr"
Write-Host "  log  : $log"
exit 0
