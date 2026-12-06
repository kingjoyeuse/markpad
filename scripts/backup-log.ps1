[CmdletBinding()]
param(
    [switch]$All,
    [int]$Limit = 20,
    [string[]]$Diff
)

$ErrorActionPreference = 'Stop'

$repoRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$repoName = Split-Path -Leaf $repoRoot
$repoTag  = ($repoName.ToLowerInvariant() -replace '[^a-z0-9]+', '-').Trim('-')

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

if ($Diff -and $Diff.Count -eq 2) {
    & $resticExe -r $cfg.resticRepo --password-file $cfg.passwordFile -o rclone.timeout=5m --retry-lock 5m diff $Diff[0] $Diff[1]
    exit $LASTEXITCODE
}

$argsList = @('-r', $cfg.resticRepo, '--password-file', $cfg.passwordFile, '-o', 'rclone.timeout=5m', '--retry-lock', '5m', 'snapshots', '--latest', "$Limit")
if (!$All) {
    $argsList += @('--tag', "repo:$repoTag")
}

& $resticExe @argsList
exit $LASTEXITCODE
