; The installer: for one user, without an administrator, in one step. `empaquetar.ps1` gives the names. It has no
; program of its own to uninstall: the application takes itself away with `--desinstalar` (`host_remove_win.c`).
[Setup]
AppId={#Id}
AppName={#Name}
AppVersion={#Version}
AppVerName={#Name} {#Version}
AppPublisher={#Name}
DefaultDirName={userpf}\{#Name}
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion={#Minimum}
DisableProgramGroupPage=yes
DisableDirPage=yes
DisableReadyPage=yes
SetupIconFile=logo.ico
Uninstallable=no
VersionInfoVersion={#Number}
WizardStyle=modern
Compression=lzma2/ultra64
SolidCompression=yes
; Ours run without a window that Windows could ask to close: they are asked below.
CloseApplications=no
ShowLanguageDialog=auto

[Languages]
Name: "en"; MessagesFile: "compiler:Default.isl"
Name: "es"; MessagesFile: "compiler:Languages\Spanish.isl"
Name: "de"; MessagesFile: "compiler:Languages\German.isl"
Name: "fr"; MessagesFile: "compiler:Languages\French.isl"
Name: "ja"; MessagesFile: "compiler:Languages\Japanese.isl"
Name: "ptBR"; MessagesFile: "compiler:Languages\BrazilianPortuguese.isl"
Name: "ru"; MessagesFile: "compiler:Languages\Russian.isl"

[CustomMessages]
en.StillRunning={#Name} is still running. Quit it from its icon next to the clock and try again.
es.StillRunning={#Name} sigue abierto. Sal desde su icono junto al reloj e inténtalo de nuevo.
de.StillRunning={#Name} läuft noch. Beende es über das Symbol neben der Uhr und versuche es erneut.
fr.StillRunning={#Name} est encore en cours d’exécution. Quittez l’app depuis son icône à côté de l’horloge, puis réessayez.
ja.StillRunning={#Name}がまだ実行中です。時計の横のアイコンから終了して、もう一度お試しください。
ptBR.StillRunning=O {#Name} ainda está em execução. Encerre-o pelo ícone ao lado do relógio e tente de novo.
ru.StillRunning={#Name} ещё работает. Завершите её через значок рядом с часами и повторите попытку.

[InstallDelete]
; What an older version had and this one does not, and an update that did not end.
Type: filesandordirs; Name: "{app}\assets"
Type: filesandordirs; Name: "{app}\..\.{#Id}.update"

[Files]
Source: "{#Source}\*"; DestDir: "{app}"; Flags: recursesubdirs ignoreversion

[Icons]
Name: "{userprograms}\{#Name}"; Filename: "{app}\sanguina.exe"; AppUserModelID: "{#Id}"

#define List "Software\Microsoft\Windows\CurrentVersion\Uninstall\" + Id
[Registry]
Root: HKCU; Subkey: "{#List}"; ValueType: string; ValueName: "DisplayName"; ValueData: "{#Name}"
Root: HKCU; Subkey: "{#List}"; ValueType: string; ValueName: "DisplayVersion"; ValueData: "{#Version}"
Root: HKCU; Subkey: "{#List}"; ValueType: string; ValueName: "DisplayIcon"; ValueData: "{app}\sanguina.exe"
Root: HKCU; Subkey: "{#List}"; ValueType: string; ValueName: "Publisher"; ValueData: "{#Name}"
Root: HKCU; Subkey: "{#List}"; ValueType: string; ValueName: "URLInfoAbout"; ValueData: "https://github.com/ismaelosuna7824/sanguina"
Root: HKCU; Subkey: "{#List}"; ValueType: string; ValueName: "InstallLocation"; ValueData: "{app}"
Root: HKCU; Subkey: "{#List}"; ValueType: string; ValueName: "UninstallString"; ValueData: """{app}\sanguina.exe"" --desinstalar"
Root: HKCU; Subkey: "{#List}"; ValueType: string; ValueName: "QuietUninstallString"; ValueData: """{app}\sanguina.exe"" --desinstalar-callado"
Root: HKCU; Subkey: "{#List}"; ValueType: dword; ValueName: "EstimatedSize"; ValueData: "{#Size}"
Root: HKCU; Subkey: "{#List}"; ValueType: dword; ValueName: "NoModify"; ValueData: "1"
Root: HKCU; Subkey: "{#List}"; ValueType: dword; ValueName: "NoRepair"; ValueData: "1"

[Run]
Filename: "{app}\sanguina.exe"; Description: "{cm:LaunchProgram,{#Name}}"; Flags: nowait postinstall skipifsilent

[Code]
// Asks the one that runs to quit, and waits until its files are free.
function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  Code, I: Integer;
  Player: String;
begin
  Result := '';
  Player := ExpandConstant('{app}\fondo.exe');
  if not FileExists(Player) then exit;
  Exec(ExpandConstant('{app}\sanguina.exe'), '--salir', '', SW_HIDE, ewWaitUntilTerminated, Code);
  for I := 1 to 50 do begin
    // A program that runs can be renamed but not written to.
    if FileCopy(Player, Player + '.try', False) and DeleteFile(Player) and RenameFile(Player + '.try', Player) then exit;
    Sleep(100);
  end;
  DeleteFile(Player + '.try');
  Result := CustomMessage('StillRunning');
end;
