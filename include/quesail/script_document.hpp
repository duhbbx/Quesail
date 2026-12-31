// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include <QJsonArray>
#include <QString>
#include <QStringList>
#include <QByteArray>
#include <QVector>
#include <optional>
#include <stdexcept>
namespace quesail {
inline constexpr int defaultScriptBytes = 4 * 1024 * 1024;
inline constexpr int editableScriptBytes = 128 * 1024 * 1024;

enum class ScriptEncoding { Utf8,Utf8Bom,Utf16LE,Utf16BE,Gb18030 };
struct ScriptDocument {
    QString path,text;
    QByteArray fingerprint;
    ScriptEncoding encoding=ScriptEncoding::Utf8;
    bool crlf=false;
    qint64 byteSize = 0;
};
class ScriptConflict final:public std::runtime_error {
public:ScriptConflict():std::runtime_error("磁盘上的 SQL 文件已被修改或删除"){}
};
ScriptDocument readScriptDocument(const QString& path, int maxBytes = defaultScriptBytes,
                                  std::optional<ScriptEncoding> encoding = {});
// A short, non-editable prefix for the editor while the full file is loading.
QString readScriptPrefix(const QString &path);
// Atomic save; existing associated files require their original fingerprint.
// allowChanged is used only after a user chooses overwrite / Save As.
ScriptDocument writeScriptDocument(const ScriptDocument&,const QString& path,const QString& text,bool allowChanged=false, int maxBytes = defaultScriptBytes);

struct ScriptFolderBinding {
    QString folderPath;
    QString profileId;
    QString database;
    QString schema;
    bool operator==(const ScriptFolderBinding& other) const {
        return folderPath == other.folderPath && profileId == other.profileId &&
               database == other.database && schema == other.schema;
    }
    bool operator!=(const ScriptFolderBinding& other) const { return !(*this == other); }
};
QString normalizeScriptBindingPath(const QString& path);
std::optional<ScriptFolderBinding> resolveScriptFolderBinding(
    const QString& scriptOrFolderPath,
    const QVector<ScriptFolderBinding>& bindings);
QJsonArray serializeScriptFolderBindings(const QVector<ScriptFolderBinding>& bindings);
QVector<ScriptFolderBinding> parseScriptFolderBindings(const QJsonArray& array);
QByteArray computeScriptContentHash(const QString& text);
bool isScriptContentModified(const QByteArray& savedBaselineHash, const QString& currentText);
QStringList updateRecentScriptFiles(const QStringList& existingPaths,
                                    const QString& openedPath,
                                    int maxEntries = 20);
QStringList filterRecentScriptFiles(const QStringList& paths, const QString& query);

enum class ExternalReloadAction {
    NoChange,
    AutoReload,
    PromptConflict,
    FileRemoved
};
ExternalReloadAction decideExternalScriptReload(bool autoReloadEnabled,
                                                bool hasUnsavedLocalEdits,
                                                const QByteArray& loadedFingerprint,
                                                const QByteArray& diskFingerprint,
                                                bool fileExistsOnDisk = true);
QString buildDatabaseQueryDirectoryPath(const QString& baseQueriesDir,
                                        const QString& profileId,
                                        const QString& databaseName);
struct ScopedQueryFileEntry {
    QString filePath;
    QString profileId;
    QString database;
    QStringList tags;
};
QVector<ScopedQueryFileEntry> searchScopedQueryFiles(
    const QVector<ScopedQueryFileEntry>& entries,
    const QString& profileId,
    const QString& database,
    const QString& keyword = {});

struct ScriptContextTarget {
    QString profileId;
    QString database;
    QString schema;
    bool isEmpty() const { return profileId.trimmed().isEmpty(); }
};
enum class ScriptContextSource { FolderBinding, ActiveContext, Unbound };
struct ResolvedScriptContext {
    ScriptContextTarget target;
    ScriptContextSource source = ScriptContextSource::Unbound;
    bool preservedActiveSchema = false;
};
ResolvedScriptContext resolveOpenedScriptContext(
    const QString& scriptFilePath,
    const QVector<ScriptFolderBinding>& bindings,
    const ScriptContextTarget& activeContext,
    const QStringList& availableProfileIds = {});

struct PreExecutionRecoveryDraft {
    QString tabId;
    QString profileId;
    QString database;
    QString schema;
    QString sql;
    qint64 savedAtEpochMs = 0;
};
bool savePreExecutionRecoveryDraft(const QString& recoveryDir,
                                   const PreExecutionRecoveryDraft& draft,
                                   int maxSqlBytes = 4 * 1024 * 1024,
                                   QString* error = nullptr);
std::optional<PreExecutionRecoveryDraft> loadPreExecutionRecoveryDraft(const QString& recoveryDir,
                                                                       const QString& tabId);
bool clearPreExecutionRecoveryDraft(const QString& recoveryDir, const QString& tabId);
QString formatScriptPickerEntryLabel(const QString& scriptFileName,
                                     const QString& connectionName,
                                     const QString& databaseName,
                                     const QString& schemaName = {});
QString decodeSavedSqlScriptSafely(const QByteArray& fileBytes, bool* strippedBom = nullptr);
bool requiresSavePromptOnClose(bool isDirty, const QString& content, bool hasUnsavedDraft);
bool validateSavedScriptFileReference(const QString& scriptFilePath, QString* diagnosticOut = nullptr);
}
