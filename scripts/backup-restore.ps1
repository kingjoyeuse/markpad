[CmdletBinding()]
param(
    [string]$Snapshot = 'latest',
    [Parameter(Mandatory = $true)]
    [string]$Target,
    [string]$Include,
    [switch]$AllowOverwriteLive
)

$ErrorActionPreference = 'Stop'

$repoRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$repoName = Split-Path -Leaf $repoRoot
$repoTag  = ($repoName.ToLowerInvariant() -replace '[^a-z0-9]+', '-').Trim('-')
$resolvedTarget = [IO.Path]::GetFullPath($Target)

if (!$AllowOverwriteLive -and ($resolvedTarget.Equals($repoRoot, [StringComparison]::OrdinalIgnoreCase) -or $resolvedTarget.Equals((Split-Path -Parent $repoRoot), [StringComparison]::OrdinalIgnoreCase))) {
    throw "Refusing to restore directly over live repo path '$resolvedTarget'. Restore to a fresh folder first, or pass -AllowOverwriteLive explicitly."
}

$cfgFile = Join-Path $env:USERPROFILE '.config\markpad-backup\config.json'
if (!(Test-Path -LiteralPath $cfgFile -PathType Leaf)) {
    throw "Backup config not found at '$cfgFile'."
}
$cfg = Get-Content -LiteralPath $cfgFile -Raw | ConvertFrom-Json

$wingetLinks = Join-Path $env:LOCALAPPDATA 'Microsoft\WinGet\Links'
if ((Test-Path -LiteralPath $wingetLinks) -and ($env:Path -notlike "*$wingetLinks*")) {
    $env:Path = "$wingetLinks;$env:Path"
}

$resticExe = (Get-Command restic -ErrorAction Stop).Source

$argsList = @(
    '-r', $cfg.resticRepo,
    '--password-file', $cfg.passwordFile,
    '-o', 'rclone.timeout=5m',
    '--retry-lock', '5m',
    'restore', $Snapshot,
    '--target', $resolvedTarget
)
if ($Snapshot -eq 'latest') {
    $argsList += @('--tag', "repo:$repoTag")
}
if ($Include) {
    $argsList += @('--include', $Include)
}

Write-Host "BACKUP_RESTORE [$repoTag]: snapshot='$Snapshot' target='$resolvedTarget'"
& $resticExe @argsList
exit $LASTEXITCODE
