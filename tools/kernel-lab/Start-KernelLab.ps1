param(
    [int]$Port = 4190,
    [string]$Pack = "game/planet/seed42/groups/6068",
    [switch]$NoBrowser
)

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$Exe = Join-Path $RepoRoot "cmake-build-debug\zhouzhu_world_kernel_lab.exe"
if (-not (Test-Path $Exe)) {
    Write-Error "未找到 $Exe，请先用 VSLANG=1033 编译目标 zhouzhu_world_kernel_lab。"
    exit 1
}

if (-not $NoBrowser) {
    Start-Process "http://127.0.0.1:$Port/" | Out-Null
}

Push-Location $RepoRoot
try {
    & $Exe --serve --port $Port --pack $Pack
} finally {
    Pop-Location
}
