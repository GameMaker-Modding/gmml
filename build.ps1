param(
    [ValidateSet("Release", "Debug", "RelWithDebInfo")]
    [string]$Config = "Release",
    [string]$Version = ""
)

$ErrorActionPreference = "Stop"

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $vswhere)) {
    throw "vswhere.exe not found. Please install Visual Studio with C++ Desktop Development."
}
$vsPath = & $vswhere -latest -products * -property installationPath
if (-not $vsPath) {
    throw "No Visual Studio installation found."
}

$vcvars64 = Join-Path $vsPath "VC\Auxiliary\Build\vcvars64.bat"
$vcvars32 = Join-Path $vsPath "VC\Auxiliary\Build\vcvars32.bat"

function Invoke-VsBuild {
    param([string]$Arch, [string]$Vcvars, [string]$BuildDir, [string]$Targets)
    Write-Host "`n=== Building GMML ($Arch, $Config) ===" -ForegroundColor Cyan
    # Align console codepage with system ANSI codepage so Ninja's msvc_deps_prefix matches cl.exe /showIncludes.
    $acp = [System.Globalization.CultureInfo]::CurrentCulture.TextInfo.ANSICodePage
    $verArg = if ($Version) { " -DGMML_VERSION=$Version" } else { "" }
    $cmd = "chcp $acp >nul && `"$Vcvars`" && cmake -B $BuildDir -G Ninja -DCMAKE_BUILD_TYPE=$Config$verArg && cmake --build $BuildDir --target $Targets"
    cmd.exe /c $cmd
    if ($LASTEXITCODE -ne 0) {
        throw "Build failed for $Arch ($LASTEXITCODE)"
    }
}

Invoke-VsBuild -Arch "x64" -Vcvars $vcvars64 -BuildDir "build-x64" -Targets "gmml_core gmml_launcher gmml_cli"
Invoke-VsBuild -Arch "x86" -Vcvars $vcvars32 -BuildDir "build-x86" -Targets "gmml_core gmml_inject_x86"

Write-Host "`n=== Build Complete ===" -ForegroundColor Green
Get-ChildItem "build\bin" | Select-Object Name, Length, LastWriteTime | Format-Table -AutoSize
