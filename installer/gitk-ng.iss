; Inno Setup script of the Windows installer. Built by .github/workflows/build.yml:
;   iscc /DAppVersion=1.0.0 installer\gitk-ng.iss      (after build.cmd filled dist\)
; Per-user install by default (no admin rights needed); the user can pick an all-users install.

#ifndef AppVersion
  #define AppVersion "0.0.0"
#endif
#define AppName "gitk-ng"
#define AppExe "gg.exe"
#define AppUrl "https://github.com/kegechen/gitk-ng"

[Setup]
AppId={{B88813B7-050D-4FF6-BF0F-973A8DAE09ED}
AppName={#AppName}
AppVersion={#AppVersion}
AppVerName={#AppName} {#AppVersion}
AppPublisher=kegechen
AppPublisherURL={#AppUrl}
AppSupportURL={#AppUrl}/issues
AppUpdatesURL={#AppUrl}/releases
DefaultDirName={autopf}\{#AppName}
DefaultGroupName={#AppName}
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
ChangesEnvironment=yes
LicenseFile=..\LICENSE
SetupIconFile=..\res\gitk-ng.ico
UninstallDisplayIcon={app}\{#AppExe}
UninstallDisplayName={#AppName}
OutputDir=..\build\installer
OutputBaseFilename={#AppName}-{#AppVersion}-windows-x64-setup
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
CloseApplications=yes

[Languages]
#define ChsIsl AddBackslash(CompilerPath) + "Languages\ChineseSimplified.isl"
; the first one is for systems in neither language
Name: "en"; MessagesFile: "compiler:Default.isl"
#if FileExists(ChsIsl)
Name: "chs"; MessagesFile: "compiler:Languages\ChineseSimplified.isl"
#endif

[CustomMessages]
AddToPath=Add gg to PATH (start it from a terminal by typing gg)
ContextMenu=Add "Open with gitk-ng" to the folder context menu of Explorer
ContextMenuText=Open with gitk-ng
#if FileExists(ChsIsl)
chs.AddToPath=把 gg 添加到 PATH（在命令行里输入 gg 即可启动）
chs.ContextMenu=在资源管理器的文件夹右键菜单中添加“用 gitk-ng 打开”
chs.ContextMenuText=用 gitk-ng 打开
#endif

[Tasks]
Name: "addtopath"; Description: "{cm:AddToPath}"
Name: "contextmenu"; Description: "{cm:ContextMenu}"; Flags: unchecked
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

[Files]
Source: "..\dist\*"; DestDir: "{app}"; Excludes: "*.pdb"; Flags: ignoreversion recursesubdirs
Source: "..\LICENSE"; DestDir: "{app}"; DestName: "LICENSE.txt"; Flags: ignoreversion
Source: "..\THIRD-PARTY-NOTICES.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\licenses\*"; DestDir: "{app}\licenses"; Flags: ignoreversion

[Icons]
Name: "{autoprograms}\{#AppName}"; Filename: "{app}\{#AppExe}"
Name: "{autodesktop}\{#AppName}"; Filename: "{app}\{#AppExe}"; Tasks: desktopicon

[Registry]
; HKA: the user's classes for a per-user install, the machine's for an all-users one
Root: HKA; Subkey: "Software\Classes\Directory\shell\{#AppName}"; ValueType: string; ValueName: ""; ValueData: "{cm:ContextMenuText}"; Flags: uninsdeletekey; Tasks: contextmenu
Root: HKA; Subkey: "Software\Classes\Directory\shell\{#AppName}"; ValueType: string; ValueName: "Icon"; ValueData: """{app}\{#AppExe}"""; Tasks: contextmenu
Root: HKA; Subkey: "Software\Classes\Directory\shell\{#AppName}\command"; ValueType: string; ValueName: ""; ValueData: """{app}\{#AppExe}"" -C ""%1\."""; Tasks: contextmenu
Root: HKA; Subkey: "Software\Classes\Directory\Background\shell\{#AppName}"; ValueType: string; ValueName: ""; ValueData: "{cm:ContextMenuText}"; Flags: uninsdeletekey; Tasks: contextmenu
Root: HKA; Subkey: "Software\Classes\Directory\Background\shell\{#AppName}"; ValueType: string; ValueName: "Icon"; ValueData: """{app}\{#AppExe}"""; Tasks: contextmenu
Root: HKA; Subkey: "Software\Classes\Directory\Background\shell\{#AppName}\command"; ValueType: string; ValueName: ""; ValueData: """{app}\{#AppExe}"" -C ""%V\."""; Tasks: contextmenu

[Run]
Filename: "{app}\{#AppExe}"; Description: "{cm:LaunchProgram,{#AppName}}"; Flags: nowait postinstall skipifsilent unchecked runasoriginaluser

[Code]
// PATH: the user's for a per-user install, the machine's for an all-users one.
function EnvRoot: Integer;
begin
  if IsAdminInstallMode then
    Result := HKEY_LOCAL_MACHINE
  else
    Result := HKEY_CURRENT_USER;
end;

function EnvKey: String;
begin
  if IsAdminInstallMode then
    Result := 'SYSTEM\CurrentControlSet\Control\Session Manager\Environment'
  else
    Result := 'Environment';
end;

function MarkerKey: String;
begin
  Result := 'Software\{#AppName}\Install';
end;

function NormalizePathItem(S: String): String;
begin
  Result := Trim(S);
  if (Length(Result) >= 2) and (Result[1] = '"') and (Result[Length(Result)] = '"') then
    Result := Copy(Result, 2, Length(Result) - 2);
  while (Length(Result) > 3) and (Result[Length(Result)] = '\') do
    Delete(Result, Length(Result), 1);
end;

procedure AddToPath(Dir: String);
var
  Paths, Rest, Item, NormDir: String;
  P: Integer;
begin
  if RegValueExists(EnvRoot, EnvKey, 'Path') then begin
    if not RegQueryStringValue(EnvRoot, EnvKey, 'Path', Paths) then
      exit; // non-string or unreadable: never overwrite existing PATH
  end else
    Paths := '';

  NormDir := NormalizePathItem(Dir);
  Rest := Paths;
  while Rest <> '' do begin
    P := Pos(';', Rest);
    if P > 0 then begin
      Item := Copy(Rest, 1, P - 1);
      Delete(Rest, 1, P);
    end else begin
      Item := Rest;
      Rest := '';
    end;
    if CompareText(NormalizePathItem(Item), NormDir) = 0 then
      exit; // already present (do not mark as added by us)
  end;

  if (Paths <> '') and (Paths[Length(Paths)] <> ';') then
    Paths := Paths + ';';
  if RegWriteExpandStringValue(EnvRoot, EnvKey, 'Path', Paths + Dir) then
    RegWriteDWordValue(EnvRoot, MarkerKey, 'AddedToPath', 1);
end;

procedure RemoveFromPath(Dir: String);
var
  Paths, Rest, Item, OutPaths, NormDir: String;
  Added: Cardinal;
  P: Integer;
  Removed: Boolean;
begin
  if (not RegQueryDWordValue(EnvRoot, MarkerKey, 'AddedToPath', Added)) or (Added = 0) then
    exit;
  if not RegQueryStringValue(EnvRoot, EnvKey, 'Path', Paths) then
    exit;

  NormDir := NormalizePathItem(Dir);
  Rest := Paths;
  OutPaths := '';
  Removed := False;
  while Rest <> '' do begin
    P := Pos(';', Rest);
    if P > 0 then begin
      Item := Copy(Rest, 1, P - 1);
      Delete(Rest, 1, P);
    end else begin
      Item := Rest;
      Rest := '';
    end;
    if CompareText(NormalizePathItem(Item), NormDir) = 0 then begin
      Removed := True;
    end else if Item <> '' then begin
      if OutPaths <> '' then
        OutPaths := OutPaths + ';';
      OutPaths := OutPaths + Item;
    end;
  end;

  if Removed then
    RegWriteExpandStringValue(EnvRoot, EnvKey, 'Path', OutPaths);
  RegDeleteValue(EnvRoot, MarkerKey, 'AddedToPath');
  RegDeleteKeyIfEmpty(EnvRoot, MarkerKey);
  RegDeleteKeyIfEmpty(EnvRoot, 'Software\{#AppName}');
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if (CurStep = ssPostInstall) and WizardIsTaskSelected('addtopath') then
    AddToPath(ExpandConstant('{app}'));
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usPostUninstall then
    RemoveFromPath(ExpandConstant('{app}'));
end;
