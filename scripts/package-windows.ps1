# Makes the files of a release for Windows: the archive that the updater downloads, the installer for people,
# the signed description of the update, and their SHA-256 sums. The ones of macOS come from `package.sh`, and
# both go to the same release: no name is in both.
#
# Usage: pwsh scripts\package-windows.ps1 <version> [output folder]
#
# <version> has to be the VERSION in gestor\name.blood. The release key comes in the environment as
# SANGUINA_RELEASE_KEY, in PEM. Without it everything is built and the update files stay unsigned, so that no
# installed copy accepts them. It needs PowerShell 7, which can read such a key, and Inno Setup 6.
#Requires -Version 7
param([Parameter(Mandatory)][string]$Version, [string]$Out = (Join-Path $PSScriptRoot '..\out\release'))
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 3

# Nothing that is started from here on inherits the key.
$key = $env:SANGUINA_RELEASE_KEY
Remove-Item Env:SANGUINA_RELEASE_KEY -ErrorAction Ignore

$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
function Constant($name, $file) {
    if ([IO.File]::ReadAllText("$root\$file") -notmatch "(?m)^pub const ${name}: str = `"(.*)`"\r?$") { throw "no $name in $file" }
    $Matches[1]
}
$name = Constant 'APP_NAME' 'gestor\name.blood'
$public = Constant 'UPDATE_KEY' 'gestor\name.blood'
$minimum = Constant 'MINIMUM' 'ventanas_gestor\update.blood'
$ours = Constant 'VERSION' 'gestor\name.blood'
if ($Version -ne $ours) { throw "the version in gestor\name.blood is $ours, not $Version" }

New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path
$work = Join-Path ([IO.Path]::GetTempPath()) "sanguina-$PID"
try {
    & "$root\gestor\empaquetar.ps1" -Out $work -Installer
    $base = "$name-$Version-windows-x86_64"
    $files = @("$base.zip", "$base-setup.exe", 'update-windows.json')
    foreach ($f in $files[0], $files[1]) { Move-Item -Force "$work\$f" "$Out\$f" }
    Remove-Item "$Out\update-windows.json.sig" -ErrorAction Ignore

    Write-Host '==> update files'
    $size = (Get-Item "$Out\$base.zip").Length
    $sha = (Get-FileHash -Algorithm SHA256 "$Out\$base.zip").Hash.ToLowerInvariant()
    $text = "{`n  `"version`": `"$Version`",`n  `"minimum_windows`": `"$minimum`",`n  `"file`": `"$base.zip`",`n  `"size`": $size,`n  `"sha256`": `"$sha`"`n}`n"
    $bytes = [Text.UTF8Encoding]::new($false).GetBytes($text)
    [IO.File]::WriteAllBytes("$Out\update-windows.json", $bytes)
    if ($key) {
        $format = [Security.Cryptography.DSASignatureFormat]::Rfc3279DerSequence
        $hash = [Security.Cryptography.HashAlgorithmName]::SHA256
        $signer = [Security.Cryptography.ECDsa]::Create()
        try { $signer.ImportFromPem($key) } catch { throw 'cannot sign: SANGUINA_RELEASE_KEY is not a private key in PEM' }
        $signature = $signer.SignData($bytes, $hash, $format)
        $signer.Dispose()
        # The application has the public key: a release signed with another one would reach nobody.
        $point = [Convert]::FromHexString($public)
        $check = [Security.Cryptography.ECDsa]::Create([Security.Cryptography.ECParameters]@{
            Curve = [Security.Cryptography.ECCurve+NamedCurves]::nistP256
            Q     = [Security.Cryptography.ECPoint]@{ X = $point[1..32]; Y = $point[33..64] }
        })
        if (!$check.VerifyData($bytes, $signature, $hash, $format)) { throw 'SANGUINA_RELEASE_KEY is not the key of UPDATE_KEY in gestor\name.blood' }
        [IO.File]::WriteAllBytes("$Out\update-windows.json.sig", $signature)
        $files += 'update-windows.json.sig'
    } else {
        Write-Warning 'no SANGUINA_RELEASE_KEY: update-windows.json is unsigned and no installed copy will accept it'
    }
    $sums = $files | ForEach-Object { "$((Get-FileHash -Algorithm SHA256 "$Out\$_").Hash.ToLowerInvariant())  $_`n" }
    [IO.File]::WriteAllText("$Out\SHA256SUMS-windows.txt", -join $sums)
    Write-Host (-join $sums)
} finally {
    $key = $null
    Remove-Item -Recurse -Force $work -ErrorAction Ignore
}
