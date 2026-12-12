param(
    [ValidateSet("Release", "Debug")]
    [string]$Config = "Release",
    [switch]$SkipTests,
    [switch]$Clean
)

$ErrorActionPreference = "Stop"

$projectDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$preset = if ($Config -eq "Debug") { "x64-debug" } else { "x64-release" }
$buildDir = Join-Path $projectDir "build\$preset"
$addonPath = Join-Path $buildDir "rtx3070_vram_shield.addon64"

function Find-VsDevCmd {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path $vswhere) {
        $installPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if ($installPath) {
            $candidate = Join-Path $installPath "Common7\Tools\VsDevCmd.bat"
            if (Test-Path $candidate) {
                return $candidate
            }
        }
    }
    $fallback = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\Common7\Tools\VsDevCmd.bat"
    if (Test-Path $fallback) {
        return $fallback
    }
    throw "Could not locate Visual Studio VsDevCmd.bat with x64 MSVC tools."
}

$vsDevCmd = Find-VsDevCmd
Write-Host "[build.ps1] Using VsDevCmd: $vsDevCmd" -ForegroundColor Cyan
Write-Host "[build.ps1] Project Dir: $projectDir | Preset: $preset" -ForegroundColor Cyan

$testCmd = if ($SkipTests) {
    "echo [build.ps1] Skipping CTest."
} else {
    "ctest --preset $preset --output-on-failure -V"
}

$cleanFlag = if ($Clean) { " --clean-first" } else { "" }

# Force English MSVC diagnostics (VSLANG=1033) so Ninja parses "Note: including file:" header dependencies accurately.
$cmdLine = "set VSLANG=1033 && call `"$vsDevCmd`" -arch=amd64 -host_arch=amd64 -no_logo && cd /d `"$projectDir`" && cmake --preset $preset && cmake --build --preset $preset$cleanFlag && $testCmd && dumpbin /exports `"$addonPath`""

& cmd.exe /c $cmdLine
if ($LASTEXITCODE -ne 0) {
    throw "Build or verification failed with exit code $LASTEXITCODE"
}

Write-Host "[build.ps1] SUCCESS: Built $addonPath" -ForegroundColor Green
