param(
    [ValidateSet("x64", "x86", "all")]
    [string]$Arch = "all",
    [switch]$Debug
)

$ErrorActionPreference = "Stop"

$NativeDir = $PSScriptRoot
$BuildDir  = Join-Path $NativeDir "build"
$IncDir    = Join-Path $NativeDir "include"
$ResRc     = Join-Path $NativeDir "res\markpad.rc"
$PeGate    = Join-Path $NativeDir "scripts\check_pe_imports.py"

$GccPath     = "C:\dev\TDM-GCC-64\bin\gcc.exe"
$WindresPath = "C:\dev\TDM-GCC-64\bin\windres.exe"
if (-not (Test-Path $GccPath))     { $GccPath = "gcc" }
if (-not (Test-Path $WindresPath)) { $WindresPath = "windres" }

$Sources = @(
    "src\core\mp_base.c",
    "src\core\mp_code_indent.c",
    "src\core\mp_markdown.c",
    "src\core\mp_numbers.c",
    "src\core\mp_recovery.c",
    "src\core\mp_workbook.c",
    "src\ui\mp_os_compat.c",
    "src\ui\mp_theme.c",
    "src\ui\mp_editor_view.c",
    "src\ui\mp_find_bar.c",
    "src\ui\mp_dialogs.c",
    "src\ui\mp_calc_pane.c",
    "src\ui\mp_sheet_pane.c",
    "src\ui\mp_main.c"
)

$Libs = @(
    "-lusp10",
    "-lgdi32",
    "-luser32",
    "-lcomdlg32",
    "-lcomctl32",
    "-lshell32",
    "-lole32",
    "-ladvapi32",
    "-limm32",
    "-lshlwapi",
    "-lmsimg32"
)

if (-not (Test-Path $BuildDir)) {
    New-Item -ItemType Directory -Path $BuildDir -Force | Out-Null
}

function Build-Target {
    param([string]$TargetArch)

    if ($TargetArch -eq "x64") {
        $ArchFlag    = "-m64"
        $SubsysFlag  = "-Wl,--subsystem,windows:5.02"
        $WindresTgt  = "pe-x86-64"
        $PeTarget    = "xp64"
        $OutExe      = Join-Path $BuildDir "markpad64.exe"
        $TargetGcc     = if ($env:MP_GCC_X64)     { $env:MP_GCC_X64 }     else { $GccPath }
        $TargetWindres = if ($env:MP_WINDRES_X64) { $env:MP_WINDRES_X64 } else { $WindresPath }
    } else {
        $ArchFlag    = "-m32"
        $SubsysFlag  = "-Wl,--subsystem,windows:5.01"
        $WindresTgt  = "pe-i386"
        $PeTarget    = "xp"
        $OutExe      = Join-Path $BuildDir "markpad.exe"
        $TargetGcc     = if ($env:MP_GCC_X86)     { $env:MP_GCC_X86 }     else { $GccPath }
        $TargetWindres = if ($env:MP_WINDRES_X86) { $env:MP_WINDRES_X86 } else { $WindresPath }
    }

    $ObjDir = Join-Path $BuildDir ("obj-" + $TargetArch)
    if (-not (Test-Path $ObjDir)) {
        New-Item -ItemType Directory -Path $ObjDir -Force | Out-Null
    }

    $CommonFlags = @(
        "-std=c11",
        $ArchFlag,
        "-Wall",
        "-Wextra",
        "-Werror",
        "-D_WIN32_WINNT=0x0501",
        "-DWIN32_LEAN_AND_MEAN",
        "-DUNICODE",
        "-D_UNICODE",
        "-I$IncDir"
    )
    if ($Debug) {
        $CommonFlags += @("-O0", "-g")
    } else {
        $CommonFlags += @("-Os", "-DNDEBUG", "-fno-ident", "-ffunction-sections", "-fdata-sections")
    }

    Write-Host "=== Building Markpad ($TargetArch) ==="
    $ObjFiles = New-Object System.Collections.Generic.List[string]

    foreach ($rel in $Sources) {
        $srcPath = Join-Path $NativeDir $rel
        if (-not (Test-Path $srcPath)) {
            throw "Missing source file: $srcPath"
        }
        $baseName = [System.IO.Path]::GetFileNameWithoutExtension($rel)
        $objPath  = Join-Path $ObjDir ($baseName + ".o")
        & $TargetGcc @CommonFlags -c $srcPath -o $objPath
        if ($LASTEXITCODE -ne 0) {
            throw "Compilation failed ($TargetArch): $rel"
        }
        $ObjFiles.Add($objPath)
    }

    $ResObj = Join-Path $ObjDir "markpad.res.o"
    $WindresDefs = @()
    if ($TargetArch -eq "x64") { $WindresDefs += "-DMP_ARCH_X64" }
    & $TargetWindres --target=$WindresTgt @WindresDefs -I (Split-Path $ResRc -Parent) -i $ResRc -o $ResObj
    if ($LASTEXITCODE -ne 0) {
        throw "windres failed ($TargetArch)"
    }
    $ObjFiles.Add($ResObj)

    $LinkFlags = @($ArchFlag, "-municode", "-static-libgcc", $SubsysFlag)
    if ($Debug) {
        $LinkFlags += @("-g")
    } else {
        $LinkFlags += @("-Os", "-s", "-Wl,--gc-sections")
    }

    & $TargetGcc @LinkFlags @ObjFiles @Libs -o $OutExe
    if ($LASTEXITCODE -ne 0) {
        throw "Link failed ($TargetArch): $OutExe"
    }

    $info = Get-Item $OutExe
    $kib  = [math]::Round($info.Length / 1024.0, 1)
    Write-Host ("Built {0}: {1:N0} bytes ({2} KiB)" -f $info.Name, $info.Length, $kib)

    & python -B $PeGate $OutExe --target $PeTarget
    if ($LASTEXITCODE -ne 0) {
        throw "PE import gate failed for $OutExe (--target $PeTarget)"
    }
}

if ($Arch -eq "all" -or $Arch -eq "x64") { Build-Target "x64" }
if ($Arch -eq "all" -or $Arch -eq "x86") { Build-Target "x86" }
