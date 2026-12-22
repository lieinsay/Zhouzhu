param([string]$PythonExecutable)
# 管理员 PowerShell：仅为舟渚资产台放行 EasyTier 局域网（10.144.144.0/24 -> 10.144.144.3:4180）。
$ErrorActionPreference = 'Stop'
$hubPython = if ($PythonExecutable) {
    (Resolve-Path -LiteralPath $PythonExecutable).Path
} else {
    (Get-Command python -CommandType Application | Select-Object -First 1).Source
}
if (-not $hubPython) {
    throw '未找到 Python，请先配置 python 命令。'
}

$ruleName = 'Zhouzhu-AssetHub-Python4180-EasyTier'
$existing = Get-NetFirewallRule -Name $ruleName -ErrorAction SilentlyContinue
if ($existing) {
    throw '同名规则已存在，请核对现有规则；脚本不会覆盖已有防火墙配置。'
}

New-NetFirewallRule `
    -Name $ruleName `
    -DisplayName 'Zhouzhu Asset Hub Python 4180 EasyTier LAN' `
    -Direction Inbound `
    -Action Allow `
    -Protocol TCP `
    -LocalPort 4180 `
    -LocalAddress 10.144.144.3 `
    -RemoteAddress 10.144.144.0/24 `
    -Program $hubPython `
    -Profile Any

Write-Host "已放行：$hubPython -> 10.144.144.3:4180（仅允许 10.144.144.0/24 访问）"
