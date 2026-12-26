param(
    [switch]$Disable,
    [string]$ExePath = "",
    [string]$Name = "ControlLocalDaemon"
)

$ErrorActionPreference = "Stop"
$RunKey = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Run"
$ApprovedKey = "HKCU:\Software\Microsoft\Windows\CurrentVersion\Explorer\StartupApproved\Run"

if ($Disable) {
    Remove-ItemProperty -Path $RunKey -Name $Name -ErrorAction SilentlyContinue
    Write-Host "Disabled auto-start for '$Name'."
    exit 0
}

if ([string]::IsNullOrWhiteSpace($ExePath)) {
    $portable = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot "..\ControlLocal.exe"))
    $built = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot "..\build\ControlLocal.exe"))
    $ExePath = if (Test-Path $portable) { $portable } else { $built }
}

if (-not (Test-Path $ExePath)) {
    throw "ControlLocal.exe not found at: $ExePath. Run scripts\build.ps1 first."
}

Set-ItemProperty -Path $RunKey -Name $Name -Value "`"$ExePath`" --daemon"

# Ensure Windows Task Manager StartupApproved flag is set to enabled (0x02)
if (Test-Path $ApprovedKey) {
    $bytes = New-Object byte[] 12
    $bytes[0] = 0x02
    Set-ItemProperty -Path $ApprovedKey -Name $Name -Value $bytes -Type Binary -ErrorAction SilentlyContinue
}

Write-Host "Enabled auto-start: $Name -> `"$ExePath`" --daemon"
Write-Host "You can toggle or disable it anytime from Tab 2 (Apps -> Startup), Task Manager, or with -Disable."
