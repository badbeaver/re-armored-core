<#
.SYNOPSIS
  Keeps Windows from idle-sleeping while this script runs. The screen may still turn off.

.DESCRIPTION
  Uses SetThreadExecutionState, so it changes no power settings: when the script
  exits (Ctrl+C, window closed, or the time limit is reached), normal sleep
  behaviour comes back on its own. A closed laptop lid or choosing Sleep still sleeps.

.PARAMETER Hours
  Stop after this many hours. 0 (the default) means run until stopped.

.PARAMETER KeepDisplayOn
  Also keep the monitor from turning off.

.EXAMPLE
  .\tools\keep-awake.ps1            # until Ctrl+C
  .\tools\keep-awake.ps1 -Hours 8   # for 8 hours
#>
param(
    [double]$Hours = 0,
    [switch]$KeepDisplayOn
)

Add-Type -Namespace Win32 -Name Power -MemberDefinition @'
[DllImport("kernel32.dll")]
public static extern uint SetThreadExecutionState(uint esFlags);
'@

$ES_CONTINUOUS       = [uint32]'0x80000000'
$ES_SYSTEM_REQUIRED  = [uint32]'0x00000001'
$ES_DISPLAY_REQUIRED = [uint32]'0x00000002'

$flags = $ES_CONTINUOUS -bor $ES_SYSTEM_REQUIRED
if ($KeepDisplayOn) { $flags = $flags -bor $ES_DISPLAY_REQUIRED }

$deadline = if ($Hours -gt 0) { (Get-Date).AddHours($Hours) } else { $null }

try {
    if ([Win32.Power]::SetThreadExecutionState($flags) -eq 0) {
        throw "SetThreadExecutionState failed."
    }
    $until = if ($deadline) { "until $($deadline.ToString('HH:mm'))" } else { "until you press Ctrl+C or close this window" }
    Write-Host "Keeping the computer awake $until."
    while (-not $deadline -or (Get-Date) -lt $deadline) {
        Start-Sleep -Seconds 30
        # Re-assert periodically in case something else cleared it.
        [void][Win32.Power]::SetThreadExecutionState($flags)
    }
}
finally {
    [void][Win32.Power]::SetThreadExecutionState($ES_CONTINUOUS)
    Write-Host "Sleep allowed again."
}
