# Runs the game once and keeps its logs. Folder layout (made by scripts/deploy-windows.sh):
#   ps3-game.exe   game\PS3_GAME\ (the player's decrypted game)   user\ (guest /dev_hdd0 ..., the saves)   args.txt   scripts\
#
#   powershell -ExecutionPolicy Bypass -File run-ps3.ps1 [-Label NAME] [-Minutes N] [-FreshUser]
#
# args.txt: the arguments of ps3-game.exe, one per line, after the game folder (which is added here); a line `ENV:NAME=VALUE` sets an environment variable of the game instead (PS3RT_RSX_STATS=1 ...). In every line {HOME} is this folder,
# {GAME} the PS3_GAME folder, {USER} the user data folder and {RUN} the folder of this run; the game runs with {RUN} as its working
# directory, so a relative screenshot path (--screenshot 60 shots\title.png, `shot shots\x.png` in a script) ends up in the run's folder.
#   -Minutes N    end the game after N minutes whatever it does (0: no limit); the exit code then says 9999
#   -FreshUser    delete user\ first (no saves, no trophy state)
# Logs: logs\<time>-<label>\ game.log (stdout), game.err.log (stderr: the runtime's messages), machine.txt (Windows, CPU, GPU, driver),
# exit-code.txt, perf.csv (CPU seconds and memory of the process every 5 s). Nothing is installed and nothing leaves this folder.
param([string]$Label = 'test', [double]$Minutes = 0, [switch]$FreshUser)
$ErrorActionPreference = 'Stop'
Set-Location -LiteralPath $PSScriptRoot
$exe = Join-Path $PSScriptRoot 'ps3-game.exe'
if (-not (Test-Path $exe) -or -not (Test-Path game\PS3_GAME)) { throw 'ps3-game.exe or game\PS3_GAME is missing' }
$run = Join-Path $PSScriptRoot ("logs\{0}-{1}" -f (Get-Date -Format 'yyyyMMdd-HHmmss'), $Label)
New-Item -ItemType Directory -Force -Path $run, "$run\shots" | Out-Null
if ($FreshUser) { Remove-Item -Recurse -Force -ErrorAction SilentlyContinue user }
New-Item -ItemType Directory -Force -Path user | Out-Null
$os = Get-CimInstance Win32_OperatingSystem
$cpu = Get-CimInstance Win32_Processor | Select-Object -First 1
@(
  "date: $(Get-Date -Format o)", "label: $Label",
  "os: $($os.Caption) $($os.Version) build $($os.BuildNumber)",
  "cpu: $($cpu.Name) ($($cpu.NumberOfLogicalProcessors) threads)",
  "memory_gb: $([math]::Round($os.TotalVisibleMemorySize / 1MB, 1))",
  (Get-CimInstance Win32_VideoController | ForEach-Object { "gpu: $($_.Name) driver $($_.DriverVersion)" }),
  "sha256 ps3-game.exe: $((Get-FileHash $exe -Algorithm SHA256).Hash.ToLower())"
) | Set-Content -Encoding utf8 "$run\machine.txt"
$subst = @{ '{HOME}' = $PSScriptRoot; '{GAME}' = (Join-Path $PSScriptRoot 'game\PS3_GAME'); '{USER}' = (Join-Path $PSScriptRoot 'user'); '{RUN}' = $run }
$list = New-Object System.Collections.Generic.List[string]
$list.Add((Join-Path $PSScriptRoot 'game\PS3_GAME'))
foreach ($l in Get-Content args.txt) {
  if ($l.Trim() -eq '') { continue }
  foreach ($k in $subst.Keys) { $l = $l.Replace($k, $subst[$k]) }
  if ($l -match '^ENV:(\w+)=(.*)$') { [Environment]::SetEnvironmentVariable($Matches[1], $Matches[2], 'Process'); continue }
  $list.Add($l)
}
# Arguments are quoted one by one (a path with a space stays one argument).
$argline = ($list | ForEach-Object { '"' + $_ + '"' }) -join ' '
$argline | Set-Content -Encoding utf8 "$run\command.txt"
$p = Start-Process -FilePath $exe -ArgumentList $argline -WorkingDirectory $run -RedirectStandardOutput "$run\game.log" -RedirectStandardError "$run\game.err.log" -PassThru -WindowStyle Hidden
$null = $p.Handle   # keeps the handle open: without it ExitCode is empty once the process is gone
$started = Get-Date
while (-not $p.WaitForExit(5000)) {
  $p.Refresh()
  "{0:N0};{1:N1};{2:N0};{3}" -f ((Get-Date) - $started).TotalSeconds, $p.TotalProcessorTime.TotalSeconds, ($p.WorkingSet64 / 1MB), $p.Threads.Count | Add-Content -Encoding ascii "$run\perf.csv"
  if ($Minutes -gt 0 -and ((Get-Date) - $started).TotalMinutes -ge $Minutes) {
    Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue
    $p.WaitForExit(5000) | Out-Null
    "$($p.ExitCode)" | Set-Content -Encoding ascii "$run\exit-code.txt"
    'killed by the time limit' | Set-Content -Encoding ascii "$run\timeout.txt"
    exit 0
  }
}
"$($p.ExitCode)" | Set-Content -Encoding ascii "$run\exit-code.txt"
Write-Host "finished, exit code $($p.ExitCode), logs in $run"
