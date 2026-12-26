# Builds "out\<name>" for Windows x86-64: the application and `fondo`, with their license and notices, and
# "out\<name>-<version>-windows-x86_64.zip" with that folder in it. Uses only tools of Windows and the
# workspace's own compiler.
#
# Usage: gestor\empaquetar.ps1 [-Out <folder>] [-Installer]
# With -Installer also "out\<name>-<version>-windows-x86_64-setup.exe", which needs Inno Setup 6.
param([string]$Out = (Join-Path $PSScriptRoot '..\out'), [switch]$Installer)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2

$here = $PSScriptRoot
$root = (Resolve-Path (Join-Path $here '..')).Path
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path
function Constant($name, $file = "$here\name.blood") {
    if ([IO.File]::ReadAllText($file) -notmatch "(?m)^pub const ${name}: str = `"(.*)`"\r?$") { throw "no $name in $file" }
    $Matches[1]
}
$name = Constant 'APP_NAME'
$id = Constant 'APP_ID'
$version = Constant 'VERSION'
$minimum = Constant 'MINIMUM' "$root\ventanas_gestor\update.blood"
$file = "$name-$version-windows-x86_64"
$app = Join-Path $Out $name
if (Test-Path $app) { Remove-Item -Recurse -Force $app }
New-Item -ItemType Directory $app | Out-Null

Write-Host '==> building'
Push-Location $root
try {
    # The application waits most of the time, so it is built small. `fondo` draws, so it is built fast.
    blood build gestor.main --release --opt z --lto full -o "$app\$($name.ToLowerInvariant()).exe"
    if ($LASTEXITCODE) { throw 'gestor does not build' }
    blood build fondo.main --release -o "$app\fondo.exe"
    if ($LASTEXITCODE) { throw 'fondo does not build' }
} finally { Pop-Location }

Write-Host '==> assembling'
$utf8 = New-Object Text.UTF8Encoding $false
Copy-Item -Recurse "$here\assets" "$app\assets"
# The page is the one of macOS. What it says of the system is changed here, so that no other build has it.
[IO.File]::AppendAllText("$app\assets\macos.css", [IO.File]::ReadAllText("$here\windows\windows.css"), $utf8)
foreach ($f in 'index.html', 'youtube.js') {
    $text = [IO.File]::ReadAllText("$app\assets\$f")
    if (!$text.Contains('brew install yt-dlp')) { throw "$f no longer says how to install yt-dlp" }
    [IO.File]::WriteAllText("$app\assets\$f", $text.Replace('brew install yt-dlp', 'winget install yt-dlp'), $utf8)
}
# The keys that macOS writes as signs.
$text = [IO.File]::ReadAllText("$app\assets\index.html")
$signs = '>' + [char]0x2303 + [char]0x2325
if (!$text.Contains($signs)) { throw 'index.html no longer shows the shortcuts of macOS' }
[IO.File]::WriteAllText("$app\assets\index.html", $text.Replace($signs, '>Ctrl+Alt+'), $utf8)
foreach ($l in Get-ChildItem "$here\windows\i18n\*.json") {
    $lines = [IO.File]::ReadAllLines("$app\assets\i18n\$($l.Name)")
    # Both files have one text per line, and the same way to write them.
    foreach ($line in [IO.File]::ReadAllLines($l.FullName)) {
        if ($line -notmatch '^\s*("[^"]+":)\s') { continue }
        $key = $Matches[1]
        # What only Windows says is one more text.
        if ($key.StartsWith('"phrase.windows.')) {
            $lines = @($lines[0], ($line.TrimEnd().TrimEnd(',') + ',')) + $lines[1..($lines.Count - 1)]
            continue
        }
        $at = 0..($lines.Count - 1) | Where-Object { $lines[$_].TrimStart().StartsWith($key) }
        if (@($at).Count -ne 1) { throw "$($l.Name) has no text $key" }
        $lines[$at] = $line.TrimEnd().TrimEnd(',') + $(if ($lines[$at].TrimEnd().EndsWith(',')) { ',' })
    }
    [IO.File]::WriteAllText("$app\assets\i18n\$($l.Name)", ($lines -join "`n") + "`n", $utf8)
}
[IO.File]::WriteAllText("$app\LICENSE.txt", [IO.File]::ReadAllText("$root\LICENSE"), $utf8)
[IO.File]::WriteAllText("$app\NOTICE.txt", (('NOTICE', 'gestor\NOTICE', 'NOTICE-WINDOWS' | ForEach-Object { [IO.File]::ReadAllText("$root\$_").Trim() }) -join "`n`n") + "`n", $utf8)
foreach ($p in $name, 'fondo') {
    if ([Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes("$app\$p.exe")) -match '(?i)vcruntime\d+\.dll') { throw "$p needs a file of Visual Studio that Windows does not have" }
}

# The icon, the version and the manifest go into the programs, and Windows opens no console for them.
Add-Type -TypeDefinition ([IO.File]::ReadAllText("$here\windows\Resources.cs"))
foreach ($p in @($name.ToLowerInvariant(), $name), @('fondo', "$name wallpaper")) {
    [Resources]::Write("$app\$($p[0]).exe", "$here\windows\logo.ico", "$here\windows\app.manifest", $p[1], $name, $version)
}

Write-Host '==> checking'
$said = & "$app\$($name.ToLowerInvariant()).exe" --comprobar | Out-String
if ($said.Trim() -ne $version) { throw "the application says: $said" }

$zip = Join-Path $Out "$file.zip"
if (Test-Path $zip) { Remove-Item $zip }
& "$env:SystemRoot\System32\tar.exe" -a -c -f $zip -C $Out $name
if ($LASTEXITCODE) { throw 'cannot make the archive' }
Write-Host $zip

if ($Installer) {
    $inno = @("${env:ProgramFiles(x86)}", $env:ProgramFiles | ForEach-Object { "$_\Inno Setup 6\ISCC.exe" } | Where-Object { Test-Path $_ })
    if ($env:INNO_SETUP) { $inno = @($env:INNO_SETUP) }
    if (!$inno) { throw 'Inno Setup 6 not found; INNO_SETUP can name its ISCC.exe' }
    & $inno[0] /Qp "/DName=$name" "/DId=$id" "/DVersion=$version" "/DNumber=$($version.Split('-')[0])" "/DSize=$([int]((Get-ChildItem -Recurse -File $app | Measure-Object Length -Sum).Sum / 1KB))" "/DMinimum=$minimum" "/DSource=$app" "/O$Out" "/F$file-setup" "$here\windows\setup.iss"
    if ($LASTEXITCODE) { throw 'cannot make the installer' }
    Write-Host (Join-Path $Out "$file-setup.exe")
}
