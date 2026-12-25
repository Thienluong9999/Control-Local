param(
    [ValidateSet("Release", "Debug")]
    [string]$Config = "Release"
)

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $PSScriptRoot
$BuildDir = Join-Path $Root "build"
$Vcvars = "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"
$Cmake = "C:\Program Files\CMake\bin\cmake.exe"
$NinjaCmd = Get-Command ninja -ErrorAction SilentlyContinue
if ($NinjaCmd) {
    $Ninja = $NinjaCmd.Source
} else {
    $Ninja = Get-ChildItem "$env:LOCALAPPDATA\Microsoft\WinGet\Packages" -Filter "ninja.exe" -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1 -ExpandProperty FullName
}

if (-not (Test-Path $Vcvars)) { throw "vcvars64.bat not found: $Vcvars" }
if (-not (Test-Path $Cmake)) { throw "cmake.exe not found: $Cmake" }
if (-not (Test-Path $Ninja)) { throw "ninja.exe not found: $Ninja" }

$cmdLine = "`"$Vcvars`" && `"$Cmake`" -S `"$Root`" -B `"$BuildDir`" -G Ninja -DCMAKE_MAKE_PROGRAM=`"$Ninja`" -DCMAKE_BUILD_TYPE=$Config && `"$Cmake`" --build `"$BuildDir`" --config $Config"
cmd.exe /c $cmdLine
if ($LASTEXITCODE -ne 0) {
    throw "Build failed with exit code $LASTEXITCODE"
}
Write-Host "Build succeeded ($Config) -> $BuildDir"
