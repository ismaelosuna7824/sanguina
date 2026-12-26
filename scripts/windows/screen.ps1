# Plays a wallpaper of each kind and reads the screen, because a wallpaper that nobody sees fails no call. The
# wallpapers are in scripts\wallpapers: all of them are one flat color, and what moves goes to another one each second.
# Each has to show, to stay while a pause gives back its memory, and to go on after it. It minimizes the windows of
# whoever uses the machine, so it is for a machine of CI.
#
# Usage: pwsh scripts\windows\screen.ps1 <fondo.exe>
#Requires -Version 7
param([Parameter(Mandatory)][string]$Fondo)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 3
if (!$env:CI) { throw 'this script is for CI' }
$Fondo = (Resolve-Path $Fondo).Path
$media = (Resolve-Path (Join-Path $PSScriptRoot '..\wallpapers')).Path
Add-Type -TypeDefinition ([IO.File]::ReadAllText((Join-Path $PSScriptRoot 'screen.cs')))
Add-Type -AssemblyName System.Drawing

# Part of the screen, in percent, that a wallpaper has to cover: the taskbar and the icons are in front of it.
$ENOUGH = 60
$FLAT = [ordered]@{ green = 0x00FF00; pink = 0xFF00FF }

# What the screen shows: the color of the wallpaper, or nothing, and words for a person.
function Look {
    $all = [Pixels]::Read()
    $shares = foreach ($c in $FLAT.Keys) { [pscustomobject]@{ Name = $c; Share = [Pixels]::Share($all, $FLAT[$c]) } }
    $shown = $shares | Where-Object Share -ge $ENOUGH
    $words = ($shares | ForEach-Object { '{0:0} % {1}' -f $_.Share, $_.Name }) -join ' and '
    [pscustomobject]@{ Color = $(if ($shown) { $shown.Name } else { '' }); Some = ($shares | Measure-Object Share -Maximum).Maximum; Words = $words; All = $all }
}

# Looks until all of these colors were there, and returns the last look.
function Wait-Color([string[]]$wanted, $seconds, $when) {
    $until = [DateTime]::UtcNow.AddSeconds($seconds)
    $left = [Collections.Generic.List[string]]$wanted
    for (;;) {
        $now = Look
        [void]$left.Remove($now.Color)
        if (!$left.Count) { return $now }
        if ($process.HasExited) { throw "$when, it ended with $($process.ExitCode)" }
        if ([DateTime]::UtcNow -gt $until) { throw "$when, no $($left -join ' and no ') in $seconds s: the screen is $($now.Words). Most of it: $([Pixels]::Most($now.All))" }
        Start-Sleep -Milliseconds 50
    }
}

function Send($message) { $process.StandardInput.WriteLine($message); $process.StandardInput.Flush() }

function Test-Wallpaper($file, [string[]]$colors) {
    $until = [DateTime]::UtcNow.AddSeconds(15)
    while (($before = Look).Some -ge 1) {
        if ([DateTime]::UtcNow -gt $until) { throw "before it starts the screen is already $($before.Words)" }
        Start-Sleep -Milliseconds 100
    }
    $start = [Diagnostics.ProcessStartInfo]::new($Fondo)
    foreach ($a in $file, 'volumen=0', 'pausa=no', 'idioma=en') { $start.ArgumentList.Add($a) }
    $start.UseShellExecute = $false
    $start.RedirectStandardInput = $start.RedirectStandardOutput = $start.RedirectStandardError = $true
    # Pages keep the data of their browser there.
    $start.Environment['LOCALAPPDATA'] = $work
    $clock = [Diagnostics.Stopwatch]::StartNew()
    $process = [Diagnostics.Process]::Start($start)
    $said = $process.StandardOutput.ReadToEndAsync(), $process.StandardError.ReadToEndAsync()
    try {
        Send '{"op":"ajustes","version":1}'
        $shown = Wait-Color $colors[0] 45 'after the start'
        $took = $clock.ElapsedMilliseconds
        [void](Wait-Color $colors 10 'while it plays')

        Send '{"op":"ajustes","liberar_en_pausa":true,"pausado":true}'
        Start-Sleep -Milliseconds 3500
        # Half a turn of what moves. If it changes, nothing was paused, and nothing was given back.
        $kept = $null
        for ($end = $clock.ElapsedMilliseconds + 1500; $clock.ElapsedMilliseconds -lt $end;) {
            if ($process.HasExited) { throw "on pause, it ended with $($process.ExitCode)" }
            $now = Look
            if (!$now.Color) { throw "on pause, the screen is $($now.Words). Most of it: $([Pixels]::Most($now.All))" }
            if ($kept -and $kept -ne $now.Color) { throw "on pause, it still moves: $kept, then $($now.Color)" }
            $kept = $now.Color
        }
        Send '{"op":"pausa","activa":false}'
        Start-Sleep -Milliseconds 500
        $end = Wait-Color $colors 15 'after the pause'
        "before $($before.Words); shown in $took ms: $($shown.Words); on pause $($now.Words); after it $($end.Words)"

        $process.StandardInput.Close()
        if (!$process.WaitForExit(10000)) { throw 'its input is closed and it does not end' }
    } catch {
        if (!$process.HasExited) { $process.Kill($true) }
        $process.WaitForExit()
        throw "$_`n    it said: $(($said.Result -join ' ').Trim() -replace '\s*\n\s*', ' | ')"
    }
}

$work = Join-Path ([IO.Path]::GetTempPath()) "sanguina-screen-$PID"
New-Item -ItemType Directory $work | Out-Null
$failed = @()
try {
    # The first picture of the animation, as files that do not move.
    $picture = [Drawing.Image]::FromFile("$media\picture.gif")
    $picture.Save("$work\picture.png", [Drawing.Imaging.ImageFormat]::Png)
    $picture.Save("$work\picture.jpg", [Drawing.Imaging.ImageFormat]::Jpeg)
    $picture.Dispose()

    $both = 'green', 'pink'
    $cases = [ordered]@{
        'PNG'    = "$work\picture.png", @('green')
        'JPEG'   = "$work\picture.jpg", @('green')
        'GIF'    = "$media\picture.gif", $both
        'video'  = "$media\video.mp4", $both
        'shader' = "$media\shader.wgsl", $both
        'scene'  = "$media\scene", $both
        'page'   = "$media\page.html", $both
    }
    if (!(Test-Path "${env:ProgramFiles(x86)}\Microsoft\EdgeWebView\Application\*\msedgewebview2.exe")) {
        Write-Host '::notice::This machine has no WebView2: no page was tried'
        $cases.Remove('page')
    }
    foreach ($name in $cases.Keys) {
        (New-Object -ComObject Shell.Application).MinimizeAll()
        $file, $colors = $cases[$name]
        try { Write-Host "ok: ${name}: $(Test-Wallpaper $file $colors)" } catch { $failed += $name; Write-Host "not so: ${name}: $_" }
    }
} finally {
    # The browser of a page lets go of its files a moment after the page.
    for ($i = 0; $i -lt 50 -and (Test-Path $work); $i++) { Remove-Item -Recurse -Force $work -ErrorAction Ignore; Start-Sleep -Milliseconds 100 }
}
if ($failed) { throw "not seen as they should be: $($failed -join ', ')" }
