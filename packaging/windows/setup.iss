; The installer. Run it with: iscc /DVersion=v0.0.1 /DOutput=name packaging\windows\setup.iss
; It needs build\codepointer-blood.exe and the three libraries of Visual C++ beside it, and writes to dist.
#ifndef Version
  #define Version "dev"
#endif
#ifndef Output
  #define Output "codepointer-blood-setup"
#endif
#define Name "CodePointer Blood"
#define Exe "codepointer-blood.exe"

[Setup]
AppName={#Name}
AppVersion={#Version}
; Not the one of the main app: both can be installed.
AppId=org.codepointer.codepointer-blood
DefaultDirName={localappdata}\Programs\codepointer-blood
DefaultGroupName={#Name}
DisableProgramGroupPage=yes
SourceDir=..\..
OutputDir=dist
OutputBaseFilename={#Output}
SetupIconFile=flavors\ce\codepointer-ce.ico
UninstallDisplayIcon={app}\{#Exe}
Compression=lzma2
SolidCompression=yes
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; Flags: unchecked

[Files]
Source: "build\{#Exe}"; DestDir: "{app}"; Flags: ignoreversion
Source: "build\msvcp140.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "build\vcruntime140.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "build\vcruntime140_1.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "scintilla\lib\License.txt"; DestDir: "{app}"; DestName: "Scintilla-License.txt"; Flags: ignoreversion

[InstallDelete]
; The name has the version in it, so an update would leave the old one beside the new one.
Type: files; Name: "{group}\{#Name}*.lnk"

[Icons]
Name: "{group}\{#Name} - {#Version}"; Filename: "{app}\{#Exe}"
Name: "{autodesktop}\{#Name}"; Filename: "{app}\{#Exe}"; Tasks: desktopicon

[Registry]
; "Edit with" in the menu of text files. It does not take over the default program.
Root: HKCU; Subkey: "Software\Classes\txtfile\shell\{#Name}"; ValueType: string; ValueData: "Edit with {#Name}"; Flags: uninsdeletekey
Root: HKCU; Subkey: "Software\Classes\txtfile\shell\{#Name}\command"; ValueType: string; ValueData: """{app}\{#Exe}"" ""%1"""

[Run]
Filename: "{app}\{#Exe}"; Description: "{cm:LaunchProgram,{#Name}}"; Flags: nowait postinstall skipifsilent
