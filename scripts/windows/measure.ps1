# Measures `fondo.exe` and frame-rust in turns, in the session of the person at the PC, and appends a row of
# bench\out.csv for each run. Everything is below one folder: probe\fondo.exe, rival\ (the portable
# frame-rust), scenes\ and assets\ (never part of this repository), bench\ (this script and media\).
#
# Columns: round, case, program, state, ms to the first frame, then with the helper processes added:
# private commit, private working set, working set, dedicated and shared GPU memory (MB), CPU (% of a core,
# too coarse: use the next one), millions of cycles per second, context switches per second, GPU 3D, decoder
# and copy (% of the time, as the Task Manager says), GPU 3D and CPU of dwm.exe, power of the graphics card (W),
# CPU of everything else (% of a core), processes, millions of pixels of the desktop that its windows cover,
# clock of the graphics card (MHz), millions of cycles per second of dwm.exe, power of the processor (W), and
# millions of clocks per second in which the graphics card did something, for whomever.
# The counters of Windows miss most of a frame that reaches the GPU in one piece, so what the driver says of
# the whole card is what counts. `-who none` measures the desktop without a wallpaper. `-covered` puts a window over
# each display and lets both programs pause: ours then says so in its own way, and frame-rust as it comes.
param([int]$rounds=3,[string]$only='',[int]$settle=8,[int]$secs=10,[string]$who='both',[string]$vary='',[switch]$more,[switch]$covered)
$d='C:\sanguina-dev'; Add-Type -ReferencedAssemblies System.Management,System.Core -TypeDefinition ([IO.File]::ReadAllText("$d\bench\measure.cs"))
$ours="$d\probe\fondo.exe"; $rival="$d\rival\bin\frame-tools.exe"; $out="$d\bench\out.csv"
$env:APPDATA="$d\rival\data\r"; $env:LOCALAPPDATA="$d\rival\data\l"; New-Item -ItemType Directory -Force $env:APPDATA,$env:LOCALAPPDATA | Out-Null
$m="$d\bench\media"; $s="$d\scenes"; $a="$d\assets"
$cases=[ordered]@{ gif="$m\anim.gif"; v1080="$m\v1080.mp4"; v4k="$m\v4k.mp4"; webm="$m\v1080.webm"; page="$d\probe\page"; picture="$m\pic.png"
 shader="$d\src\app\cielo.wgsl"; model="$m\doll"; music="$m\music"
 s1959="$s\1959836574"; s2447="$s\2447397404"; s3085="$s\3085606089"; s3477="$s\3477054430" }
$cover=$null
if ($covered) { $cover=Start-Process powershell -PassThru -WindowStyle Hidden -ArgumentList '-NoProfile','-Command',"Add-Type -AssemblyName System.Windows.Forms; `$f=[Windows.Forms.Screen]::AllScreens | % { `$w=New-Object Windows.Forms.Form; `$w.FormBorderStyle='None'; `$w.StartPosition='Manual'; `$w.Bounds=`$_.Bounds; `$w.BackColor='Black'; `$w.TopMost=`$true; `$w.ShowInTaskbar=`$false; `$w.Show(); `$w }; [Windows.Forms.Application]::Run(`$f[0])" }
$paused=if ($covered) { 'pausa=si' } else { 'pausa=no' }; $kept=if ($covered) { '' } else { '--no-pause' }
for ($r=1;$r -le $rounds;$r++) { foreach ($k in $cases.Keys) { if ($only -and $k -notmatch $only) { continue }
  if ($who -eq 'none') { Start-Sleep $settle; Add-Content $out ([Measure]::Nothing("$r,$k,none",$secs)); continue }
  $f=$cases[$k]; $order = if (($r % 2)) { 'ours','rival' } else { 'rival','ours' }
  foreach ($gx in $(if ($vary) { $vary -split '_' } else { ,'0' })) { $env:GX=$gx; $tag=if ($vary) { "$k.$gx" } else { $k }; foreach ($w in $order) { if (($who -ne 'both' -and $who -ne $w) -or ($k -eq 'shader' -and $w -eq 'rival')) { continue }
    if ($w -eq 'ours') { $g=if($k -eq 'page'){"$f\index.html"}else{$f}; $l=[Measure]::One("$r,$tag,ours",$ours,"`"$g`" $paused fps=30 idioma=en volumen=0 recursos=$($a.Replace('\','/'))",$settle,$secs,$true) }
    else { $c=if($k -match '^(gif|v|webm|picture)'){"run-video `"$f`" --mute"}elseif($k -eq 'page'){"run-web `"$f`""}elseif($k -eq 'model'){"run-live2d `"$f`""}elseif($k -eq 'music'){'run-music'}else{"run-scene `"$f`" --we-assets `"$a`""}; $l=[Measure]::One("$r,$tag,rival",$rival,"$c --fps 30 $kept --no-tray --all-displays",$settle,$secs,$false) }
    Add-Content $out $l; Start-Sleep 2 } } } }
if ($cover) { Stop-Process -Id $cover.Id -Force }
if (!$more) { Add-Content $out 'done' }
