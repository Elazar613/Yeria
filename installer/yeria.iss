; Yeria installer (Inno Setup 6). Build after "build.bat Release deploy":
;   iscc /DAppVersion=0.1.0 installer\yeria.iss
#ifndef AppVersion
  #define AppVersion "0.1.0"
#endif

[Setup]
AppId={{6F1E2C3A-8B7D-4E5F-9A1B-2C3D4E5F6A7B}
AppName=Yeria
AppVersion={#AppVersion}
AppPublisher=Yeria open source project
AppPublisherURL=https://github.com/
DefaultDirName={autopf}\Yeria
DefaultGroupName=Yeria
UninstallDisplayIcon={app}\yeria.exe
OutputDir=..\dist
OutputBaseFilename=Yeria-{#AppVersion}-setup
Compression=lzma2/ultra64
SolidCompression=yes
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
PrivilegesRequiredOverridesAllowed=dialog
PrivilegesRequired=lowest
LicenseFile=..\LICENSE
SetupIconFile=..\resources\app\yeria.ico
WizardStyle=modern
ChangesAssociations=yes

[Languages]
Name: "hebrew"; MessagesFile: "compiler:Languages\Hebrew.isl"
Name: "english"; MessagesFile: "compiler:Default.isl"
Name: "russian"; MessagesFile: "compiler:Languages\Russian.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"
Name: "pdfassoc"; Description: "PDF → Yeria"; GroupDescription: "{cm:AdditionalIcons}"

[Files]
Source: "..\dist\Yeria\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{group}\Yeria"; Filename: "{app}\yeria.exe"
Name: "{group}\{cm:UninstallProgram,Yeria}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\Yeria"; Filename: "{app}\yeria.exe"; Tasks: desktopicon

[Registry]
Root: HKA; Subkey: "Software\Classes\Yeria.Document"; ValueType: string; ValueData: "PDF Document (Yeria)"; Flags: uninsdeletekey; Tasks: pdfassoc
Root: HKA; Subkey: "Software\Classes\Yeria.Document\DefaultIcon"; ValueType: string; ValueData: """{app}\yeria.exe"",0"; Tasks: pdfassoc
Root: HKA; Subkey: "Software\Classes\Yeria.Document\shell\open\command"; ValueType: string; ValueData: """{app}\yeria.exe"" ""%1"""; Tasks: pdfassoc
Root: HKA; Subkey: "Software\Classes\.pdf\OpenWithProgids"; ValueType: string; ValueName: "Yeria.Document"; ValueData: ""; Flags: uninsdeletevalue; Tasks: pdfassoc

[Run]
Filename: "{app}\yeria.exe"; Description: "{cm:LaunchProgram,Yeria}"; Flags: nowait postinstall skipifsilent
