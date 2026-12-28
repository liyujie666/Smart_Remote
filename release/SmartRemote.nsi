Unicode true
RequestExecutionLevel user
ManifestDPIAware true
SetCompressor /SOLID lzma
SetCompressorDictSize 32
CRCCheck force
!include "MUI2.nsh"
!include "x64.nsh"
!include "WinVer.nsh"
!include "FileFunc.nsh"
!include "WordFunc.nsh"

!define Root "$LOCALAPPDATA\Programs\SmartRemote"
!define RegKey "Software\Microsoft\Windows\CurrentVersion\Uninstall\SmartRemote"
!define RunKey "Software\Microsoft\Windows\CurrentVersion\Run"
!define AppIcon "$INSTDIR\app\SmartRemote-pair.ico"
!define MUI_ICON "..\src\remote.ico"
!define MUI_UNICON "..\src\remote.ico"
Name "Smart Remote ${Version}"
InstallDir "${Root}"
OutFile "${Output}"
VIProductVersion "${Version}.0"
VIAddVersionKey "ProductName" "Smart Remote"
VIAddVersionKey "ProductVersion" "${Version}"
VIAddVersionKey "FileDescription" "Smart Remote installer"
VIAddVersionKey "FileVersion" "${Version}"
VIAddVersionKey "LegalCopyright" "Smart Remote contributors"

Var StageOnly
Var ResumeSession
Var ClientMarker
Var SetupMarker
Var NewPath
Var OldPath
!ifndef Patch
Var Clean
!endif
Var Reason
!ifdef Patch
    !define MUI_WELCOMEPAGE_TITLE "更新 Smart Remote"
    !define MUI_WELCOMEPAGE_TEXT "将客户端更新到 v${Version}，保留已安装的运行库与本机设置。$\r$\n$\r$\n请先退出所有运行中的 Smart Remote 客户端。"
!else
    !define MUI_WELCOMEPAGE_TITLE "安装 Smart Remote"
    !define MUI_WELCOMEPAGE_TEXT "将为当前 Windows 用户安装 Smart Remote v${Version}，并在开始菜单和桌面创建快捷方式。$\r$\n$\r$\n安装位置$\r$\n$INSTDIR$\r$\n$\r$\n不安装服务端，不设置开机启动。更新前请退出已安装的客户端。"
!endif
!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_INSTFILES
!define MUI_FINISHPAGE_RUN "$INSTDIR\app\SmartRemote.exe"
!define MUI_FINISHPAGE_RUN_TEXT "启动 Smart Remote"
!insertmacro MUI_PAGE_FINISH
!ifndef Patch
    !insertmacro MUI_UNPAGE_CONFIRM
    !insertmacro MUI_UNPAGE_INSTFILES
!endif
!insertmacro MUI_LANGUAGE "SimpChinese"

Function .onInit
    ${IfNot} ${RunningX64}
    ${OrIfNot} ${AtLeastWin10}
        MessageBox MB_OK|MB_ICONSTOP "需要 Windows 10 或更新的 64 位系统。" /SD IDOK
        Abort
    ${EndIf}
    SetRegView 64
    SetShellVarContext current
    StrCpy $StageOnly 0
    StrCpy $ResumeSession 0
    StrCpy $ClientMarker "Local\SmartRemote.Client.69D57CD1"
    StrCpy $SetupMarker "Local\SmartRemote.Setup.69D57CD1"
    ; Isolated package verification: no registry entries or shortcuts.
    ${GetParameters} $0
    ClearErrors
    ${GetOptions} $0 "/STAGEONLY" $1
    ${IfNot} ${Errors}
        IfSilent +2
        Abort
        StrCmp $INSTDIR "${Root}" 0 +2
        Abort
        StrCpy $StageOnly 1
        StrCpy $ClientMarker "Local\SmartRemote.StageClient.69D57CD1"
        StrCpy $SetupMarker "Local\SmartRemote.StageSetup.69D57CD1"
    ${Else}
        StrCpy $INSTDIR "${Root}"
    ${EndIf}
    ClearErrors
    ${GetOptions} $0 "/RESUME" $1
    ${IfNot} ${Errors}
        IfSilent +2
        Abort
        IfFileExists "$INSTDIR\app\runtime.id" +2
        Abort
        StrCpy $ResumeSession 1
    ${EndIf}
FunctionEnd

!ifndef Patch
Function RemovePayload
    ; The generated list contains only files shipped by the installer.
    !include "${Cleanup}"
    Delete "$Clean\SmartRemote.retired.exe"
    Delete "$Clean\Uninstall.exe"
    RMDir "$Clean"
FunctionEnd
!endif

Section "Smart Remote"
    StrCpy $Reason "安装失败，请检查磁盘空间、写入权限和正在使用的文件。"
    System::Call 'kernel32::CreateMutexW(p0,i0,w "$SetupMarker") p.r0 ?e'
    Pop $1
    ${If} $0 == 0
    ${OrIf} $1 == 183
        StrCpy $Reason "另一个安装程序正在运行。"
        Goto failed
    ${EndIf}
    ${If} $StageOnly == 0
    ${OrIf} $ResumeSession == 1
!ifdef Patch
        StrCpy $2 20
!else
        StrCpy $2 100
!endif
    waitForClient:
        System::Call 'kernel32::OpenMutexW(i 0x100000,i0,w "$ClientMarker") p.r0'
        ${If} $0 != 0
            System::Call 'kernel32::CloseHandle(p r0)'
            ${If} $ResumeSession == 1
            ${AndIf} $2 > 0
                IntOp $2 $2 - 1
                Sleep 100
                Goto waitForClient
            ${EndIf}
!ifdef Patch
            ; Another tray instance can keep the marker alive indefinitely.
            ; A verified, same-runtime patch only renames the EXE. Never
            ; overwrite a loaded image, replace DLLs or stop another client.
            ${If} $ResumeSession == 1
                Goto checkVersion
            ${EndIf}
!endif
            StrCpy $Reason "请先从系统托盘退出所有 Smart Remote 客户端，再重新安装。"
            Goto failed
        ${EndIf}
        ${If} $ResumeSession == 1
            ; Allow the Qt process to finish unloading its runtime.
            Sleep 500
        ${EndIf}
    ${EndIf}
!ifdef Patch
checkVersion:
!endif
    ${If} ${FileExists} "$INSTDIR\app\SmartRemote.exe"
        ${GetFileVersion} "$INSTDIR\app\SmartRemote.exe" $0
        ${VersionCompare} "$0" "${Version}.0" $1
        ${If} $1 == 1
            StrCpy $Reason "已安装更新的版本，不能降级。"
            Goto failed
        ${EndIf}
    ${EndIf}

!ifdef Patch
    StrCpy $Reason "本机运行库与更新包不匹配，请使用完整安装包。"
    IfFileExists "$INSTDIR\app\SmartRemote.exe" 0 failed
    IfFileExists "$INSTDIR\app\SmartRemoteDesktopAgent.exe" 0 failed
    IfFileExists "$INSTDIR\app\Uninstall.exe" 0 failed
    ClearErrors
    FileOpen $0 "$INSTDIR\app\runtime.id" r
    IfErrors failed
    FileRead $0 $1
    FileClose $0
    StrCmp $1 "${Runtime}" 0 failed
    SetOutPath "$INSTDIR\app"
    StrCpy $NewPath "$INSTDIR\app\SmartRemote.next.exe"
    StrCpy $OldPath "$INSTDIR\app\SmartRemote.previous.exe"
    StrCpy $Reason "请先关闭客户端。若上次更新中断，请使用完整安装包修复。"
    IfFileExists "$NewPath" failed
    IfFileExists "$OldPath" failed
    ClearErrors
    File /oname=SmartRemote.next.exe "${Payload}\SmartRemote.exe"
    IfErrors discard
    ExecWait '"$NewPath" --self-test' $1
    IfErrors discard
    StrCmp $1 0 +3
    StrCpy $Reason "新版客户端自检失败，未替换原版本。请使用完整安装包。"
    Goto discard
    ClearErrors
    Rename "$INSTDIR\app\SmartRemote.exe" "$OldPath"
    IfErrors discard
    Rename "$NewPath" "$INSTDIR\app\SmartRemote.exe"
    IfErrors 0 +3
    Rename "$OldPath" "$INSTDIR\app\SmartRemote.exe"
    Goto discard
    ; A second running instance may still map the old image. Keep it out
    ; of the rollback slot and clean it on a later update or uninstall.
    Delete "$INSTDIR\app\SmartRemote.retired.exe"
    Delete "$OldPath"
    IfFileExists "$OldPath" 0 +2
    Rename "$OldPath" "$INSTDIR\app\SmartRemote.retired.exe"
!else
    ; Build and test a complete sibling before swapping either directory.
    ClearErrors
    SetOutPath "$INSTDIR"
    IfErrors failed
    GetTempFileName $NewPath "$INSTDIR"
    IfErrors failed
    Delete "$NewPath"
    SetOutPath "$NewPath"
    IfErrors failed
    File /r "${Payload}\*"
    WriteUninstaller "$NewPath\Uninstall.exe"
    IfErrors discard
    ExecWait '"$NewPath\SmartRemoteDesktopAgent.exe" --self-test' $1
    IfErrors discard
    StrCmp $1 0 +3
    StrCpy $Reason "独立采集代理自检失败，未替换原版本。"
    Goto discard
    ExecWait '"$NewPath\SmartRemote.exe" --self-test' $1
    IfErrors discard
    StrCmp $1 0 +3
    StrCpy $Reason "新版客户端自检失败，未替换原版本。"
    Goto discard
    SetOutPath "$INSTDIR"
    StrCpy $OldPath ""
    ${If} ${FileExists} "$INSTDIR\app\*.*"
        IfFileExists "$INSTDIR\app\runtime.id" 0 discard
        GetTempFileName $OldPath "$INSTDIR"
        IfErrors discard
        Delete "$OldPath"
        Rename "$INSTDIR\app" "$OldPath"
        IfErrors discard
    ${EndIf}
    ClearErrors
    Rename "$NewPath" "$INSTDIR\app"
    ${If} ${Errors}
        StrCmp $OldPath "" discard
        Rename "$OldPath" "$INSTDIR\app"
        Goto discard
    ${EndIf}
    ${If} $OldPath != ""
        StrCpy $Clean "$OldPath"
        Call RemovePayload
    ${EndIf}
!endif
    ${If} $StageOnly == 0
        SetOutPath "$INSTDIR\app"
!ifndef Patch
        CreateShortcut "$SMPROGRAMS\Smart Remote.lnk" "$INSTDIR\app\SmartRemote.exe" "" "${AppIcon}" 0
        CreateShortcut "$DESKTOP\Smart Remote.lnk" "$INSTDIR\app\SmartRemote.exe" "" "${AppIcon}" 0
        WriteRegStr HKCU "${RegKey}" "DisplayName" "Smart Remote"
        WriteRegStr HKCU "${RegKey}" "Publisher" "Smart Remote"
        WriteRegStr HKCU "${RegKey}" "InstallLocation" "$INSTDIR"
        WriteRegStr HKCU "${RegKey}" "DisplayIcon" "${AppIcon}"
        WriteRegStr HKCU "${RegKey}" "UninstallString" '"$INSTDIR\app\Uninstall.exe"'
        WriteRegDWORD HKCU "${RegKey}" "NoModify" 1
        WriteRegDWORD HKCU "${RegKey}" "NoRepair" 1
!endif
        WriteRegStr HKCU "${RegKey}" "DisplayVersion" "${Version}"
        ; SHCNE_UPDATEITEM, SHCNF_PATHW. Refresh only our shell items.
        System::Call 'shell32::SHChangeNotify(i 0x2000, i 5, w "$INSTDIR\app\SmartRemote.exe", p 0)'
        System::Call 'shell32::SHChangeNotify(i 0x2000, i 5, w "$SMPROGRAMS\Smart Remote.lnk", p 0)'
        System::Call 'shell32::SHChangeNotify(i 0x2000, i 5, w "$DESKTOP\Smart Remote.lnk", p 0)'
    ${EndIf}
    Goto done
discard:
!ifdef Patch
    Delete "$NewPath"
!else
    SetOutPath "$INSTDIR"
    StrCpy $Clean "$NewPath"
    Call RemovePayload
!endif
failed:
    MessageBox MB_OK|MB_ICONSTOP "$Reason" /SD IDOK
    ${If} $ResumeSession == 1
    ${AndIf} $StageOnly == 0
        Exec '"$INSTDIR\app\SmartRemote.exe" --standard --resume-update'
    ${EndIf}
    SetErrorLevel 2
    Abort
done:
    ${If} $ResumeSession == 1
    ${AndIf} $StageOnly == 0
        Exec '"$INSTDIR\app\SmartRemote.exe" --standard --resume-update'
    ${EndIf}
SectionEnd

!ifndef Patch
Section "Uninstall"
    SetRegView 64
    SetShellVarContext current
    StrCmp $INSTDIR "${Root}\app" +2
    Abort
    System::Call 'kernel32::OpenMutexW(i 0x100000,i0,w "Local\SmartRemote.Client.69D57CD1") p.r0'
    ${If} $0 != 0
        MessageBox MB_OK|MB_ICONSTOP "请先退出 Smart Remote，再卸载。" /SD IDOK
        Abort
    ${EndIf}
    SetOutPath "$TEMP"
    StrCpy $Clean "$INSTDIR"
    !include "${Cleanup}"
    Delete "$INSTDIR\SmartRemote.retired.exe"
    Delete "$INSTDIR\Uninstall.exe"
    Delete "$SMPROGRAMS\Smart Remote.lnk"
    Delete "$DESKTOP\Smart Remote.lnk"
    ; Leave an entry belonging to a different (e.g. portable) copy intact.
    ReadRegStr $0 HKCU "${RunKey}" "SmartRemote"
    ${If} $0 == '"$INSTDIR\SmartRemote.exe" --standard'
        DeleteRegValue HKCU "${RunKey}" "SmartRemote"
    ${EndIf}
    DeleteRegKey HKCU "${RegKey}"
    RMDir "$INSTDIR"
    RMDir "${Root}"
SectionEnd
!endif
