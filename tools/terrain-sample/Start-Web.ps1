param([int]$Port = 8647,[switch]$Creep,[switch]$Shores,[switch]$Channel,[switch]$PreviousWeather,[switch]$WholeIsland,[switch]$Body3D)
$ErrorActionPreference = 'Stop'
if ($Body3D) {
    if (!$PSBoundParameters.ContainsKey('Port')) { $Port = 8672 }
    $url = "http://127.0.0.1:$Port"
    $review = "$url/water.html?run=seed42-body3d&node=6068&island=1&year=0&day=85&seconds=27000&station=4"
    $service = $null
    try { $service = Invoke-RestMethod -Uri "$url/api/runs" -TimeoutSec 2 } catch {}
    if ($service) {
        if ($service.runs.run_id -contains 'seed42-body3d') { Write-Host $review; return }
        throw "端口 $Port 上是另一个服务。可用 -Port 指定样板端口。"
    }
    $root = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
    $output = Join-Path $root 'build/island-body-6068'
    $native = Join-Path $output 'native'
    $python = Join-Path $env:LOCALAPPDATA 'venvs/skyisle/Scripts/python.exe'
    $sourceArgs = @()
    $baseline = Join-Path $output 'baseline/groups/6068'
    if (Test-Path -LiteralPath "$baseline/stamp.json") {
        $sourceArgs = @('--group', $baseline, '--planet-run', (Join-Path $root 'extern/skyisle-gen/out/seed42'))
    }
    & $python -X utf8 (Join-Path $PSScriptRoot 'register_body3d_web.py') --out $output @sourceArgs
    if ($LASTEXITCODE) { throw '三维连续底子水系透视登记失败' }
    Write-Host $review
    & $python -X utf8 (Join-Path $root 'tools/water-view/serve.py') --port $Port --out "$output/web" --native-dir $native --water-cache "$output/views-water" --water-sources "$output/sources.json"
    if ($LASTEXITCODE) { throw '三维连续底子水系透视服务退出' }
    return
}
if ($Creep -and !$PSBoundParameters.ContainsKey('Port')) { $Port=8651 }
if ($Shores -and !$PSBoundParameters.ContainsKey('Port')) { $Port=8652 }
if ($Channel -and !$PSBoundParameters.ContainsKey('Port')) { $Port=8655 }
if ($WholeIsland) { $PreviousWeather=$true }
if ($PreviousWeather) { $Channel=$true; if (!$PSBoundParameters.ContainsKey('Port')) { $Port=8657 } }
$run=if ($PreviousWeather) {'seed42-terrain-v6-history'} elseif ($Channel) {'seed42-terrain-v6'} elseif ($Shores) {'seed42-terrain-v5'} elseif ($Creep) {'seed42-terrain-v4'} else {'seed42-terrain-v3'}
$url = "http://127.0.0.1:$Port"
$reviewDay=if ($PreviousWeather) {72} else {85}
$review = "$url/water.html?run=$run&node=6068&island=1&day=$reviewDay&seconds=27000&station=4"
if ($WholeIsland) { $review="$url/water.html?run=$run&node=6068&island=1&year=0&day=94&seconds=27000" }
$service = $null
try { $service = Invoke-RestMethod -Uri "$url/api/runs" -TimeoutSec 2 } catch {}
if ($service) {
    if ($service.runs.run_id -contains $run) { Write-Host $review; return }
    throw "端口 $Port 上是另一个服务。可用 -Port 指定样板端口。"
}
$root = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
$generator = Join-Path $root 'extern/skyisle-gen'
$output = Join-Path $root ('build/terrain-sample-' + $(if ($Channel) {'v6'} elseif ($Shores) {'v5'} elseif ($Creep) {'v4'} else {'v3'}))
if ($PreviousWeather) {$output=Join-Path $root 'build/dry-season-6068'}
$python = Join-Path $env:LOCALAPPDATA 'venvs/skyisle/Scripts/python.exe'
Push-Location $generator
try {
    $native = Join-Path $output $(if ($Creep -or $Shores -or $Channel) {'native'} else {'native-final'})
    if (-not (Test-Path "$native/_core*.pyd")) {
        & $python core/build.py --extension-dir $native
        if ($LASTEXITCODE) { throw '样板核心编译失败' }
    }
    $prepareArgs=@('--use-shipped')
    if ($Creep) {
        $prepareArgs=@('--creep')
        if (Test-Path -LiteralPath "$output/groups/6068/stamp.json") { $prepareArgs+='--publish-existing' }
        elseif (Test-Path -LiteralPath "$root/game/planet/terrain-sample-v4/groups/6068/stamp.json") { $prepareArgs+='--use-shipped' }
    }
    if ($Shores) {
        $prepareArgs=@('--shores')
        if (Test-Path -LiteralPath "$output/groups/6068/stamp.json") { $prepareArgs+='--publish-existing' }
        elseif (Test-Path -LiteralPath "$root/game/planet/terrain-sample-v5/groups/6068/stamp.json") { $prepareArgs+='--use-shipped' }
    }
    if ($Channel) {
        $prepareArgs=@('--channel')
        if (Test-Path -LiteralPath "$output/groups/6068/stamp.json") { $prepareArgs+='--publish-existing' }
        elseif (Test-Path -LiteralPath "$root/game/planet/terrain-sample-v6/groups/6068/stamp.json") { $prepareArgs+='--use-shipped' }
    }
    if ($PreviousWeather) {
        $prepareArgs=@('--channel','--previous-weather-year')
        if (Test-Path -LiteralPath "$output/groups/6068/stamp.json") { $prepareArgs+='--publish-existing' }
        elseif (Test-Path -LiteralPath "$root/game/planet/terrain-sample-v6-history/groups/6068/stamp.json") { $prepareArgs+='--use-shipped' }
    }
    & $python -X utf8 (Join-Path $PSScriptRoot 'prepare.py') @prepareArgs
    if ($LASTEXITCODE) { throw '样板数据登记失败' }
    Write-Host $review
    & $python -X utf8 (Join-Path $root 'tools/water-view/serve.py') --port $Port --out "$output/web" --native-dir $native --water-cache "$output/views" --water-sources "$output/sources.json"
    if ($LASTEXITCODE) { throw '样板调试台退出，请检查端口或日志' }
} finally {
    Pop-Location
}
