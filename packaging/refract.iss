; Inno Setup script for Refract (MIT). Built in CI: iscc /DAppVersion=x.y.z /DSrcDir=... refract.iss
#ifndef AppVersion
  #define AppVersion "0.1.0"
#endif
#ifndef SrcDir
  #define SrcDir "..\dist"
#endif
[Setup]
AppId={{6E3C9B2A-4F1D-4C7E-9A8B-2D5F7E1C3A90}
AppName=Refract
AppVersion={#AppVersion}
AppPublisher=p1e2r
AppPublisherURL=https://github.com/p1e2r/refract
DefaultDirName={autopf}\Refract
DefaultGroupName=Refract
DisableProgramGroupPage=yes
UninstallDisplayIcon={app}\refract.exe
SetupIconFile=refract.ico
OutputDir={#SrcDir}
OutputBaseFilename=Refract-Setup
Compression=lzma2
SolidCompression=yes
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
PrivilegesRequiredOverridesAllowed=dialog
LicenseFile=..\LICENSE
WizardStyle=modern

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"

[Files]
Source: "{#SrcDir}\refract.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\LICENSE"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{autoprograms}\Refract"; Filename: "{app}\refract.exe"
Name: "{autodesktop}\Refract"; Filename: "{app}\refract.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\refract.exe"; Description: "{cm:LaunchProgram,Refract}"; Flags: nowait postinstall skipifsilent
