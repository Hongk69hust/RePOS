[Setup]
AppName=RePOS
AppVersion=3.0.0
DefaultDirName={commonappdata}\RePOS
DefaultGroupName=RePOS
DisableDirPage=no
DisableProgramGroupPage=yes
PrivilegesRequired=admin
OutputDir=release
OutputBaseFilename=RePOS_setup
SetupIconFile=repos.ico
UninstallDisplayIcon={app}\RePOS.exe
Compression=lzma2/max
SolidCompression=yes
UsePreviousTasks=no

[Tasks]
Name: "desktopicon"; Description: "Create a &desktop shortcut (can right-click -> Pin to taskbar)"; GroupDescription: "Shortcuts & System Tray:"
Name: "trayicon"; Description: "Show RePOS icon in &system tray (bottom-right taskbar)"; GroupDescription: "Shortcuts & System Tray:"
Name: "installpawnio"; Description: "Install &PawnIO kernel driver (required for CPU/GPU hardware sensors)"; GroupDescription: "Required Drivers & Tools:"; Check: not IsPawnIOInstalled
#if FileExists("RTSSSetup.exe")
Name: "installrtss"; Description: "Install &RivaTuner Statistics Server (required for game FPS telemetry)"; GroupDescription: "Required Drivers & Tools:"; Check: not IsRTSSInstalled
#endif

[Files]
Source: "dist\RePOS\*"; DestDir: "{app}"; Excludes: "config.json,config.json.tmp"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "repos.ico"; DestDir: "{app}"; Flags: ignoreversion
Source: "PawnIO_setup.exe"; DestDir: "{tmp}"; Flags: ignoreversion deleteafterinstall; Tasks: installpawnio
#if FileExists("RTSSSetup.exe")
Source: "RTSSSetup.exe"; DestDir: "{tmp}"; Flags: ignoreversion deleteafterinstall; Tasks: installrtss
#endif

[Icons]
Name: "{group}\RePOS"; Filename: "{app}\RePOS.exe"; Parameters: "--open"; IconFilename: "{app}\repos.ico"
Name: "{group}\Open Install Folder"; Filename: "{app}"
Name: "{group}\Uninstall RePOS"; Filename: "{uninstallexe}"
Name: "{commondesktop}\RePOS"; Filename: "{app}\RePOS.exe"; Parameters: "--open"; IconFilename: "{app}\repos.ico"; Tasks: desktopicon

[Run]
Filename: "{tmp}\PawnIO_setup.exe"; StatusMsg: "Installing PawnIO hardware sensor driver..."; Flags: waituntilterminated; Tasks: installpawnio
#if FileExists("RTSSSetup.exe")
Filename: "{tmp}\RTSSSetup.exe"; Parameters: "/S"; StatusMsg: "Installing RivaTuner Statistics Server (RTSS)..."; Flags: waituntilterminated; Tasks: installrtss
Filename: "powershell.exe"; Parameters: "-NoProfile -ExecutionPolicy Bypass -Command ""$rt = @((Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'RivaTuner Statistics Server\RTSS.exe'), (Join-Path $env:ProgramFiles 'RivaTuner Statistics Server\RTSS.exe')) | Where-Object {{ Test-Path $_ } | Select-Object -First 1; if ($rt) {{ $a = New-ScheduledTaskAction -Execute $rt; $t = New-ScheduledTaskTrigger -AtLogOn; $t.Delay = 'PT5S'; $p = New-ScheduledTaskPrincipal -GroupId 'BUILTIN\Administrators' -RunLevel Highest; $s = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -StartWhenAvailable -ExecutionTimeLimit ([TimeSpan]::Zero); Register-ScheduledTask -TaskName 'RePOS_RTSS' -Action $a -Trigger $t -Principal $p -Settings $s -Force; Start-Process $rt }"""; Flags: runhidden waituntilterminated; Tasks: installrtss
#endif

Filename: "schtasks.exe"; Parameters: "/Delete /TN ""RTSS Bridge"" /F"; Flags: runhidden waituntilterminated
Filename: "schtasks.exe"; Parameters: "/Delete /TN ""PCMonitor"" /F"; Flags: runhidden waituntilterminated
Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""RTSS Bridge (Port 5055)"""; Flags: runhidden waituntilterminated
Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""RePOS (Port 5055)"""; Flags: runhidden waituntilterminated
Filename: "netsh.exe"; Parameters: "advfirewall firewall add rule name=""RePOS (Port 5055)"" dir=in action=allow protocol=TCP localport=5055 profile=any"; Flags: runhidden waituntilterminated

Filename: "powershell.exe"; Parameters: "-NoProfile -ExecutionPolicy Bypass -Command ""$a = New-ScheduledTaskAction -Execute '{app}\RePOS.exe' -WorkingDirectory '{app}'; $t = New-ScheduledTaskTrigger -AtLogOn; $t.Delay = 'PT3S'; $p = New-ScheduledTaskPrincipal -GroupId 'BUILTIN\Administrators' -RunLevel Highest; $s = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -StartWhenAvailable -ExecutionTimeLimit ([TimeSpan]::Zero) -MultipleInstances IgnoreNew -Priority 5; Register-ScheduledTask -TaskName 'RePOS' -Action $a -Trigger $t -Principal $p -Settings $s -Force"""; Flags: runhidden waituntilterminated; Tasks: trayicon
Filename: "powershell.exe"; Parameters: "-NoProfile -ExecutionPolicy Bypass -Command ""$a = New-ScheduledTaskAction -Execute '{app}\RePOS.exe' -Argument '--no-tray' -WorkingDirectory '{app}'; $t = New-ScheduledTaskTrigger -AtLogOn; $t.Delay = 'PT3S'; $p = New-ScheduledTaskPrincipal -GroupId 'BUILTIN\Administrators' -RunLevel Highest; $s = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -StartWhenAvailable -ExecutionTimeLimit ([TimeSpan]::Zero) -MultipleInstances IgnoreNew -Priority 5; Register-ScheduledTask -TaskName 'RePOS' -Action $a -Trigger $t -Principal $p -Settings $s -Force"""; Flags: runhidden waituntilterminated; Tasks: not trayicon

Filename: "schtasks.exe"; Parameters: "/Run /TN ""RePOS"""; Flags: runhidden waituntilterminated
Filename: "{app}\RePOS.exe"; Parameters: "--open"; Description: "Open RePOS Telemetry Hub"; Flags: postinstall skipifsilent nowait

[UninstallRun]
Filename: "schtasks.exe"; Parameters: "/End /TN ""RePOS"""; Flags: runhidden waituntilterminated; RunOnceId: "EndTask"
Filename: "schtasks.exe"; Parameters: "/End /TN ""RePOS_RTSS"""; Flags: runhidden waituntilterminated; RunOnceId: "EndRTSSTask"
Filename: "taskkill.exe"; Parameters: "/F /IM RePOS.exe"; Flags: runhidden waituntilterminated; RunOnceId: "KillProc"
Filename: "taskkill.exe"; Parameters: "/F /IM PCMonitorSender.exe"; Flags: runhidden waituntilterminated; RunOnceId: "KillSender"
Filename: "schtasks.exe"; Parameters: "/Delete /TN ""RePOS"" /F"; Flags: runhidden waituntilterminated; RunOnceId: "DelTask"
Filename: "schtasks.exe"; Parameters: "/Delete /TN ""RePOS_RTSS"" /F"; Flags: runhidden waituntilterminated; RunOnceId: "DelRTSSTask"
Filename: "netsh.exe"; Parameters: "advfirewall firewall delete rule name=""RePOS (Port 5055)"""; Flags: runhidden waituntilterminated; RunOnceId: "DelFW"

[UninstallDelete]
Type: files; Name: "{app}\config.json"
Type: files; Name: "{app}\config.json.tmp"
Type: dirifempty; Name: "{app}"

[Code]
function ExtractExePath(const CmdLine: String): String;
var
  S: String;
  P: Integer;
begin
  Result := '';
  S := Trim(CmdLine);
  if S = '' then Exit;
  if S[1] = '"' then
  begin
    Delete(S, 1, 1);
    P := Pos('"', S);
    if P > 0 then
      Result := Copy(S, 1, P - 1)
    else
      Result := S;
  end else
  begin
    P := Pos(' ', S);
    if P > 0 then
      Result := Copy(S, 1, P - 1)
    else
      Result := S;
  end;
end;

function GetUninstallString(const SubKey: String): String;
begin
  Result := '';
  if IsWin64 and RegQueryStringValue(HKLM64, SubKey, 'UninstallString', Result) and (Result <> '') then
    Exit;
  if RegQueryStringValue(HKLM32, SubKey, 'UninstallString', Result) and (Result <> '') then
    Exit;
  RegQueryStringValue(HKLM, SubKey, 'UninstallString', Result);
end;

function GetRTSSUninstallString: String;
var
  pf86, pf64, P: String;
begin
  Result := GetUninstallString('SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\RTSS');
  if Result <> '' then Exit;
  Result := GetUninstallString('SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\RivaTuner Statistics Server');
  if Result <> '' then Exit;
  if RegQueryStringValue(HKLM32, 'SOFTWARE\Unwinder\RTSS', 'InstallPath', P) and (P <> '') then
  begin
    if FileExists(ExtractFileDir(P) + '\Uninstall.exe') then
    begin
      Result := '"' + ExtractFileDir(P) + '\Uninstall.exe"';
      Exit;
    end;
  end;
  pf86 := GetEnv('ProgramFiles(x86)');
  pf64 := GetEnv('ProgramW6432');
  if (pf86 <> '') and FileExists(pf86 + '\RivaTuner Statistics Server\Uninstall.exe') then
    Result := '"' + pf86 + '\RivaTuner Statistics Server\Uninstall.exe"'
  else if (pf64 <> '') and FileExists(pf64 + '\RivaTuner Statistics Server\Uninstall.exe') then
    Result := '"' + pf64 + '\RivaTuner Statistics Server\Uninstall.exe"';
end;

function IsPawnIOInstalled: Boolean;
var
  pf64: String;
begin
  pf64 := GetEnv('ProgramW6432');
  Result :=
    RegKeyExists(HKLM, 'SYSTEM\CurrentControlSet\Services\PawnIO') and
    (
      ((pf64 <> '') and FileExists(pf64 + '\PawnIO\PawnIOLib.dll')) or
      FileExists(ExpandConstant('{pf}\PawnIO\PawnIOLib.dll'))
    );
end;

function IsRTSSInstalled: Boolean;
var
  pf86, pf64, P, UninstExe: String;
begin
  Result := False;
  if RegQueryStringValue(HKLM32, 'SOFTWARE\Unwinder\RTSS', 'InstallPath', P) and (P <> '') and FileExists(P) then
  begin
    Result := True;
    Exit;
  end;
  if IsWin64 and RegQueryStringValue(HKLM64, 'SOFTWARE\Unwinder\RTSS', 'InstallPath', P) and (P <> '') and FileExists(P) then
  begin
    Result := True;
    Exit;
  end;
  UninstExe := ExtractExePath(GetRTSSUninstallString);
  if (UninstExe <> '') and FileExists(ExtractFileDir(UninstExe) + '\RTSS.exe') then
  begin
    Result := True;
    Exit;
  end;
  pf86 := GetEnv('ProgramFiles(x86)');
  pf64 := GetEnv('ProgramW6432');
  Result :=
    FileExists(ExpandConstant('{pf}\RivaTuner Statistics Server\RTSS.exe')) or
    FileExists(ExpandConstant('{pf}\MSI Afterburner\RTSS.exe')) or
    ((pf86 <> '') and (FileExists(pf86 + '\RivaTuner Statistics Server\RTSS.exe') or FileExists(pf86 + '\MSI Afterburner\RTSS.exe'))) or
    ((pf64 <> '') and (FileExists(pf64 + '\RivaTuner Statistics Server\RTSS.exe') or FileExists(pf64 + '\MSI Afterburner\RTSS.exe')));
end;

procedure RunCommandLine(const CmdLine: String);
var
  S, ExePath, Params: String;
  P, ResultCode, ShowCmd: Integer;
begin
  S := Trim(CmdLine);
  if S = '' then Exit;
  if S[1] = '"' then
  begin
    Delete(S, 1, 1);
    P := Pos('"', S);
    if P > 0 then
    begin
      ExePath := Copy(S, 1, P - 1);
      Params := Trim(Copy(S, P + 1, Length(S)));
    end else
    begin
      ExePath := S;
      Params := '';
    end;
  end else
  begin
    P := Pos(' ', S);
    if P > 0 then
    begin
      ExePath := Copy(S, 1, P - 1);
      Params := Trim(Copy(S, P + 1, Length(S)));
    end else
    begin
      ExePath := S;
      Params := '';
    end;
  end;
  if Pos('/S', Uppercase(Params)) > 0 then
    ShowCmd := SW_HIDE
  else
    ShowCmd := SW_SHOW;
  Exec(ExePath, Params, '', ShowCmd, ewWaitUntilTerminated, ResultCode);
end;

procedure StopRePOSProcesses;
var
  ResultCode: Integer;
begin
  Exec('schtasks.exe', '/End /TN "RTSS Bridge"', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
  Exec('schtasks.exe', '/End /TN "PCMonitor"', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
  Exec('schtasks.exe', '/End /TN "RePOS"', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
  Exec('schtasks.exe', '/End /TN "RePOS_RTSS"', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
  Exec('taskkill.exe', '/F /IM RTSSBridge.exe', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
  Exec('taskkill.exe', '/F /IM RePOS.exe', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
  Exec('taskkill.exe', '/F /IM PCMonitorSender.exe', '', SW_HIDE, ewWaitUntilTerminated, ResultCode);
  Sleep(300);
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
  StopRePOSProcesses;
  Result := '';
end;

function InitializeUninstall: Boolean;
begin
  StopRePOSProcesses;
  Result := True;
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if CurStep = ssPostInstall then
  begin
#if FileExists("RTSSSetup.exe")
    if WizardIsTaskSelected('installrtss') then
      RegWriteDWordValue(HKLM, 'SOFTWARE\RePOS', 'InstalledRTSS', 1);
#endif
  end;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
var
  UninstCmd, MsgText: String;
  FlagVal: Cardinal;
  DummyCode: Integer;
begin
  if CurUninstallStep = usPostUninstall then
  begin
    if not UninstallSilent then
    begin
      UninstCmd := GetRTSSUninstallString;
      if UninstCmd <> '' then
      begin
        if RegQueryDWordValue(HKLM, 'SOFTWARE\RePOS', 'InstalledRTSS', FlagVal) and (FlagVal = 1) then
          MsgText := 'RePOS installed RivaTuner Statistics Server (RTSS).' + #13#10 +
                     'Do you want to uninstall RTSS as well?' + #13#10#13#10 +
                     '(Select No to keep RTSS / MSI Afterburner.)'
        else
          MsgText := 'RivaTuner Statistics Server (RTSS) is installed on this PC.' + #13#10 +
                     'Do you want to uninstall RTSS as well?' + #13#10#13#10 +
                     '(Select No to keep RTSS / MSI Afterburner.)';
        if MsgBox(MsgText, mbConfirmation, MB_YESNO or MB_DEFBUTTON2) = IDYES then
        begin
          Exec('taskkill.exe', '/F /IM RTSS.exe', '', SW_HIDE, ewWaitUntilTerminated, DummyCode);
          Exec('taskkill.exe', '/F /IM RTSSHooksLoader64.exe', '', SW_HIDE, ewWaitUntilTerminated, DummyCode);
          Exec('taskkill.exe', '/F /IM RTSSHooksLoader.exe', '', SW_HIDE, ewWaitUntilTerminated, DummyCode);
          Sleep(300);
          if Pos('/S', Uppercase(UninstCmd)) = 0 then
            UninstCmd := UninstCmd + ' /S';
          RunCommandLine(UninstCmd);
        end;
      end;
    end;
    RegDeleteKeyIncludingSubkeys(HKLM, 'SOFTWARE\RePOS');
  end;
end;