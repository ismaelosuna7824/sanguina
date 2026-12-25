# Makes the files of a release with a throwaway key, installs them for this user, looks at what is there, runs
# the application and uninstalls it. Nothing may be left. It changes gestor\name.blood and this user's
# installation of the application, so it is for a machine of CI.
#
# Usage: pwsh scripts\windows\try-package.ps1 [output folder]
#Requires -Version 7
param([string]$Out = (Join-Path ([IO.Path]::GetTempPath()) 'sanguina-release'))
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 3
if (!$env:CI) { throw 'this script is for CI' }
$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$names = "$root\gestor\name.blood"
$version = if ([IO.File]::ReadAllText($names) -match '(?m)^pub const VERSION: str = "(.*)"') { $Matches[1] } else { throw 'no version' }
function Check($what, $is) { if (!$is) { throw "not so: $what" }; Write-Host "ok: $what" }

$package = "$root\scripts\package-windows.ps1"
$key = [Security.Cryptography.ECDsa]::Create([Security.Cryptography.ECCurve+NamedCurves]::nistP256)
$env:SANGUINA_RELEASE_KEY = $key.ExportPkcs8PrivateKeyPem()
$refused = try { & $package $version $Out; '' } catch { "$_" }
Write-Host $refused
Check 'a key that is not the one of the application signs nothing' ($refused -like '*is not the key of UPDATE_KEY*' -and !(Test-Path "$Out\update-windows.json.sig"))
$q = $key.ExportParameters($false).Q
$public = '04' + [Convert]::ToHexString($q.X + $q.Y).ToLowerInvariant()
[IO.File]::WriteAllText($names, ([IO.File]::ReadAllText($names) -replace '(?m)^(pub const UPDATE_KEY: str = ")[0-9a-f]+', "`${1}$public"))
$env:SANGUINA_RELEASE_KEY = $key.ExportPkcs8PrivateKeyPem()
& $package $version $Out
Check 'the key is not handed on' (!(Test-Path Env:SANGUINA_RELEASE_KEY))
foreach ($line in Get-Content "$Out\SHA256SUMS-windows.txt") {
    $hash, $file = $line -split '  '
    Check "the sum of $file" ((Get-FileHash "$Out\$file").Hash -eq $hash)
}

$place = "$env:LOCALAPPDATA\Programs\Sanguina"
$data = "$env:LOCALAPPDATA\Sanguina"
$link = "$env:APPDATA\Microsoft\Windows\Start Menu\Programs\Sanguina.lnk"
$run = 'HKEY_CURRENT_USER\Software\Microsoft\Windows\CurrentVersion\Run'
function Starts { $null -ne [Microsoft.Win32.Registry]::GetValue($run, 'Sanguina', $null) }
$list = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\org.sanguina.wallpapers'
function Silent($program, $arguments) {
    $p = Start-Process $program -ArgumentList $arguments -PassThru
    Check "$(Split-Path -Leaf $program) ends" ($p.WaitForExit(120000) -and $p.ExitCode -eq 0)
}
Silent "$Out\Sanguina-$version-windows-x86_64-setup.exe" '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART'
Check 'it is in the list of programs' ((Get-ItemProperty $list).DisplayVersion -eq $version)
Check 'it is in the start menu' (Test-Path $link)
Check 'it does not start with the session by itself' (!(Starts))
$size = (Get-ChildItem -Recurse -File $place | Measure-Object Length -Sum).Sum
Write-Host ('installed: {0:n1} MB, installer: {1:n1} MB' -f ($size / 1MB), ((Get-Item "$Out\*-setup.exe").Length / 1MB))
$says = Start-Process "$place\sanguina.exe" -ArgumentList '--comprobar' -PassThru -Wait -RedirectStandardOutput "$Out\says.txt" -NoNewWindow
Check 'the installed one says its version' ($says.ExitCode -eq 0 -and (Get-Content "$Out\says.txt") -eq $version)
Remove-Item "$Out\says.txt"

# It runs while it is uninstalled, and has files of its own and one of the user.
$app = Start-Process "$place\sanguina.exe" -ArgumentList '--minimizado' -PassThru
Start-Sleep 5
Check 'it runs' (!$app.HasExited -and (Test-Path "$data\gestor.lock"))
[Microsoft.Win32.Registry]::SetValue($run, 'Sanguina', "`"$place\sanguina.exe`" --minimizado")
New-Item -ItemType Directory "$data\downloads\mine" | Out-Null
Set-Content "$data\downloads\mine\project.json" '{}'
$command = (Get-ItemProperty $list).QuietUninstallString
Check 'the list of programs knows how to remove it' ($command -eq "`"$place\sanguina.exe`" --desinstalar-callado")
Silent "$place\sanguina.exe" '--desinstalar-callado'
# The program that removed it waits for somebody to delete it.
for ($i = 0; $i -lt 100 -and (Get-ChildItem $env:TEMP\sanguina-*.exe); $i++) { Start-Sleep -Milliseconds 100 }
Check 'it ended' $app.HasExited
Check 'nothing of the application is left' (!(Test-Path $place) -and !(Get-ChildItem $env:TEMP\sanguina-*.exe) -and !(Test-Path $link) -and !(Test-Path $list))
Check 'it no longer starts with the session' (!(Starts))
Check 'the wallpapers of the user stay, and nothing else' ("$(Get-ChildItem -Name $data)" -eq 'downloads' -and (Test-Path "$data\downloads\mine\project.json"))
Remove-Item -Recurse $data
