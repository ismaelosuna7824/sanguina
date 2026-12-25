; The installer: for one user, without an administrator, in one step. `empaquetar.ps1` gives the names.
;
; The programs are in a folder of their own, `app`: an update changes everything in it at once, and what
; uninstalls stays outside.
[Setup]
AppId={#Id}
AppName={#Name}
AppVersion={#Version}
AppVerName={#Name} {#Version}
AppPublisher={#Name}
AppPublisherURL=https://github.com/ismaelosuna7824/sanguina
AppSupportURL=https://github.com/ismaelosuna7824/sanguina/issues
DefaultDirName={userpf}\{#Name}
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion={#Minimum}
DisableProgramGroupPage=yes
DisableDirPage=yes
DisableReadyPage=yes
SetupIconFile=logo.ico
UninstallDisplayIcon={app}\app\sanguina.exe
UninstallDisplayName={#Name}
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

[CustomMessages]
en.DeleteWallpapers=Also delete the wallpapers that you downloaded with {#Name}?%n%nWallpapers in your own folders stay where they are in any case.
es.DeleteWallpapers=¿Eliminar también los fondos que descargaste con {#Name}?%n%nLos fondos que están en tus propias carpetas se quedan donde están en cualquier caso.
en.StillRunning={#Name} is still running. Quit it from its icon next to the clock and try again.
es.StillRunning={#Name} sigue abierto. Sal desde su icono junto al reloj e inténtalo de nuevo.

[InstallDelete]
; What an older version had and this one does not.
Type: filesandordirs; Name: "{app}\app"

[Files]
Source: "{#Source}\*"; DestDir: "{app}\app"; Flags: recursesubdirs ignoreversion

[Icons]
Name: "{userprograms}\{#Name}"; Filename: "{app}\app\sanguina.exe"; AppUserModelID: "{#Id}"

[Run]
Filename: "{app}\app\sanguina.exe"; Description: "{cm:LaunchProgram,{#Name}}"; Flags: nowait postinstall skipifsilent

[UninstallDelete]
; An update brought files that this list does not have.
Type: filesandordirs; Name: "{app}\app"
Type: filesandordirs; Name: "{app}\.{#Id}.update"

[Code]
function DeleteAppContainerProfile(Name: String): Integer;
  external 'DeleteAppContainerProfile@userenv.dll stdcall delayload';

// Asks the one that runs to quit, and waits until its files are free.
function Quit: Boolean;
var
  Code, I: Integer;
  Player: String;
begin
  Result := True;
  Player := ExpandConstant('{app}\app\fondo.exe');
  if not FileExists(Player) then exit;
  Exec(ExpandConstant('{app}\app\sanguina.exe'), '--salir', '', SW_HIDE, ewWaitUntilTerminated, Code);
  for I := 1 to 50 do begin
    // A program that runs can be renamed but not written to.
    if FileCopy(Player, Player + '.try', False) and DeleteFile(Player) and RenameFile(Player + '.try', Player) then exit;
    Sleep(100);
  end;
  DeleteFile(Player + '.try');
  Result := False;
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  if Quit then Result := '' else Result := CustomMessage('StillRunning');
end;

function InitializeUninstall: Boolean;
begin
  Result := Quit;
  if not Result then SuppressibleMsgBox(CustomMessage('StillRunning'), mbError, MB_OK, IDOK);
end;

// Ends the sign-in that DepotDownloader keeps outside of our folders. The application wrote down where.
procedure SignOut(Data: String);
var
  Raw: AnsiString;
  Store: String;
begin
  if not LoadStringFromFile(Data + '\depotdownloader\token-store.txt', Raw) then exit;
  Store := Trim(UTF8Decode(Raw));
  StringChangeEx(Store, '/', '\', True);
  if (Pos('\..', Store) = 0) and (Pos(Lowercase(ExpandConstant('{localappdata}\IsolatedStorage\')), Lowercase(Store)) = 1) and (Lowercase(ExtractFileName(Store)) = 'account.config') then
    DeleteFile(Store);
end;

// Whether the user has downloads: an empty folder does not count.
function HasAny(Folder: String): Boolean;
var
  Found: TFindRec;
begin
  Result := False;
  if not FindFirst(Folder + '\*', Found) then exit;
  repeat
    Result := (Found.Name <> '.') and (Found.Name <> '..');
  until Result or not FindNext(Found);
  FindClose(Found);
end;

// Everything in the data folder but the wallpapers goes.
procedure Clear(Data: String; Wallpapers: Boolean);
var
  Found: TFindRec;
  Name: String;
begin
  if not FindFirst(Data + '\*', Found) then exit;
  repeat
    Name := Lowercase(Found.Name);
    if (Name = '.') or (Name = '..') or (not Wallpapers and ((Name = 'downloads') or (Name = 'steam'))) then continue;
    if Found.Attributes and FILE_ATTRIBUTE_DIRECTORY <> 0 then DelTree(Data + '\' + Found.Name, True, True, True)
    else DeleteFile(Data + '\' + Found.Name);
  until not FindNext(Found);
  FindClose(Found);
  RemoveDir(Data + '\downloads');
  RemoveDir(Data);
end;

procedure CurUninstallStepChanged(Step: TUninstallStep);
var
  Data: String;
  Wallpapers: Boolean;
begin
  if Step <> usPostUninstall then exit;
  RegDeleteValue(HKCU, 'Software\Microsoft\Windows\CurrentVersion\Run', '{#Name}');
  RegDeleteValue(HKCU, 'Software\Microsoft\Windows\CurrentVersion\Explorer\StartupApproved\Run', '{#Name}');
  // The container of the process that runs the scripts of wallpapers.
  try
    DeleteAppContainerProfile('Sanguina.Scripts');
  except
  end;
  Data := ExpandConstant('{localappdata}\{#Name}');
  if not DirExists(Data) then exit;
  SignOut(Data);
  Wallpapers := True;
  if HasAny(Data + '\downloads') or HasAny(Data + '\steam\steamapps\workshop\content') then
    Wallpapers := SuppressibleMsgBox(CustomMessage('DeleteWallpapers'), mbConfirmation, MB_YESNO or MB_DEFBUTTON2, IDNO) = IDYES;
  Clear(Data, Wallpapers);
end;
