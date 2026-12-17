<#
.SYNOPSIS
  Builds Re-Armored Core from your own disc: one command from a fresh copy to "Armored Core.exe".

.DESCRIPTION
  Checks that the tools are installed, finds your disc image in game\, then extracts the
  game's code from it, splits and recompiles it to C and builds the program. Takes about
  15 minutes. Safe to run again (for example after updating the code).

  Needs, once:
    - Visual Studio 2022 or its free Build Tools, with "Desktop development with C++"
      and "C++ Clang tools for Windows"
    - Python 3.12
  and your disc image (.cue + .bin) in game\ (supported discs: config\*\game.txt).

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File tools\setup.ps1
#>
$ErrorActionPreference = 'Continue'   # native tools write notes to stderr; exit codes are checked
Set-Location (Split-Path $PSScriptRoot)

function Stop-Setup($msg) { Write-Host ""; Write-Host $msg -ForegroundColor Red; exit 1 }
function Step($msg) { Write-Host ""; Write-Host "== $msg" -ForegroundColor Cyan }
function Invoke-Checked { & $args[0] @($args | Select-Object -Skip 1); if ($LASTEXITCODE) { Stop-Setup "Failed: $($args -join ' ')" } }

Step "Checking the tools"
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = if (Test-Path $vswhere) { & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Llvm.Clang -property installationPath }
if (-not $vs) {
    Stop-Setup ("Visual Studio 2022 with C++ and its Clang tools was not found. Install the free Build Tools with:`n`n" +
        "  winget install Microsoft.VisualStudio.2022.BuildTools --override `"--wait --passive --add Microsoft.VisualStudio.Workload.VCTools --add Microsoft.VisualStudio.Component.VC.Llvm.Clang --add Microsoft.VisualStudio.Component.VC.CMake.Project --includeRecommended`"`n`n" +
        "or, in an existing Visual Studio 2022, add `"Desktop development with C++`" and `"C++ Clang tools for Windows`".")
}
Write-Host "Visual Studio: $vs"
$venv_ok = $false
if (Test-Path .venv\Scripts\python.exe) { & .venv\Scripts\python.exe -m pip --version *> $null; $venv_ok = -not $LASTEXITCODE }
$have_py = $false
if (Get-Command py -ErrorAction SilentlyContinue) { & py -3.12 -c "pass" *> $null; $have_py = -not $LASTEXITCODE }
if (-not $venv_ok -and -not $have_py) { Stop-Setup "Python 3.12 was not found. Install it with:`n`n  winget install Python.Python.3.12`n`nthen open a new PowerShell window and run this again." }

Step "Finding your disc in game\"
$cues = @(Get-ChildItem game\*.cue -ErrorAction SilentlyContinue)
if (-not $cues) { Stop-Setup "No disc image found. Put the .cue and .bin files of your Armored Core disc in the game folder." }
if (-not $venv_ok) {
    Write-Host "Setting up Python packages (.venv)"
    if (Test-Path .venv) { Remove-Item -Recurse -Force .venv }   # (left half made by a failed try)
    Invoke-Checked py -3.12 -m venv .venv
}
$py = '.venv\Scripts\python.exe'
Invoke-Checked $py -m pip install -q --disable-pip-version-check -r requirements.txt
# the supported discs: config\<disc>\game.txt names each one's volume ID
$known = @{}
foreach ($g in Get-ChildItem config\*\game.txt) {
    $v = Select-String -Path $g -Pattern '^volume\s+(\S+)' | Select-Object -First 1
    if ($v) { $known[$v.Matches[0].Groups[1].Value] = $g.Directory.Name }
}
# every supported disc in game\ is built in; the program plays whichever is there
$found = @()
foreach ($c in $cues) {
    $list = & $py -I tools\disc.py list $c.FullName 2>$null | Out-String
    if ($list -match 'volume: (\S+)' -and $known.ContainsKey($Matches[1])) {
        $d = $known[$Matches[1]]
        if (-not ($found | Where-Object { $_.Disc -eq $d })) { $found += [pscustomobject]@{ Cue = $c; Disc = $d } }
        continue
    }
    Write-Host "Not a supported disc: $($c.Name)"
}
if (-not $found) { Stop-Setup "None of the disc images in game\ is supported. Supported so far: $(($known.Keys | Sort-Object) -join ', ')." }
foreach ($f in $found) { Write-Host "Disc: $($f.Cue.Name) ($($f.Disc))" }

foreach ($f in $found) {
    $cue = $f.Cue; $disc = $f.Disc
    Step "Extracting the game's files ($disc)"
    Invoke-Checked $py -I tools\disc.py extract $cue.FullName build\$disc\disc
    Invoke-Checked $py -I tools\tarc.py extract build\$disc\disc\GG\COM\FDAT.T build\$disc\fdat
    Invoke-Checked $py -I tools\make_scene_configs.py build\$disc\fdat config\$disc\scene

    Step "Splitting the code into functions ($disc)"
    $configs = @(Get-Item config\$disc\main.yaml, config\$disc\engine20*.yaml) + @(Get-ChildItem config\$disc\scene\*.yaml)
    $i = 0
    foreach ($c in $configs) {
        $i++; Write-Progress -Activity "Splitting" -Status $c.Name -PercentComplete (100 * $i / $configs.Count)
        & $py -I -m splat split $c.FullName *> $null
        if ($LASTEXITCODE) { Stop-Setup "Splitting $($c.Name) failed. Run: $py -I -m splat split $($c.FullName)" }
    }
    Write-Progress -Activity "Splitting" -Completed

    Step "Recompiling to C ($disc)"
    Invoke-Checked $py -I tools\recompile.py $disc
}

Step "Building (the longest step)"
& cmd /c "tools\build.cmd release"
if ($LASTEXITCODE) { Stop-Setup "The build failed; the messages above say why." }

Write-Host ""
Write-Host "Done. Start the game with `"Armored Core.exe`" in this folder." -ForegroundColor Green
