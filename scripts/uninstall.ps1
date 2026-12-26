param(
    [switch]$PurgeData
)

$ErrorActionPreference = "Stop"
$Root = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot ".."))
$Portable = Join-Path $Root "ControlLocal.exe"
$Built = Join-Path $Root "build\ControlLocal.exe"
$ExePath = if (Test-Path $Portable) { $Portable } elseif (Test-Path $Built) { $Built } else { "" }

if ($ExePath -ne "") {
    $argsList = @("--uninstall", "--confirmed")
    if ($PurgeData) { $argsList += "--purge-data" }
    Start-Process -FilePath $ExePath -ArgumentList $argsList -Wait
    exit $LASTEXITCODE
}

Get-Process -Name "ControlLocal" -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue

$RunKey = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Run"
$ApprovedKey = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Explorer\StartupApproved\Run"
Remove-ItemProperty -Path $RunKey -Name "ControlLocalDaemon" -ErrorAction SilentlyContinue
Remove-ItemProperty -Path $ApprovedKey -Name "ControlLocalDaemon" -ErrorAction SilentlyContinue

$GpuKey = "HKCU:\Software\Microsoft\DirectX\UserGpuPreferences"
if (Test-Path $GpuKey) {
    $props = Get-ItemProperty -Path $GpuKey
    foreach ($p in $props.PSObject.Properties) {
        if ($p.Name -like "$Root*ControlLocal.exe" -or $p.Name -like "$Root*cl_ui.exe") {
            Remove-ItemProperty -Path $GpuKey -Name $p.Name -ErrorAction SilentlyContinue
        }
    }
}

$TaskFile = Join-Path $env:WINDIR "System32\Tasks\ControlLocalElevated"
if (Test-Path $TaskFile) {
    $isAdmin = ([Security.Principal.WindowsPrincipal] [Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
    if ($isAdmin) {
        schtasks.exe /Delete /TN "ControlLocalElevated" /F | Out-Null
    } else {
        Start-Process -FilePath "schtasks.exe" -ArgumentList "/Delete /TN `"ControlLocalElevated`" /F" -Verb RunAs -WindowStyle Hidden
    }
}

if ($PurgeData) {
    Remove-Item (Join-Path $Root "config\rules.local.json") -Force -ErrorAction SilentlyContinue
    Remove-Item (Join-Path $Root "config\ai_profiles.local.json") -Force -ErrorAction SilentlyContinue
    Remove-Item (Join-Path $Root "data") -Recurse -Force -ErrorAction SilentlyContinue
    Remove-Item (Join-Path $Root "logs") -Recurse -Force -ErrorAction SilentlyContinue
}

Write-Host "Control Local has been unregistered from Windows. You can now delete the folder."
