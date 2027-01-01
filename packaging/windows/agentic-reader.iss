; Inno Setup 6.3 or later. Packs build-windows, which stage.ps1 and the sidecar
; build fill (see README). Pass the version: ISCC /DAppVersion=0.1.0 agentic-reader.iss
; To sign the installer and the uninstaller, add /DSign and /Sreadersign=<command>.

#ifndef AppVersion
  #error Pass /DAppVersion=<version from CMakeLists.txt>
#endif

#define Stage AddBackslash(SourcePath) + "..\..\build-windows\"
#if !FileExists(Stage + "app\agentic-reader.exe")
  #error build-windows\app\agentic-reader.exe is missing
#endif
#if !FileExists(Stage + "reader-sidecar\reader-sidecar.exe")
  #error build-windows\reader-sidecar\reader-sidecar.exe is missing
#endif
#if !FileExists(Stage + "reader-sidecar\tools\pdftoppm.exe")
  #error build-windows\reader-sidecar\tools\pdftoppm.exe is missing
#endif

; The app holds this mutex while it runs (app/src/main.cpp).
#define RunningMutex "AgenticReaderRunning"

[Setup]
; Placeholder, like the Flatpak's ID. Changing it after a release makes a second entry in the list of apps.
AppId=io.github.zaid.AgenticReader
AppName=Agentic Reader
AppVersion={#AppVersion}
VersionInfoVersion={#AppVersion}
UninstallDisplayIcon={app}\agentic-reader.exe
; "lowest" makes auto constants and HKA mean this user's folders and registry.
PrivilegesRequired=lowest
DefaultDirName={autopf}\Agentic Reader
DisableProgramGroupPage=yes
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
; Windows 10 version 1903, the first with activeCodePage (app/windows/agentic-reader.manifest).
MinVersion=10.0.18362
AppMutex={#RunningMutex}
ChangesAssociations=yes
WizardStyle=modern
Compression=lzma2
SolidCompression=yes
OutputDir=..\..\build-windows\installer
OutputBaseFilename=agentic-reader-{#AppVersion}-setup
#ifdef Sign
SignTool=readersign
#endif

[Tasks]
Name: "associatepdf"; Description: "Offer Agentic Reader in the ""Open with"" list of .pdf files"; Flags: unchecked

[InstallDelete]
; An update must not leave files of the older sidecar behind.
Type: filesandordirs; Name: "{app}\reader-sidecar"

[Files]
Source: "..\..\build-windows\app\*"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\..\build-windows\reader-sidecar\*"; DestDir: "{app}\reader-sidecar"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{autoprograms}\Agentic Reader"; Filename: "{app}\agentic-reader.exe"

[Registry]
Root: HKA; Subkey: "Software\Classes\.pdf\OpenWithProgids"; ValueType: string; ValueName: "AgenticReader.pdf"; ValueData: ""; Flags: uninsdeletevalue; Tasks: associatepdf
Root: HKA; Subkey: "Software\Classes\AgenticReader.pdf"; ValueType: string; ValueName: ""; ValueData: "PDF document"; Flags: uninsdeletekey; Tasks: associatepdf
Root: HKA; Subkey: "Software\Classes\AgenticReader.pdf\DefaultIcon"; ValueType: string; ValueName: ""; ValueData: "{app}\agentic-reader.exe,0"; Tasks: associatepdf
Root: HKA; Subkey: "Software\Classes\AgenticReader.pdf\shell\open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\agentic-reader.exe"" ""%1"""; Tasks: associatepdf

[Run]
Filename: "{app}\agentic-reader.exe"; Description: "{cm:LaunchProgram,Agentic Reader}"; Flags: nowait postinstall skipifsilent

[Code]
// AppMutex covers the app window. The sidecar and the CLI can close a little later, and Windows locks
// a program's files until it ends. Setup and Uninstall wait for them before they change anything.

function IsLocked(Name: String): Boolean;
var
  Stream: TFileStream;
begin
  Result := False;
  Name := ExpandConstant('{app}\' + Name);
  if FileExists(Name) then
  try
    Stream := TFileStream.Create(Name, fmOpenReadWrite or fmShareExclusive);
    Stream.Free;
  except
    Result := True;
  end;
end;

function IsInUse: Boolean;
begin
  Result := CheckForMutexes('{#RunningMutex}') or
    IsLocked('agentic-reader.exe') or
    IsLocked('reader-sidecar\reader-sidecar.exe') or
    IsLocked('reader-sidecar\_internal\claude_agent_sdk\_bundled\claude.exe') or
    IsLocked('reader-sidecar\tools\pdftoppm.exe');
end;

// An empty text means that nothing runs any more.
function WaitUntilClosed: String;
var
  Tries: Integer;
begin
  Result := '';
  for Tries := 1 to 40 do begin
    if not IsInUse then
      Exit;
    Sleep(500);
  end;
  Result := 'Agentic Reader is still running, or its files cannot be changed. Nothing was changed. ' +
    'Close it, or restart Windows, and try again.';
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  Result := WaitUntilClosed;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  Problem: String;
begin
  if CurUninstallStep <> usUninstall then
    Exit;
  Problem := WaitUntilClosed;
  if Problem <> '' then begin
    SuppressibleMsgBox(Problem, mbError, MB_OK, IDOK);
    Abort;
  end;
end;
