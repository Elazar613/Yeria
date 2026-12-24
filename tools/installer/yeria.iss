; Yeria - a regular Windows setup wizard (Inno Setup, free): Hebrew, right to left, no console window.
; Installs for this Windows user only (no administrator needed) in %LOCALAPPDATA%\Programs\Yeria,
; with shortcuts, "Open with" for PDF files and an entry in "Installed apps".
; Built by make_installer.ps1:  ISCC /DSrc=<dist\Yeria> /DOut=<folder> /DAppVer=<version> yeria.iss
#ifndef Src
  #define Src "..\..\dist\Yeria"
#endif
#ifndef Out
  #define Out "..\.."
#endif
#ifndef AppVer
  #define AppVer "0.1.0"
#endif

[Setup]
AppId={{6C1F0E52-6B7A-4D0B-9A51-59D1E3A7C0A1}
AppName=יריעה
AppVerName=יריעה {#AppVer}
AppVersion={#AppVer}
AppPublisher=Yeria
AppPublisherURL=https://github.com/Elazar613/Yeria
AppCopyright=Copyright (C) 2026 The Yeria authors
LicenseFile=terms-he.txt
VersionInfoVersion={#AppVer}
VersionInfoDescription=Yeria setup
DefaultDirName={localappdata}\Programs\Yeria
DisableDirPage=yes
DisableProgramGroupPage=yes
DisableReadyPage=yes
PrivilegesRequired=lowest
OutputDir={#Out}
OutputBaseFilename=Yeria-setup
SetupIconFile=..\..\resources\app\yeria.ico
UninstallDisplayIcon={app}\yeria.exe
UninstallDisplayName=יריעה (Yeria)
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
WizardImageFile=wizard.bmp
WizardSmallImageFile=wizard-small.bmp
WizardSizePercent=120
CloseApplications=yes
RestartApplications=no
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
ShowLanguageDialog=no

[Languages]
Name: "he"; MessagesFile: "compiler:Languages\Hebrew.isl"

[CustomMessages]
he.DesktopIcon=קיצור דרך בשולחן העבודה
he.LaunchNow=לפתוח את יריעה עכשיו
he.WordAddinDone=בוורד יש עכשיו לשונית "יריעה". אם וורד פתוח, צריך לסגור אותו ולפתוח מחדש.
he.WordAddin=להוסיף את יריעה לוורד (לשונית "יריעה": שמירה כ-PDF, חתימה ועוד)

[Messages]
he.FinishedLabel=יריעה הותקנה.%n%nבלחיצה ימנית על קובץ PDF יש עכשיו "ערוך עם יריעה" (ב-Windows 11 תחת "הצג אפשרויות נוספות"), ויריעה מופיעה גם ב"פתח באמצעות".%n%nכדי שכל קובצי ה-PDF ייפתחו ביריעה: בתוך יריעה, עריכה > הגדרות.

[Tasks]
Name: "desktopicon"; Description: "{cm:DesktopIcon}"
Name: "wordaddin"; Description: "{cm:WordAddin}"; Check: WordInstalled

[InstallDelete]
; an older version's files do not stay behind
Type: filesandordirs; Name: "{app}\*"

[Files]
Source: "{#Src}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{userprograms}\יריעה"; Filename: "{app}\yeria.exe"; WorkingDir: "{app}"; Comment: "יריעה - עריכת PDF"
Name: "{userdesktop}\יריעה"; Filename: "{app}\yeria.exe"; WorkingDir: "{app}"; Comment: "יריעה - עריכת PDF"; Tasks: desktopicon

[Run]
; "Open with", "Edit with Yeria" and a place among the default PDF programs - written by Yeria itself
Filename: "{app}\yeria.exe"; Parameters: "--register"; Flags: runhidden waituntilterminated
; the Word add-in (a "Yeria" tab on Word's ribbon, like Acrobat's) - per user, no administrator
Filename: "{app}\yeria.exe"; Parameters: "--install-word-addin"; Flags: runhidden waituntilterminated; Tasks: wordaddin
Filename: "{app}\yeria.exe"; Description: "{cm:LaunchNow}"; Flags: postinstall nowait skipifsilent

[UninstallRun]
Filename: "{app}\yeria.exe"; Parameters: "--unregister"; Flags: runhidden waituntilterminated; RunOnceId: "unregister"

[Code]
// the "add to Word" box is shown only when Word is installed (same test as Yeria itself)
function WordInstalled(): Boolean;
var
  p: String;
begin
  Result := (RegQueryStringValue(HKLM64, 'SOFTWARE\Microsoft\Windows\CurrentVersion\App Paths\Winword.exe', '', p) and FileExists(p)) or
            (RegQueryStringValue(HKLM32, 'SOFTWARE\Microsoft\Windows\CurrentVersion\App Paths\Winword.exe', '', p) and FileExists(p)) or
            (RegQueryStringValue(HKCU, 'SOFTWARE\Microsoft\Windows\CurrentVersion\App Paths\Winword.exe', '', p) and FileExists(p));
end;

// Yeria's tool server (yeria-cli.exe, run in the background by Claude and other AI programs
// connected to Yeria) has no window, so Windows cannot ask it to close: it is stopped here. It
// holds nothing unsaved; the AI program starts it again when it is needed.
procedure StopToolServers();
var
  rc: Integer;
begin
  Exec(ExpandConstant('{sys}\taskkill.exe'), '/F /IM yeria-cli.exe', '', SW_HIDE, ewWaitUntilTerminated, rc);
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  StopToolServers();
  Result := '';
end;

function InitializeUninstall(): Boolean;
begin
  StopToolServers();
  Result := True;
end;

// the old installer (IExpress + PowerShell) left its own "Installed apps" entry and shortcuts
procedure CurStepChanged(CurStep: TSetupStep);
begin
  if CurStep = ssInstall then
  begin
    RegDeleteKeyIncludingSubkeys(HKCU, 'Software\Microsoft\Windows\CurrentVersion\Uninstall\Yeria');
    DeleteFile(ExpandConstant('{app}\uninstall.ps1'));
  end;
end;

// the finish page mentions Word only when the add-in was added
procedure CurPageChanged(CurPageID: Integer);
begin
  if (CurPageID = wpFinished) and WizardIsTaskSelected('wordaddin') then
  begin
    WizardForm.FinishedLabel.Caption := WizardForm.FinishedLabel.Caption + #13#10#13#10 + CustomMessage('WordAddinDone');
    WizardForm.AdjustLabelHeight(WizardForm.FinishedLabel);
  end;
end;
