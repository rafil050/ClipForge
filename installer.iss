[Setup]
AppName=ClipForge
AppVersion=2.0.1
AppPublisher=ClipForge Open Source
DefaultDirName={autopf}\ClipForge
DefaultGroupName=ClipForge
UninstallDisplayIcon={app}\ClipForge.exe
OutputDir=dist
OutputBaseFilename=ClipForge-Setup
SetupIconFile=src\clipforge.ico
Compression=lzma2/normal
SolidCompression=yes
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
WizardStyle=modern
PrivilegesRequired=lowest

[Languages]
Name: "russian"; MessagesFile: "compiler:Languages\Russian.isl"
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"

[Files]
Source: "ClipForge.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "bin\ffmpeg.exe"; DestDir: "{app}\bin"; Flags: ignoreversion
Source: "bin\ffprobe.exe"; DestDir: "{app}\bin"; Flags: ignoreversion
Source: "bin\ffplay.exe"; DestDir: "{app}\bin"; Flags: ignoreversion
Source: "bin\yt-dlp.exe"; DestDir: "{app}\bin"; Flags: ignoreversion
Source: "bin\deno.exe"; DestDir: "{app}\bin"; Flags: ignoreversion
Source: "LICENSE"; DestDir: "{app}"; Flags: ignoreversion
Source: "README.md"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{group}\ClipForge"; Filename: "{app}\ClipForge.exe"
Name: "{autodesktop}\ClipForge"; Filename: "{app}\ClipForge.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\ClipForge.exe"; Description: "{cm:LaunchProgram,ClipForge}"; Flags: nowait postinstall skipifsilent
