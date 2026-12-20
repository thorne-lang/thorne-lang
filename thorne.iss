[Setup]
AppName=Thorne Programming Language
AppVersion=1.1.0
DefaultDirName={localappdata}\Thorne
DefaultGroupName=Thorne
PrivilegesRequired=lowest
ChangesEnvironment=yes
OutputDir=dist
OutputBaseFilename=Thorne-Setup-1.1.0
Compression=lzma2
SolidCompression=yes

; --- Visual Styling ---
WizardStyle=modern
WizardImageBackColor=$1E1E2E
DisableWelcomePage=no

[Files]
Source: "dist\thorne\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Tasks]
Name: "addpath"; Description: "Add Thorne (thc) to your PATH"; Flags: checkedonce
Name: "vscode"; Description: "Install Thorne VS Code extension"; Flags: checkedonce

[Registry]
Root: HKCU; Subkey: "Environment"; ValueType: expandsz; ValueName: "Path"; ValueData: "{olddata};{app}\bin"; Tasks: addpath; Check: NeedsAddPath('{app}\bin')

[Run]
Filename: "cmd.exe"; Parameters: "/c code --install-extension ""{app}\vscode\thorne-lang-1.0.0.vsix"""; Flags: runhidden; Tasks: vscode

[Code]
function NeedsAddPath(Param: string): boolean;
var
  OrigPath: string;
begin
  if not RegQueryStringValue(HKEY_CURRENT_USER, 'Environment', 'Path', OrigPath) then
    Result := True
  else
    Result := Pos(';' + Uppercase(Param) + ';', ';' + Uppercase(OrigPath) + ';') = 0;
end;
