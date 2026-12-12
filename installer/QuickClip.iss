; ==============================================================================
; @file        QuickClip.iss
; @brief       QuickClip Windows 安装、升级与高安全卸载 Inno Setup 6 脚本
; @details     1. 默认当前用户级安装（无需管理员权限），安装目录与 %AppData%\QuickClip 分离；
;              2. 强制 AppendDefaultDirName=yes 且不使用 [UninstallDelete] 删除 {app}，
;                 确保卸载只删除本安装器写入的文件，不会清理用户的其他文件夹；
;              3. 升级或卸载前通过跨进程消息安全退出 QuickClip，升级前自动备份数据库快照；
;              4. 卸载默认保留剪贴板历史；仅当用户明确确认删除时，采用白名单 + 重解析点保护
;                 清理 %AppData%\QuickClip 下的受管文件与受管子目录，不跟随符号链接或联接点。
; @author      MumeTrace
; @date        2026-12-12
; ==============================================================================

#ifndef AppVersion
  #define AppVersion "1.6.0"
#endif

#ifndef BuildOutputDir
  #define BuildOutputDir "..\build\vs2022-x64\Release"
#endif

#define AppName "QuickClip"
#define AppPublisher "MumeTrace"
#define AppURL "https://github.com/MumeTrace/QuickClip"
#define AppExeName "QuickClip.exe"

[Setup]
AppId={{8D6B4A7E-9F53-4E5F-B822-2E7B7F1E2A41}
AppName={#AppName}
AppVersion={#AppVersion}
AppVerName={#AppName} v{#AppVersion}
AppPublisher={#AppPublisher}
AppPublisherURL={#AppURL}
AppSupportURL={#AppURL}/issues
AppUpdatesURL={#AppURL}/releases
; 默认安装到当前用户目录，支持用户在向导中自定义目录；AppendDefaultDirName=yes 防止直接选到父目录根
DefaultDirName={autopf}\{#AppName}
AppendDefaultDirName=yes
UsePreviousAppDir=yes
DisableDirPage=no
DefaultGroupName={#AppName}
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
OutputDir=..\dist
OutputBaseFilename=QuickClip-Setup-v{#AppVersion}-x64
SetupIconFile=..\resources\icons\quickclip.ico
UninstallDisplayIcon={app}\{#AppExeName}
UninstallDisplayName={#AppName} v{#AppVersion}
WizardStyle=modern
WizardImageFile=assets\wizard_large.bmp
WizardSmallImageFile=assets\wizard_small.bmp
Compression=lzma2/ultra64
SolidCompression=yes
MinVersion=10.0.17763
CloseApplications=no
RestartApplications=no

[Languages]
; 若本机 Inno Setup 已安装简体中文语言包可改用 ChineseSimplified.isl；默认自带英文基底并配中文文案
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "创建桌面快捷方式 (Create Desktop Shortcut)"; GroupDescription: "快捷方式:"; Flags: checkedonce
Name: "autostart_user"; Description: "开机自动启动 - 普通权限（推荐，随 Windows 登录托盘静默运行）"; GroupDescription: "启动选项:"; Flags: unchecked
Name: "autostart_admin"; Description: "开机自动启动 - 管理员权限计划任务（仅用于管理员窗口自动粘贴/热键，会请求 UAC 授权）"; GroupDescription: "启动选项:"; Flags: unchecked

[Files]
; 仅分发 Release 主程序与说明文档，PDB 调试符号单独归档不打入用户安装包
Source: "{#BuildOutputDir}\{#AppExeName}"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\README.md"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{autoprograms}\{#AppName}\{#AppName}"; Filename: "{app}\{#AppExeName}"; IconFilename: "{app}\{#AppExeName}"
Name: "{autoprograms}\{#AppName}\卸载 {#AppName}"; Filename: "{uninstallexe}"
Name: "{autodesktop}\{#AppName}"; Filename: "{app}\{#AppExeName}"; IconFilename: "{app}\{#AppExeName}"; Tasks: desktopicon

[Registry]
; 普通权限开机自启：仅当用户明确勾选 autostart_user 时写入，卸载时自动清除
Root: HKCU; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueType: string; ValueName: "QuickClip"; ValueData: """{app}\{#AppExeName}"" --autostart"; Tasks: autostart_user; Flags: uninsdeletevalue
; 无论安装时是否勾选，卸载时均清理程序内曾开启过的普通自启项与任务管理器覆盖项
Root: HKCU; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueName: "QuickClip"; Flags: uninsdeletevalue dontcreatekey
Root: HKCU; Subkey: "Software\Microsoft\Windows\CurrentVersion\Explorer\StartupApproved\Run"; ValueName: "QuickClip"; Flags: uninsdeletevalue dontcreatekey

[Run]
Filename: "{app}\{#AppExeName}"; Description: "立即启动 {#AppName}"; Flags: nowait postinstall skipifsilent

; 注意：故意不设置针对 {app} 的 [UninstallDelete]，
; Inno Setup 只会删除本安装包安装清单中的文件，并在 {app} 为空时移除该目录，不误删用户其他文件。

[Code]
const
  QC_FILE_ATTR_DIRECTORY = $00000010;
  QC_FILE_ATTR_REPARSE_POINT = $00000400;
  QC_INVALID_FILE_ATTRIBUTES = $FFFFFFFF;

function FindWindowW(lpClassName, lpWindowName: string): HWND;
  external 'FindWindowW@user32.dll stdcall';

function RegisterWindowMessageW(lpString: string): UINT;
  external 'RegisterWindowMessageW@user32.dll stdcall';

function PostMessageW(hWnd: HWND; Msg: UINT; wParam, lParam: Longint): BOOL;
  external 'PostMessageW@user32.dll stdcall';

function GetFileAttributesW(lpFileName: string): DWORD;
  external 'GetFileAttributesW@kernel32.dll stdcall';

function IsReparsePoint(const Path: string): Boolean;
var
  Attrs: DWORD;
begin
  Attrs := GetFileAttributesW(Path);
  Result := (Attrs <> QC_INVALID_FILE_ATTRIBUTES) and ((Attrs and QC_FILE_ATTR_REPARSE_POINT) <> 0);
end;

function IsRealDirectory(const Path: string): Boolean;
var
  Attrs: DWORD;
begin
  Attrs := GetFileAttributesW(Path);
  Result := (Attrs <> QC_INVALID_FILE_ATTRIBUTES) and
            ((Attrs and QC_FILE_ATTR_DIRECTORY) <> 0) and
            ((Attrs and QC_FILE_ATTR_REPARSE_POINT) = 0);
end;

{ 通过跨进程注册消息安全关闭运行中的 QuickClip（先落盘关库再移除托盘） }
function StopRunningQuickClipGracefully(TimeoutMs: Integer): Boolean;
var
  Hwnd: HWND;
  QuitMsg: UINT;
  Elapsed: Integer;
begin
  Hwnd := FindWindowW('QuickClipMainWindowClass', '');
  if Hwnd = 0 then
  begin
    Result := True;
    Exit;
  end;

  QuitMsg := RegisterWindowMessageW('QuickClip.GracefulExitInstance');
  if QuitMsg <> 0 then
    PostMessageW(Hwnd, QuitMsg, 0, 0);

  Elapsed := 0;
  while Elapsed < TimeoutMs do
  begin
    Sleep(100);
    Elapsed := Elapsed + 100;
    if FindWindowW('QuickClipMainWindowClass', '') = 0 then
    begin
      Result := True;
      Exit;
    end;
  end;
  Result := (FindWindowW('QuickClipMainWindowClass', '') = 0);
end;

{ 覆盖升级前对已有数据库与配置做一致性备份快照 }
procedure BackupUserDataBeforeUpgrade();
var
  DataDir, DbFile, CfgFile, BackupDir, Stamp: string;
begin
  DataDir := RemoveBackslashUnlessRoot(ExpandConstant('{userappdata}\QuickClip'));
  if not IsRealDirectory(DataDir) then
    Exit;

  DbFile := DataDir + '\quickclip.db';
  CfgFile := DataDir + '\config.ini';
  if (not FileExists(DbFile)) and (not FileExists(CfgFile)) then
    Exit;

  Stamp := GetDateTimeString('yyyymmdd-hhnnss', '-', ':');
  BackupDir := DataDir + '\backups\pre-upgrade-' + Stamp;
  if ForceDirectories(BackupDir) then
  begin
    if FileExists(DbFile) then
      CopyFile(DbFile, BackupDir + '\quickclip.db', False);
    if FileExists(CfgFile) then
      CopyFile(CfgFile, BackupDir + '\config.ini', False);
  end;
end;

{ 安全清理受管子目录：不跟随符号链接或目录联接点（Reparse Point） }
procedure SafeCleanManagedSubDir(const SubDir: string);
var
  FindRec: TFindRec;
  ItemPath: string;
begin
  if not IsRealDirectory(SubDir) then
    Exit;

  if FindFirst(SubDir + '\*', FindRec) then
  begin
    try
      repeat
        if (FindRec.Name <> '.') and (FindRec.Name <> '..') then
        begin
          ItemPath := SubDir + '\' + FindRec.Name;
          if IsReparsePoint(ItemPath) then
          begin
            { 重解析点（符号链接/联接点）：不递归进入目标目录，直接跳过 }
            Continue;
          end
          else if (FindRec.Attributes and QC_FILE_ATTR_DIRECTORY) <> 0 then
          begin
            SafeCleanManagedSubDir(ItemPath);
            RemoveDir(ItemPath);
          end
          else
          begin
            DeleteFile(ItemPath);
          end;
        end;
      until not FindNext(FindRec);
    finally
      FindClose(FindRec);
    end;
  end;
  RemoveDir(SubDir);
end;

{ 受管数据目录安全校验与白名单清理：只允许清理 %AppData%\QuickClip 内受管项 }
procedure SafeDeleteQuickClipUserData();
var
  AppDataRoot, DataDir: string;
begin
  AppDataRoot := RemoveBackslashUnlessRoot(ExpandConstant('{userappdata}'));
  DataDir := RemoveBackslashUnlessRoot(AppDataRoot + '\QuickClip');

  { 多重路径安全边界校验：禁止空路径、磁盘根目录、重解析点及非 %AppData%\QuickClip 路径 }
  if (Length(DataDir) <= 3) or (Length(AppDataRoot) <= 3) then
    Exit;
  if CompareText(ExtractFileDir(DataDir), AppDataRoot) <> 0 then
    Exit;
  if CompareText(ExtractFileName(DataDir), 'QuickClip') <> 0 then
    Exit;
  if not IsRealDirectory(DataDir) then
    Exit;

  { 仅删除 QuickClip 受管文件 }
  DeleteFile(DataDir + '\quickclip.db');
  DeleteFile(DataDir + '\quickclip.db-wal');
  DeleteFile(DataDir + '\quickclip.db-shm');
  DeleteFile(DataDir + '\quickclip.db-journal');
  DeleteFile(DataDir + '\config.ini');
  DeleteFile(DataDir + '\config.ini.tmp');

  { 仅清理 QuickClip 受管子目录（内部同样拒绝跟随重解析点） }
  SafeCleanManagedSubDir(DataDir + '\cache');
  SafeCleanManagedSubDir(DataDir + '\appearance');
  SafeCleanManagedSubDir(DataDir + '\logs');
  SafeCleanManagedSubDir(DataDir + '\backups');

  { 仅当目录完全为空时才移除外壳目录，若用户混放了个人文件仍会被完整保留 }
  RemoveDir(DataDir);
end;

procedure RemoveElevatedStartupTask();
var
  ResultCode: Integer;
begin
  Exec('schtasks.exe', '/Delete /TN "QuickClip_AutoStart" /F', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  Result := '';
  if not StopRunningQuickClipGracefully(4000) then
  begin
    Result := '检测到 QuickClip 仍在运行且未能自动退出，请先在系统托盘右键退出 QuickClip 后重试安装。';
    Exit;
  end;
  BackupUserDataBeforeUpgrade();
end;

procedure CurStepChanged(CurStep: TSetupStep);
var
  ExePath, Params: string;
  ErrorCode: Integer;
begin
  if CurStep = ssPostInstall then
  begin
    { 若用户勾选高权限自启，单独请求 UAC 创建登录计划任务；授权被拒时不影响程序手动运行 }
    if WizardIsTaskSelected('autostart_admin') then
    begin
      ExePath := ExpandConstant('{app}\{#AppExeName}');
      Params := '/Create /TN "QuickClip_AutoStart" /TR "\"' + ExePath + '\" --autostart" /SC ONLOGON /RL HIGHEST /F';
      if not ShellExec('runas', 'schtasks.exe', Params, '', SW_HIDE, ewWaitUntilTerminated, ErrorCode) then
      begin
        SuppressibleMsgBox('未能创建管理员权限开机自启计划任务（授权被取消或系统策略限制）。' + #13#10 +
               '不影响 QuickClip 正常使用，您随时可在程序设置中开启普通权限开机自启。',
               mbInformation, MB_OK, IDOK);
      end;
    end;
  end;
end;

function InitializeUninstall(): Boolean;
begin
  Result := True;
  if not StopRunningQuickClipGracefully(4000) then
  begin
    if SuppressibleMsgBox('检测到 QuickClip 正在后台运行，请先退出后再卸载。' + #13#10 +
              '是否继续尝试卸载？', mbConfirmation, MB_YESNO or MB_DEFBUTTON2, IDNO) = IDNO then
    begin
      Result := False;
    end;
  end;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  DataDir: string;
begin
  if CurUninstallStep = usUninstall then
  begin
    RemoveElevatedStartupTask();
  end
  else if CurUninstallStep = usPostUninstall then
  begin
    DataDir := RemoveBackslashUnlessRoot(ExpandConstant('{userappdata}\QuickClip'));
    if IsRealDirectory(DataDir) then
    begin
      { 默认选中“否”（保留数据），静默卸载同样默认保留，只有用户明确确认才执行受管目录白名单清理 }
      if SuppressibleMsgBox('是否同时删除 QuickClip 的本地剪贴板历史、配置与界面壁纸？' + #13#10 + #13#10 +
                '受管数据目录：' + DataDir + #13#10 + #13#10 +
                '• 选择「否」（推荐）：保留历史记录与配置，方便日后重装直接恢复；' + #13#10 +
                '• 选择「是」：仅清理上述 QuickClip 受管数据目录，不会触碰其他任何文件夹。',
                mbConfirmation, MB_YESNO or MB_DEFBUTTON2, IDNO) = IDYES then
      begin
        SafeDeleteQuickClipUserData();
      end;
    end;
  end;
end;
