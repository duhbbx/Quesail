Unicode true
!include "MUI2.nsh"
!include "x64.nsh"
!include "WinVer.nsh"

Name "Quesail"
OutFile "${OUTPUT_FILE}"
InstallDir "$LOCALAPPDATA\Programs\Quesail"
InstallDirRegKey HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\Quesail" "InstallLocation"
RequestExecutionLevel user
ManifestSupportedOS all
SetCompressor /SOLID lzma
!define MUI_ICON "${ICON_FILE}"
!define MUI_UNICON "${ICON_FILE}"

!insertmacro MUI_PAGE_COMPONENTS
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"
!insertmacro MUI_LANGUAGE "SimpChinese"

!macro RegisterQuesailProgId PROGID LABEL
  WriteRegStr HKCU "Software\Classes\${PROGID}" "" "${LABEL}"
  WriteRegStr HKCU "Software\Classes\${PROGID}\DefaultIcon" "" "$INSTDIR\application\quesail.exe,0"
  WriteRegStr HKCU "Software\Classes\${PROGID}\shell\open\command" "" '"$INSTDIR\application\quesail.exe" "%1"'
!macroend

!macro RegisterQuesailExtensionDefault EXT PROGID
  WriteRegStr HKCU "Software\Classes\${EXT}" "" "${PROGID}"
  WriteRegStr HKCU "Software\Classes\${EXT}\OpenWithProgids" "${PROGID}" ""
  WriteRegStr HKCU "Software\Classes\Applications\quesail.exe\SupportedTypes" "${EXT}" ""
  WriteRegStr HKCU "Software\Quesail\Capabilities\FileAssociations" "${EXT}" "${PROGID}"
!macroend

!macro RegisterQuesailExtensionOpenWith EXT PROGID
  WriteRegStr HKCU "Software\Classes\${EXT}\OpenWithProgids" "${PROGID}" ""
  WriteRegStr HKCU "Software\Classes\Applications\quesail.exe\SupportedTypes" "${EXT}" ""
  WriteRegStr HKCU "Software\Quesail\Capabilities\FileAssociations" "${EXT}" "${PROGID}"
!macroend

!macro UnregisterQuesailExtension EXT PROGID
  DeleteRegValue HKCU "Software\Classes\${EXT}\OpenWithProgids" "${PROGID}"
  ReadRegStr $0 HKCU "Software\Classes\${EXT}" ""
  ${If} $0 == "${PROGID}"
    DeleteRegValue HKCU "Software\Classes\${EXT}" ""
  ${EndIf}
!macroend

Function .onInit
  ${IfNot} ${RunningX64}
    MessageBox MB_ICONSTOP "Quesail requires 64-bit Windows." /SD IDOK
    Abort
  ${EndIf}
!if "${WINDOWS_EDITION}" == "8"
  ${IfNot} ${AtLeastWin8}
!else if "${WINDOWS_EDITION}" == "10"
  ${IfNot} ${AtLeastBuild} 17763
!else if "${WINDOWS_EDITION}" == "11"
  ${IfNot} ${AtLeastWin11}
!else
  ${IfNot} ${AtLeastWin7}
!endif
    MessageBox MB_ICONSTOP "Use the Quesail package for this version of Windows." /SD IDOK
    Abort
  ${EndIf}
FunctionEnd

Section "Quesail" SecCore
  SectionIn RO
  SetShellVarContext current
  SetOutPath "$INSTDIR\application"
  File /r "${PAYLOAD_DIR}\*"
  WriteUninstaller "$INSTDIR\Uninstall.exe"
  CreateShortcut "$SMPROGRAMS\Quesail.lnk" "$INSTDIR\application\quesail.exe"
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\Quesail" "DisplayName" "Quesail"
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\Quesail" "DisplayVersion" "${APP_VERSION}"
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\Quesail" "DisplayIcon" "$INSTDIR\application\quesail.exe"
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\Quesail" "InstallLocation" "$INSTDIR"
  WriteRegStr HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\Quesail" "UninstallString" '$\"$INSTDIR\Uninstall.exe$\"'
  WriteRegStr HKCU "Software\Classes\Applications\quesail.exe" "FriendlyAppName" "Quesail"
  WriteRegStr HKCU "Software\Classes\Applications\quesail.exe\shell\open\command" "" '"$INSTDIR\application\quesail.exe" "%1"'
  WriteRegStr HKCU "Software\Quesail\Capabilities" "ApplicationName" "Quesail"
  WriteRegStr HKCU "Software\Quesail\Capabilities" "ApplicationDescription" "Quesail cross-platform database workbench"
  WriteRegStr HKCU "Software\RegisteredApplications" "Quesail" "Software\Quesail\Capabilities"
SectionEnd

SectionGroup /e "File Associations" SecFileAssocGroup

Section "SQL Scripts (.sql, .ddl, .dml)" SecAssocSql
  !insertmacro RegisterQuesailProgId "Quesail.SQL" "Quesail SQL Script"
  !insertmacro RegisterQuesailExtensionDefault ".sql" "Quesail.SQL"
  !insertmacro RegisterQuesailExtensionOpenWith ".ddl" "Quesail.SQL"
  !insertmacro RegisterQuesailExtensionOpenWith ".dml" "Quesail.SQL"
SectionEnd

Section "Quesail ER Models (.qmodel, .qer)" SecAssocModel
  !insertmacro RegisterQuesailProgId "Quesail.ERModel" "Quesail ER Model"
  !insertmacro RegisterQuesailExtensionDefault ".qmodel" "Quesail.ERModel"
  !insertmacro RegisterQuesailExtensionDefault ".qer" "Quesail.ERModel"
SectionEnd

Section "File Databases (.sqlite, .db, .duckdb, .accdb)" SecAssocDb
  !insertmacro RegisterQuesailProgId "Quesail.SQLite" "Quesail SQLite Database"
  !insertmacro RegisterQuesailProgId "Quesail.DuckDB" "Quesail DuckDB Database"
  !insertmacro RegisterQuesailProgId "Quesail.Access" "Quesail Access Database"
  !insertmacro RegisterQuesailExtensionDefault ".sqlite" "Quesail.SQLite"
  !insertmacro RegisterQuesailExtensionDefault ".sqlite3" "Quesail.SQLite"
  !insertmacro RegisterQuesailExtensionOpenWith ".db" "Quesail.SQLite"
  !insertmacro RegisterQuesailExtensionOpenWith ".db3" "Quesail.SQLite"
  !insertmacro RegisterQuesailExtensionOpenWith ".s3db" "Quesail.SQLite"
  !insertmacro RegisterQuesailExtensionOpenWith ".sl3" "Quesail.SQLite"
  !insertmacro RegisterQuesailExtensionDefault ".duckdb" "Quesail.DuckDB"
  !insertmacro RegisterQuesailExtensionOpenWith ".ddb" "Quesail.DuckDB"
  !insertmacro RegisterQuesailExtensionOpenWith ".mdb" "Quesail.Access"
  !insertmacro RegisterQuesailExtensionOpenWith ".accdb" "Quesail.Access"
SectionEnd

Section "CSV / Parquet Data Files (.csv, .tsv, .parquet, .ndjson)" SecAssocData
  !insertmacro RegisterQuesailProgId "Quesail.DataFile" "Quesail SQL Data File"
  !insertmacro RegisterQuesailExtensionOpenWith ".csv" "Quesail.DataFile"
  !insertmacro RegisterQuesailExtensionOpenWith ".tsv" "Quesail.DataFile"
  !insertmacro RegisterQuesailExtensionOpenWith ".parquet" "Quesail.DataFile"
  !insertmacro RegisterQuesailExtensionOpenWith ".ndjson" "Quesail.DataFile"
  !insertmacro RegisterQuesailExtensionOpenWith ".jsonl" "Quesail.DataFile"
SectionEnd

SectionGroupEnd

Section "-NotifyShell"
  System::Call 'Shell32::SHChangeNotify(i 0x8000000, i 0, i 0, i 0)'
SectionEnd

LangString DESC_SecCore ${LANG_ENGLISH} "Install Quesail desktop application, native drivers, and CLI tools."
LangString DESC_SecCore ${LANG_SIMPCHINESE} "安装 Quesail 桌面应用、原生数据库驱动与命令行工具。"
LangString DESC_SecAssocSql ${LANG_ENGLISH} "Associate .sql, .ddl, and .dml scripts with Quesail."
LangString DESC_SecAssocSql ${LANG_SIMPCHINESE} "关联 .sql、.ddl、.dml 脚本文件，双击直接在查询标签中打开。"
LangString DESC_SecAssocModel ${LANG_ENGLISH} "Associate .qmodel and .qer files to open Quesail ER models directly."
LangString DESC_SecAssocModel ${LANG_SIMPCHINESE} "关联 .qmodel、.qer 模型文件，直接打开 Quesail ER 数据模型。"
LangString DESC_SecAssocDb ${LANG_ENGLISH} "Associate .sqlite, .db, .duckdb, and Access files to auto-create connections and open a query tab."
LangString DESC_SecAssocDb ${LANG_SIMPCHINESE} "关联 SQLite、DuckDB 与 Access 文件库，自动创建连接并打开查询窗口。"
LangString DESC_SecAssocData ${LANG_ENGLISH} "Register Quesail in Open With for .csv, .tsv, .parquet, and .ndjson files for SQL querying."
LangString DESC_SecAssocData ${LANG_SIMPCHINESE} "为 .csv、.tsv、.parquet 和 .ndjson 注册打开方式，使用 SQL 查询本地数据文件。"

!insertmacro MUI_FUNCTION_DESCRIPTION_BEGIN
  !insertmacro MUI_DESCRIPTION_TEXT ${SecCore} $(DESC_SecCore)
  !insertmacro MUI_DESCRIPTION_TEXT ${SecAssocSql} $(DESC_SecAssocSql)
  !insertmacro MUI_DESCRIPTION_TEXT ${SecAssocModel} $(DESC_SecAssocModel)
  !insertmacro MUI_DESCRIPTION_TEXT ${SecAssocDb} $(DESC_SecAssocDb)
  !insertmacro MUI_DESCRIPTION_TEXT ${SecAssocData} $(DESC_SecAssocData)
!insertmacro MUI_FUNCTION_DESCRIPTION_END

Section "Uninstall"
  SetShellVarContext current
  Delete "$SMPROGRAMS\Quesail.lnk"
  DeleteRegKey HKCU "Software\Microsoft\Windows\CurrentVersion\Uninstall\Quesail"

  !insertmacro UnregisterQuesailExtension ".sql" "Quesail.SQL"
  !insertmacro UnregisterQuesailExtension ".ddl" "Quesail.SQL"
  !insertmacro UnregisterQuesailExtension ".dml" "Quesail.SQL"
  !insertmacro UnregisterQuesailExtension ".qmodel" "Quesail.ERModel"
  !insertmacro UnregisterQuesailExtension ".qer" "Quesail.ERModel"
  !insertmacro UnregisterQuesailExtension ".sqlite" "Quesail.SQLite"
  !insertmacro UnregisterQuesailExtension ".sqlite3" "Quesail.SQLite"
  !insertmacro UnregisterQuesailExtension ".db" "Quesail.SQLite"
  !insertmacro UnregisterQuesailExtension ".db3" "Quesail.SQLite"
  !insertmacro UnregisterQuesailExtension ".s3db" "Quesail.SQLite"
  !insertmacro UnregisterQuesailExtension ".sl3" "Quesail.SQLite"
  !insertmacro UnregisterQuesailExtension ".duckdb" "Quesail.DuckDB"
  !insertmacro UnregisterQuesailExtension ".ddb" "Quesail.DuckDB"
  !insertmacro UnregisterQuesailExtension ".mdb" "Quesail.Access"
  !insertmacro UnregisterQuesailExtension ".accdb" "Quesail.Access"
  !insertmacro UnregisterQuesailExtension ".csv" "Quesail.DataFile"
  !insertmacro UnregisterQuesailExtension ".tsv" "Quesail.DataFile"
  !insertmacro UnregisterQuesailExtension ".parquet" "Quesail.DataFile"
  !insertmacro UnregisterQuesailExtension ".ndjson" "Quesail.DataFile"
  !insertmacro UnregisterQuesailExtension ".jsonl" "Quesail.DataFile"

  DeleteRegKey HKCU "Software\Classes\Quesail.SQL"
  DeleteRegKey HKCU "Software\Classes\Quesail.ERModel"
  DeleteRegKey HKCU "Software\Classes\Quesail.SQLite"
  DeleteRegKey HKCU "Software\Classes\Quesail.DuckDB"
  DeleteRegKey HKCU "Software\Classes\Quesail.Access"
  DeleteRegKey HKCU "Software\Classes\Quesail.DataFile"
  DeleteRegKey HKCU "Software\Classes\Applications\quesail.exe"
  DeleteRegKey HKCU "Software\Quesail"
  DeleteRegValue HKCU "Software\RegisteredApplications" "Quesail"
  System::Call 'Shell32::SHChangeNotify(i 0x8000000, i 0, i 0, i 0)'

  RMDir /r "$INSTDIR\application"
  Delete "$INSTDIR\Uninstall.exe"
  RMDir "$INSTDIR"
SectionEnd
