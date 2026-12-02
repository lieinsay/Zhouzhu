param([int]$Port=8648,[string[]]$Groups=@(),[string[]]$Survey=@(),[string]$NativeDir,[string]$PythonExe)
$ErrorActionPreference='Stop'
$url="http://127.0.0.1:$Port"
$running=$null
try {$running=Invoke-RestMethod -Uri "$url/api/catalog" -TimeoutSec 2} catch {}
if ($running) {
    if ($running.service -eq 'zhouzhu-terrain') {
        if ($Groups.Count -or $Survey.Count -or $NativeDir) {throw "端口 $Port 已有正在运行的地形台。开发配置可使用另一个 -Port 和 -NativeDir。"}
        Write-Host "$url/";return
    }
    throw "端口 $Port 已有其他服务。可用 -Port 指定本机端口。"
}
$root=(Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
$generator=Join-Path $root 'extern/skyisle-gen'
$native=Join-Path $root 'build/terrain-lab/native-final'
if ($NativeDir) {$native=[IO.Path]::GetFullPath($NativeDir)}
$python=if ($PythonExe) {$PythonExe} else {Join-Path $env:LOCALAPPDATA 'venvs/skyisle/Scripts/python.exe'}
if (-not (Test-Path -LiteralPath $python -PathType Leaf)) {throw "找不到生成器专用 Python，可用 -PythonExe 指定：$python"}
$options=@()
foreach ($g in $Groups) {$options+=@('--groups',$g)}
foreach ($s in $Survey) {$options+=@('--survey',$s)}
Push-Location $generator
try {
    & $python -X utf8 -B core/build.py --extension-dir $native
    if ($LASTEXITCODE) {throw '地形调查台原生核编译失败'}
    Write-Host "$url/"
    & $python -X utf8 -B (Join-Path $PSScriptRoot 'serve.py') --native-dir $native --port $Port @options
    if ($LASTEXITCODE) {throw '地形调查台退出，请查看端口和日志'}
} finally {Pop-Location}
