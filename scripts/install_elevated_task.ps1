param(
    [string]$TaskName = "ControlLocalElevated",
    [string]$ExePath = ""
)

$ErrorActionPreference = "Stop"

if ([string]::IsNullOrWhiteSpace($ExePath)) {
    $portable = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot "..\ControlLocal.exe"))
    $built = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot "..\build\ControlLocal.exe"))
    $ExePath = if (Test-Path $portable) { $portable } else { $built }
}

if (-not (Test-Path $ExePath)) {
    throw "ControlLocal.exe not found at: $ExePath. Run scripts\build.ps1 first."
}

$isAdmin = ([Security.Principal.WindowsPrincipal] [Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $isAdmin) {
    Write-Host "Requesting elevation to install Scheduled Task '$TaskName' once..."
    Start-Process powershell.exe -Verb RunAs -ArgumentList "-NoProfile -ExecutionPolicy Bypass -File `"$PSCommandPath`" -TaskName `"$TaskName`" -ExePath `"$ExePath`""
    exit 0
}

$action = New-ScheduledTaskAction -Execute $ExePath -Argument "--elevated --from-task" -WorkingDirectory (Split-Path -Parent $ExePath)
$principal = New-ScheduledTaskPrincipal -UserId "$env:USERDOMAIN\$env:USERNAME" -LogonType Interactive -RunLevel Highest
$settings = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -MultipleInstances IgnoreNew -ExecutionTimeLimit (New-TimeSpan -Minutes 2)

Register-ScheduledTask -TaskName $TaskName -Action $action -Principal $principal -Settings $settings -Force | Out-Null

# Add current user to Performance Log Users (S-1-5-32-559) best-effort for user-mode ETW FPS monitoring
try {
    $perfSid = New-Object System.Security.Principal.SecurityIdentifier("S-1-5-32-559")
    $perfGroup = $perfSid.Translate([System.Security.Principal.NTAccount]).Value.Split('\')[-1]
    Add-LocalGroupMember -Group $perfGroup -Member "$env:USERDOMAIN\$env:USERNAME" -ErrorAction SilentlyContinue
} catch {}

Write-Host "Installed Scheduled Task '$TaskName' -> $ExePath --elevated --from-task (Highest Privileges, 0 UAC on future runs)."
