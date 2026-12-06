[CmdletBinding()]
param(
    [string]$Label = 'checkpoint',
    [switch]$Status,
    [switch]$IfDue,
    [int]$IntervalMinutes = 30,
    [switch]$DryRun
)

$ErrorActionPreference = 'Stop'

$repoRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$repoName = Split-Path -Leaf $repoRoot
$repoTag  = ($repoName.ToLowerInvariant() -replace '[^a-z0-9]+', '-').Trim('-')

$cfgDir  = Join-Path $env:USERPROFILE '.config\markpad-backup'
$cfgFile = Join-Path $cfgDir 'config.json'
if (!(Test-Path -LiteralPath $cfgFile -PathType Leaf)) {
    throw "Backup config not found at '$cfgFile'. Run initial Google Drive backup setup first."
}
$cfg = Get-Content -LiteralPath $cfgFile -Raw | ConvertFrom-Json

# Ensure WinGet-installed rclone and restic are always discoverable by restic's rclone backend.
$wingetLinks = Join-Path $env:LOCALAPPDATA 'Microsoft\WinGet\Links'
if ((Test-Path -LiteralPath $wingetLinks) -and ($env:Path -notlike "*$wingetLinks*")) {
    $env:Path = "$wingetLinks;$env:Path"
}

function Read-BackupState {
    param([string]$Path)
    $state = @{}
    if (Test-Path -LiteralPath $Path -PathType Leaf) {
        $raw = Get-Content -LiteralPath $Path -Raw
        if ($raw.Trim()) {
            $parsed = $raw | ConvertFrom-Json
            foreach ($p in $parsed.PSObject.Properties) {
                $state[$p.Name] = $p.Value
            }
        }
    }
    return $state
}

$state = Read-BackupState -Path $cfg.stateFile
$lastEntry = $state[$repoTag]
$elapsedMinutes = $null
if ($lastEntry -and $lastEntry.lastBackupUtc) {
    $lastTime = [DateTimeOffset]::Parse($lastEntry.lastBackupUtc)
    $elapsedMinutes = [math]::Round(([DateTimeOffset]::UtcNow - $lastTime).TotalMinutes, 1)
}

if ($Status) {
    if ($null -eq $elapsedMinutes) {
        Write-Host "BACKUP_STATUS [$repoTag]: NEVER_BACKED_UP (due now)"
    } else {
        $dueText = if ($elapsedMinutes -ge $IntervalMinutes) { "DUE (>= ${IntervalMinutes}m)" } else { "OK (< ${IntervalMinutes}m)" }
        Write-Host "BACKUP_STATUS [$repoTag]: last='$($lastEntry.lastBackupUtc)' label='$($lastEntry.label)' elapsed=${elapsedMinutes}m status=$dueText"
    }
    exit 0
}

if ($IfDue -and $null -ne $elapsedMinutes -and $elapsedMinutes -lt $IntervalMinutes) {
    Write-Host "BACKUP_NOT_DUE [$repoTag]: ${elapsedMinutes}m elapsed (< ${IntervalMinutes}m threshold; last label='$($lastEntry.label)')."
    exit 0
}

$rcloneExe = (Get-Command rclone -ErrorAction Stop).Source
$resticExe = (Get-Command restic -ErrorAction Stop).Source

$remotes = & $rcloneExe listremotes
if ($remotes -notcontains "$($cfg.remoteName):") {
    throw "rclone remote '$($cfg.remoteName):' is not configured. Run: rclone config create $($cfg.remoteName) drive scope=drive"
}

if (!(Test-Path -LiteralPath $cfg.passwordFile -PathType Leaf)) {
    throw "Restic password file not found at '$($cfg.passwordFile)'."
}

$safeLabel = ($Label.ToLowerInvariant() -replace '[^a-z0-9._-]+', '-').Trim('-')
if (!$safeLabel) { $safeLabel = 'checkpoint' }

$excludes = @(
    '.git',
    'node_modules',
    '**/__pycache__',
    '*.pyc',
    'dist/.release-build',
    'test-results',
    'tests/artifacts',
    '*.tmp',
    '*.bak',
    '*.log'
)

$resticArgs = @(
    '-r', $cfg.resticRepo,
    '--password-file', $cfg.passwordFile,
    '-o', 'rclone.timeout=5m',
    '-o', 'rclone.args=serve restic --stdio --drive-chunk-size 64M --tpslimit 8',
    '--retry-lock', '10m',
    '--pack-size', '64',
    'backup', $repoRoot,
    '--tag', "repo:$repoTag",
    '--tag', "label:$safeLabel"
)
foreach ($pattern in $excludes) {
    $resticArgs += @('--iexclude', $pattern)
}
if ($DryRun) {
    $resticArgs += '--dry-run'
}

Write-Host "BACKUP_START [$repoTag]: repo='$repoRoot' label='$safeLabel' dryRun=$($DryRun.IsPresent)"
$sw = [Diagnostics.Stopwatch]::StartNew()
& $resticExe @resticArgs
$exitCode = $LASTEXITCODE
$sw.Stop()
if ($exitCode -ne 0) {
    throw "restic backup failed with exit code $exitCode."
}

if (!$DryRun) {
    $mutex = [Threading.Mutex]::new($false, 'Local\MarkpadBackupState')
    $acquired = $false
    try {
        try { $acquired = $mutex.WaitOne(15000) } catch [Threading.AbandonedMutexException] { $acquired = $true }
        $state = Read-BackupState -Path $cfg.stateFile
        $state[$repoTag] = [ordered]@{
            lastBackupUtc   = [DateTimeOffset]::UtcNow.ToString('o')
            label           = $safeLabel
            repoRoot        = $repoRoot
            durationSeconds = [math]::Round($sw.Elapsed.TotalSeconds, 1)
        }
        $tmpState = $cfg.stateFile + '.tmp.' + $PID
        [IO.File]::WriteAllText($tmpState, ($state | ConvertTo-Json -Depth 4), [Text.UTF8Encoding]::new($false))
        [IO.File]::Copy($tmpState, $cfg.stateFile, $true)
        Remove-Item -LiteralPath $tmpState -Force -ErrorAction SilentlyContinue
    }
    finally {
        if ($acquired) { $mutex.ReleaseMutex() }
        $mutex.Dispose()
    }
    Write-Host "BACKUP_DONE [$repoTag]: label='$safeLabel' duration=$([math]::Round($sw.Elapsed.TotalSeconds, 1))s"
} else {
    Write-Host "BACKUP_DRY_RUN_DONE [$repoTag]: duration=$([math]::Round($sw.Elapsed.TotalSeconds, 1))s"
}
