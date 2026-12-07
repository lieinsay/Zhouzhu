param([ValidateSet('terrain','coarse','fine','receiver','revised')][string]$Mode='terrain',[int]$Port=0)
$ErrorActionPreference='Stop'
$root=(Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
$recipe=Get-Content -LiteralPath (Join-Path $PSScriptRoot 'river-review-paths.json') -Raw -Encoding utf8 | ConvertFrom-Json
$work=Join-Path $root $recipe.work
$python=Join-Path $env:LOCALAPPDATA 'venvs/skyisle/Scripts/python.exe'
if ($Mode -eq 'terrain') {
    if (!$Port) {$Port=8660}
    $report=Join-Path $work $recipe.report
    if (!(Test-Path -LiteralPath $report)) {throw '缺少已实测的主河对照，制备步骤见 terrain-sample/README.md。'}
    $url="http://127.0.0.1:$Port/reach.html?case=terrain-sample-receiver6&day=94"
    $probe="http://127.0.0.1:$Port/reach-data/report.json"
    $server=Join-Path $root 'tools/terrain-view/serve.py'
    $arguments=@('--port',$Port,'--native-dir',(Join-Path $work $recipe.terrain_native),'--reach-report',$report)
    foreach($entry in $recipe.groups.PSObject.Properties) {
        $groups=Join-Path $work $entry.Value
        if (Test-Path -LiteralPath $groups) {$arguments+=@('--groups',($entry.Name+'='+$groups))}
    }
} else {
    $entry=$recipe.water.$Mode
    if (!$Port) {$Port=$entry.port}
    $package=Join-Path $work $entry.package
    $sources=Join-Path $package 'sources.json'
    if (!(Test-Path -LiteralPath $sources)) {throw '缺少该档正式群包，制备步骤见 terrain-sample/README.md。'}
    $url="http://127.0.0.1:$Port/water.html?run=$($entry.run)&node=6068&island=1&year=0&day=94&seconds=27000&station=8"
    $probe="http://127.0.0.1:$Port/api/runs"
    $server=Join-Path $root 'tools/water-view/serve.py'
    $arguments=@('--port',$Port,'--out',(Join-Path $package 'web'),'--native-dir',(Join-Path $work $entry.native),
                 '--water-cache',(Join-Path $package 'views'),'--water-sources',$sources)
}
$current=$null
try {$current=Invoke-RestMethod -Uri $probe -TimeoutSec 3} catch {}
if ($current) {
    if (($Mode -eq 'terrain' -and $current.cases.source -contains 'terrain-sample-receiver6') -or
        ($Mode -ne 'terrain' -and $current.runs.run_id -contains $entry.run)) {
        Write-Output $url
        return
    }
    throw "端口 $Port 上是另一份服务"
}
Write-Output $url
& $python -B -X utf8 $server @arguments
if ($LASTEXITCODE) {throw '主河调查服务退出，请核对端口和登记源包'}
