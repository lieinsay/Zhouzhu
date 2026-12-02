param([int]$Port = 8647)
$ErrorActionPreference = 'Stop'
$url = "http://127.0.0.1:$Port"
$review = "$url/water.html?run=seed42-terrain-v3&node=6068&island=1&day=85&seconds=27000&station=4"
$service = $null
try { $service = Invoke-RestMethod -Uri "$url/api/runs" -TimeoutSec 2 } catch {}
if ($service) {
    if ($service.runs.run_id -contains 'seed42-terrain-v3') { Write-Host $review; return }
    throw "端口 $Port 上是另一个服务。可用 -Port 指定样板端口。"
}
$root = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
$generator = Join-Path $root 'extern/skyisle-gen'
$output = Join-Path $root 'build/terrain-sample-v3'
$python = Join-Path $env:LOCALAPPDATA 'venvs/skyisle/Scripts/python.exe'
Push-Location $generator
try {
    $native = Join-Path $output 'native-final'
    if (-not (Test-Path "$native/_core*.pyd")) {
        & $python core/build.py --extension-dir $native
        if ($LASTEXITCODE) { throw '样板核心编译失败' }
    }
    & $python -X utf8 (Join-Path $PSScriptRoot 'prepare.py') --use-shipped
    if ($LASTEXITCODE) { throw '样板数据登记失败' }
    Write-Host $review
    & $python -X utf8 (Join-Path $root 'tools/water-view/serve.py') --port $Port --out "$output/web" --native-dir $native --water-cache "$output/views" --water-sources "$output/sources.json"
    if ($LASTEXITCODE) { throw '样板调试台退出，请检查端口或日志' }
} finally {
    Pop-Location
}
