param(
    [string]$Version = "v1.4.1",
    [switch]$IncludeLocalConfig,
    [string]$OutDir = ""
)

$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"
$Root = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot ".."))
if ([string]::IsNullOrWhiteSpace($OutDir)) {
    $OutDir = Join-Path $Root "dist"
}

$BuildDir = Join-Path $Root "build"
foreach ($exe in @("ControlLocal.exe")) {
    if (-not (Test-Path (Join-Path $BuildDir $exe))) {
        throw "Missing $exe in $BuildDir. Run scripts\build.ps1 -Config Release first."
    }
}

$Suffix = if ($IncludeLocalConfig) { "local" } else { "win64" }
$PkgName = "ControlLocal-$Version-$Suffix"
$StageDir = Join-Path $OutDir $PkgName
$ZipPath = Join-Path $OutDir "$PkgName.zip"

New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
if (Test-Path $StageDir) { Remove-Item $StageDir -Recurse -Force }
if (Test-Path $ZipPath) { Remove-Item $ZipPath -Force }
New-Item -ItemType Directory -Force -Path $StageDir | Out-Null

# Single unified multi-call binary (flat layout supported by win::project_root() and scripts)
foreach ($exe in @("ControlLocal.exe")) {
    Copy-Item (Join-Path $BuildDir $exe) (Join-Path $StageDir $exe) -Force
}

# Configs (public release MUST exclude local overrides and .prev backups)
$CfgDst = Join-Path $StageDir "config"
New-Item -ItemType Directory -Force -Path $CfgDst | Out-Null
Get-ChildItem (Join-Path $Root "config") -File | Where-Object {
    if (-not $IncludeLocalConfig -and $_.Name -in @("ai_profiles.local.json", "rules.local.json")) { return $false }
    if ($_.Name -like "*.prev*") { return $false }
    if ($_.Name -like "*.tmp") { return $false }
    return $true
} | ForEach-Object {
    Copy-Item $_.FullName (Join-Path $CfgDst $_.Name) -Force
}

# Runtime helper scripts & offline trainer
$ScrDst = Join-Path $StageDir "scripts"
New-Item -ItemType Directory -Force -Path $ScrDst | Out-Null
Copy-Item (Join-Path $Root "scripts\install_elevated_task.ps1") $ScrDst -Force
Copy-Item (Join-Path $Root "scripts\set_autostart.ps1") $ScrDst -Force
Copy-Item (Join-Path $Root "scripts\uninstall.ps1") $ScrDst -Force

$ToolDst = Join-Path $StageDir "tools"
New-Item -ItemType Directory -Force -Path $ToolDst | Out-Null
Copy-Item (Join-Path $Root "tools\train_gatekeeper.py") $ToolDst -Force

# License & documentation
Copy-Item (Join-Path $Root "LICENSE") $StageDir -Force
Copy-Item (Join-Path $Root "README.md") $StageDir -Force
$DocDst = Join-Path $StageDir "docs"
New-Item -ItemType Directory -Force -Path $DocDst | Out-Null
Copy-Item (Join-Path $Root "docs\*.md") $DocDst -Force

Compress-Archive -Path "$StageDir\*" -DestinationPath $ZipPath -CompressionLevel Optimal -Force
$sizeMb = [math]::Round((Get-Item $ZipPath).Length / 1MB, 2)
Write-Host "Packaged: $ZipPath ($sizeMb MB)"
Write-Host "Staged folder: $StageDir"
