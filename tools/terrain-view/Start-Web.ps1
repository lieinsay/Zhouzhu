param([int]$Port=8648,[string[]]$Groups=@(),[string[]]$Survey=@(),[string]$NativeDir,[string]$PythonExe,[switch]$Creep,[switch]$Shores,[switch]$Channel,[switch]$Lowflow,[switch]$Banks,[switch]$Body3D,[switch]$Terrain3D)
$ErrorActionPreference='Stop'
if ($Terrain3D) {
    if (!$PSBoundParameters.ContainsKey('Port')) { $Port=8668 }
    $url="http://127.0.0.1:$Port/terrain3d.html?run=seed42-body3d&node=6068&island=1"
    try { $ver=Invoke-RestMethod -Uri "http://127.0.0.1:$Port/api/island/terrain3d/version" -TimeoutSec 2 } catch { $ver=$null }
    if ($ver -and $ver.service -eq 'zhouzhu-terrain3d') { Write-Output $url; return }
    $root=(Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
    $output=Join-Path $root 'build/island-body-6068'
    $native=Join-Path $output 'native'
    $python=if($PythonExe){$PythonExe}else{Join-Path $env:LOCALAPPDATA 'venvs/skyisle/Scripts/python.exe'}
    & $python -B -X utf8 (Join-Path $root 'tools/terrain-sample/register_body3d_web.py') --out $output | Out-Null
    if ($LASTEXITCODE) { throw '三维连续地形透视登记失败' }
    Write-Output $url
    & $python -B -X utf8 (Join-Path $root 'tools/water-view/serve.py') --port $Port --out "$output/web" --native-dir $native --water-cache "$output/views-terrain3d" --water-sources "$output/sources.json"
    if ($LASTEXITCODE) { throw '岛屿地形与地下 3D 透视服务启动失败' }
    return
}
if ($Body3D) {
    if (!$PSBoundParameters.ContainsKey('Port')) { $Port=8666 }
    $url="http://127.0.0.1:$Port/body3d.html"
    try { $registered=Invoke-RestMethod -Uri "http://127.0.0.1:$Port/api/materials" -TimeoutSec 2 } catch { $registered=$null }
    if ($registered -and $registered.materials) { Write-Output $url; return }
    $python=if($PythonExe){$PythonExe}else{Join-Path $env:LOCALAPPDATA 'venvs/skyisle/Scripts/python.exe'}
    Write-Output $url
    & $python -B -X utf8 (Join-Path $PSScriptRoot 'island_body_server.py') --port $Port
    if ($LASTEXITCODE) {throw '整岛三维连续底子验收台启动失败，请核对登记图集及端口'}
    return
}
if ($Banks) {
    if (!$PSBoundParameters.ContainsKey('Port')) { $Port=8665 }
    $url="http://127.0.0.1:$Port/banks.html?site=upper&layer=water&day=85"
    try { $registered=Invoke-RestMethod -Uri "http://127.0.0.1:$Port/api/variants" -TimeoutSec 3 } catch { $registered=$null }
    if ($registered -and ($registered | Where-Object { $_.id -in @('natural','aligned','sections','corners') })) { Write-Output $url; return }
    $python=if($PythonExe){$PythonExe}else{Join-Path $env:LOCALAPPDATA 'venvs/skyisle/Scripts/python.exe'}
    Write-Output $url
    & $python -B -X utf8 (Join-Path $PSScriptRoot 'curve_banks_server.py') --port $Port
    if ($LASTEXITCODE) {throw '曲线岸线网页启动失败，请核对登记图集及端口'}
    return
}
if ($Creep -and !$PSBoundParameters.ContainsKey('Port')) { $Port=8650 }
if ($Shores -and !$PSBoundParameters.ContainsKey('Port')) { $Port=8653 }
if ($Channel -and !$PSBoundParameters.ContainsKey('Port')) { $Port=8654 }
if ($Lowflow -and !$PSBoundParameters.ContainsKey('Port')) { $Port=8656 }
$url="http://127.0.0.1:$Port"
$review=if ($Lowflow) {"$url/lowflow.html"} elseif ($Channel) {"$url/channel.html"} elseif ($Shores) {"$url/shore.html"} elseif ($Creep) {"$url/?source=terrain-sample-v4&node=6068&island=1&station=corner&mode=base&level=1124.9499768318951"} else {"$url/"}
$running=$null
try {$running=Invoke-RestMethod -Uri "$url/api/catalog" -TimeoutSec 2} catch {}
if ($running) {
    if ($running.service -eq 'zhouzhu-terrain') {
        if ($Groups.Count -or $Survey.Count -or $NativeDir) {throw "端口 $Port 已有正在运行的地形台。开发配置可使用另一个 -Port 和 -NativeDir。"}
        if ($Creep -and 'terrain-sample-v4' -notin $running.datasets.id) {throw "端口 $Port 正运行早期调查台。可用 -Port 指定空闲端口启动坡面输土对照。"}
        if ($Shores -and !$running.shore_review) {throw "端口 $Port 的源包与河湖岸对比记录不匹配。请核对样板目录和报告。"}
        if ($Channel -and !$running.channel_review) {throw "端口 $Port 的源包与跨日河槽测量记录不匹配。"}
        if ($Lowflow -and !$running.lowflow_review) {throw "端口 $Port 的床面、天气或检查点与枯水实测不匹配。"}
        Write-Host $review;return
    }
    throw "端口 $Port 已有其他服务。可用 -Port 指定本机端口。"
}
$root=(Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
$generator=Join-Path $root 'extern/skyisle-gen'
$native=Join-Path $root 'build/terrain-lab/native-final'
if ($Creep) { $native=Join-Path $root 'build/terrain-sample-v4/native' }
if ($Shores) { $native=Join-Path $root 'build/terrain-sample-v5/native' }
if ($Channel) { $native=Join-Path $root 'build/terrain-sample-v6/native' }
if ($Lowflow) { $native=Join-Path $root 'build/dry-season-6068/native' }
if ($NativeDir) {$native=[IO.Path]::GetFullPath($NativeDir)}
$python=if ($PythonExe) {$PythonExe} else {Join-Path $env:LOCALAPPDATA 'venvs/skyisle/Scripts/python.exe'}
if (-not (Test-Path -LiteralPath $python -PathType Leaf)) {throw "找不到生成器专用 Python，可用 -PythonExe 指定：$python"}
$options=@()
foreach ($g in $Groups) {$options+=@('--groups',$g)}
foreach ($s in $Survey) {$options+=@('--survey',$s)}
Push-Location $generator
try {
    if (!($Shores -or $Channel -or $Lowflow) -or !(Test-Path "$native/_core*.pyd")) {
        & $python -X utf8 -B core/build.py --extension-dir $native
        if ($LASTEXITCODE) {throw '地形调查台原生核编译失败'}
    }
    if ($Channel -and !($Groups -like 'terrain-sample-v6=*') -and
        !(Test-Path -LiteralPath "$root/build/terrain-sample-v6/groups/6068/stamp.json") -and
        !(Test-Path -LiteralPath "$root/game/planet/terrain-sample-v6/groups/6068/stamp.json")) {
        & $python -X utf8 -B (Join-Path $root 'tools/terrain-sample/prepare.py') --channel
        if ($LASTEXITCODE) {throw '河槽候选制包失败'}
    }
    if ($Shores -and !($Groups -like 'terrain-sample-v5=*') -and
        !(Test-Path -LiteralPath "$root/build/terrain-sample-v5/groups/6068/stamp.json") -and
        !(Test-Path -LiteralPath "$root/game/planet/terrain-sample-v5/groups/6068/stamp.json")) {
        & $python -X utf8 -B (Join-Path $root 'tools/terrain-sample/prepare.py') --shores
        if ($LASTEXITCODE) {throw '河湖岸样板制包失败'}
    }
    if ($Creep -and !($Groups -like 'terrain-sample-v4=*') -and
        !(Test-Path -LiteralPath "$root/build/terrain-sample-v4/groups/6068/stamp.json") -and
        !(Test-Path -LiteralPath "$root/game/planet/terrain-sample-v4/groups/6068/stamp.json")) {
        & $python -X utf8 -B (Join-Path $root 'tools/terrain-sample/prepare.py') --creep
        if ($LASTEXITCODE) {throw '坡面输土样板制包失败'}
    }
    Write-Host $review
    & $python -X utf8 -B (Join-Path $PSScriptRoot 'serve.py') --native-dir $native --port $Port @options
    if ($LASTEXITCODE) {throw '地形调查台退出，请查看端口和日志'}
} finally {Pop-Location}
