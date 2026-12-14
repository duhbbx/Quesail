#include "quesail/script_document.hpp"
#include "quesail/i18n.hpp"
#include <QFile>
#include <QFileInfo>
#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QCryptographicHash>
#include <QTextCodec>
namespace quesail {
namespace {
QString limitLabel(int maxBytes){return QString::number(maxBytes / (1024 * 1024)) + " MiB";}
[[noreturn]] void fail(const QString& text){throw std::runtime_error(text.toStdString());}
QString absolutePath(const QString& path){QFileInfo info(path);if(info.exists())return info.canonicalFilePath();auto parent=QDir(info.absolutePath()).canonicalPath();return parent.isEmpty()?info.absoluteFilePath():QDir(parent).filePath(info.fileName());}
QByteArray contents(const QString &path, int maxBytes) {
    if (!QFileInfo(path).isFile())
        fail("SQL 路径不是普通文件");
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        fail(quesail::trText(QStringLiteral("无法读取 SQL 文件：%1")).arg(file.errorString()));
    const auto size = file.size();
    if (size > maxBytes)
        fail(quesail::trText(QStringLiteral("SQL 文件超过 %1")).arg(limitLabel(maxBytes)));
    auto bytes = file.read(size + 1);
    if (!file.atEnd() && bytes.size() <= maxBytes)
        bytes += file.read(qint64(maxBytes) + 1 - bytes.size());
    if (file.error() != QFileDevice::NoError)
        fail(file.errorString());
    if (bytes.size() > maxBytes)
        fail(quesail::trText(QStringLiteral("SQL 文件超过 %1")).arg(limitLabel(maxBytes)));
    return bytes;
}
QByteArray digest(const QByteArray& bytes){return QCryptographicHash::hash(bytes,QCryptographicHash::Sha256);}
QByteArray fileDigest(const QString &path, int maxBytes) {
    QFile file(path);
    if (!QFileInfo(file).isFile() || !file.open(QIODevice::ReadOnly) || file.size() > maxBytes)
        return {};
    QCryptographicHash hash(QCryptographicHash::Sha256);
    qint64 remaining = maxBytes;
    while (!file.atEnd()) {
        const auto chunk = file.read(qMin(remaining + 1, qint64(256 * 1024)));
        if (chunk.isEmpty() || chunk.size() > remaining)
            return {};
        remaining -= chunk.size();
        hash.addData(chunk);
    }
    return hash.result();
}
QByteArray codecName(ScriptEncoding encoding){
    if (encoding == ScriptEncoding::Utf16LE) return "UTF-16LE";
    if (encoding == ScriptEncoding::Utf16BE) return "UTF-16BE";
    if (encoding == ScriptEncoding::Gb18030) return "GB18030";
    return "UTF-8";
}
int encodingHeader(const QByteArray &bytes, ScriptEncoding &encoding) {
    if (bytes.startsWith(QByteArray("\xef\xbb\xbf", 3))) {
        encoding = ScriptEncoding::Utf8Bom;
        return 3;
    }
    if (bytes.startsWith(QByteArray("\xff\xfe", 2))) {
        encoding = ScriptEncoding::Utf16LE;
        return 2;
    }
    if (bytes.startsWith(QByteArray("\xfe\xff", 2))) {
        encoding = ScriptEncoding::Utf16BE;
        return 2;
    }
    return 0;
}

}
ScriptDocument readScriptDocument(const QString& path, int maxBytes, std::optional<ScriptEncoding> selected){
    ScriptDocument document;
    document.path = absolutePath(path);
    const auto bytes = contents(document.path, maxBytes);
    document.byteSize = bytes.size();
    document.fingerprint = digest(bytes);
    const int header = encodingHeader(bytes, document.encoding);
    if (!header && selected) document.encoding = *selected;
    QTextCodec::ConverterState state(QTextCodec::IgnoreHeader);
    auto* codec = QTextCodec::codecForName(codecName(document.encoding));
    if (!codec) fail("当前构建不支持所选 SQL 文件编码");
    auto text=codec->toUnicode(bytes.constData()+header,bytes.size()-header,&state);
    if(state.invalidChars || state.remainingChars || text.contains(QChar::Null))
        fail(selected ? "SQL 文件内容与所选编码不符" : "文件不是有效 UTF-8 / 带 BOM 的 UTF-16 SQL 文本，请先转换编码");
    for(int i=0;i<text.size();++i){if(text.at(i).isHighSurrogate()){if(i+1>=text.size() || !text.at(++i).isLowSurrogate())fail("UTF-16 文本包含不完整的字符，请先修复编码");}else if(text.at(i).isLowSurrogate())fail("UTF-16 文本包含不完整的字符，请先修复编码");}
    document.crlf=text.count("\r\n")>text.count('\n')/2;document.text=text.replace("\r\n","\n").replace('\r','\n');return document;
}
QString readScriptPrefix(const QString &path) {
    QFile file(path);
    if (!QFileInfo(file).isFile() || !file.open(QIODevice::ReadOnly))
        return {};
    const auto bytes = file.read(32 * 1024);
    ScriptEncoding encoding = ScriptEncoding::Utf8;
    const int header = encodingHeader(bytes, encoding);
    QTextCodec::ConverterState state(QTextCodec::IgnoreHeader);
    const auto *codec = QTextCodec::codecForName(codecName(encoding));
    auto prefix = codec->toUnicode(bytes.constData() + header, bytes.size() - header, &state);
    if (state.invalidChars || prefix.contains(QChar::Null))
        return {};
    if (!prefix.isEmpty() && prefix.at(prefix.size() - 1).isHighSurrogate())
        prefix.chop(1);
    return prefix.replace("\r\n", "\n").replace('\r', '\n');
}

ScriptDocument writeScriptDocument(const ScriptDocument& original,const QString& path,const QString& text,bool allowChanged, int maxBytes){
    if(path.trimmed().isEmpty() || text.contains(QChar::Null) || text.size()>maxBytes)fail(quesail::trText(QStringLiteral("SQL 文件名或文本内容无效，文本上限为 %1")).arg(limitLabel(maxBytes)));
    ScriptDocument document=original;document.path=absolutePath(path);auto normalized=text;normalized.replace("\r\n","\n").replace('\r','\n');document.text=normalized;if(document.crlf)normalized.replace("\n","\r\n");
    QTextCodec::ConverterState state(QTextCodec::IgnoreHeader);auto* codec=QTextCodec::codecForName(codecName(document.encoding));auto bytes=codec->fromUnicode(normalized.constData(),normalized.size(),&state);if(state.invalidChars || bytes.size()>maxBytes)fail(quesail::trText(QStringLiteral("SQL 文本无法编码或超过 %1")).arg(limitLabel(maxBytes)));
    if(document.encoding==ScriptEncoding::Utf8Bom)bytes.prepend(QByteArray::fromHex("efbbbf"));else if(document.encoding==ScriptEncoding::Utf16LE)bytes.prepend(QByteArray::fromHex("fffe"));else if(document.encoding==ScriptEncoding::Utf16BE)bytes.prepend(QByteArray::fromHex("feff"));
    if(bytes.size()>maxBytes)fail(quesail::trText(QStringLiteral("SQL 文本超过 %1")).arg(limitLabel(maxBytes)));
    const bool exists=QFileInfo::exists(document.path);if(!allowChanged){if(original.path!=document.path){if(exists)throw ScriptConflict();}else if(!exists || original.fingerprint.isEmpty() || fileDigest(document.path,maxBytes)!=original.fingerprint)throw ScriptConflict();}
    QSaveFile file(document.path);if(!file.open(QIODevice::WriteOnly))fail(quesail::trText(QStringLiteral("无法保存 SQL 文件：%1")).arg(file.errorString()));if(!exists)file.setPermissions(QFileDevice::ReadOwner|QFileDevice::WriteOwner);if(file.write(bytes)!=bytes.size() || !file.commit())fail(quesail::trText(QStringLiteral("SQL 保存失败：%1")).arg(file.errorString()));document.byteSize=bytes.size();document.fingerprint=digest(bytes);return document;
}

QString normalizeScriptBindingPath(const QString& path) {
    QString cleaned = path.trimmed();
    if (cleaned.isEmpty())
        return {};
    cleaned.replace(QLatin1Char('\\'), QLatin1Char('/'));
    cleaned = QDir::cleanPath(cleaned);
    while (cleaned.size() > 1 && cleaned.endsWith(QLatin1Char('/')))
        cleaned.chop(1);
    return cleaned;
}

std::optional<ScriptFolderBinding> resolveScriptFolderBinding(
    const QString& scriptOrFolderPath,
    const QVector<ScriptFolderBinding>& bindings) {
    const QString normTarget = normalizeScriptBindingPath(scriptOrFolderPath);
    if (normTarget.isEmpty())
        return std::nullopt;

    std::optional<ScriptFolderBinding> bestMatch;
    int bestLength = -1;
    for (const auto& raw : bindings) {
        const QString normFolder = normalizeScriptBindingPath(raw.folderPath);
        if (normFolder.isEmpty() || raw.profileId.trimmed().isEmpty())
            continue;
        bool matched = false;
        if (normTarget == normFolder) {
            matched = true;
        } else if (normFolder == QLatin1String("/")) {
            matched = normTarget.startsWith(QLatin1Char('/'));
        } else if (normTarget.startsWith(normFolder + QLatin1Char('/'))) {
            matched = true;
        }
        if (matched && normFolder.size() > bestLength) {
            bestLength = normFolder.size();
            ScriptFolderBinding normalized = raw;
            normalized.folderPath = normFolder;
            bestMatch = std::move(normalized);
        }
    }
    return bestMatch;
}

QJsonArray serializeScriptFolderBindings(const QVector<ScriptFolderBinding>& bindings) {
    QJsonArray out;
    for (const auto& b : bindings) {
        const QString normFolder = normalizeScriptBindingPath(b.folderPath);
        if (normFolder.isEmpty() || b.profileId.trimmed().isEmpty())
            continue;
        QJsonObject obj;
        obj.insert(QStringLiteral("folderPath"), normFolder);
        obj.insert(QStringLiteral("profileId"), b.profileId.trimmed());
        obj.insert(QStringLiteral("database"), b.database);
        obj.insert(QStringLiteral("schema"), b.schema);
        out.append(obj);
    }
    return out;
}

QVector<ScriptFolderBinding> parseScriptFolderBindings(const QJsonArray& array) {
    QVector<ScriptFolderBinding> out;
    out.reserve(array.size());
    for (const auto& val : array) {
        if (!val.isObject())
            continue;
        const QJsonObject obj = val.toObject();
        ScriptFolderBinding b;
        b.folderPath = normalizeScriptBindingPath(obj.value(QStringLiteral("folderPath")).toString());
        b.profileId = obj.value(QStringLiteral("profileId")).toString().trimmed();
        b.database = obj.value(QStringLiteral("database")).toString();
        b.schema = obj.value(QStringLiteral("schema")).toString();
        if (!b.folderPath.isEmpty() && !b.profileId.isEmpty())
            out.append(std::move(b));
    }
    return out;
}

QByteArray computeScriptContentHash(const QString& text) {
    return QCryptographicHash::hash(text.toUtf8(), QCryptographicHash::Sha256);
}

bool isScriptContentModified(const QByteArray& savedBaselineHash, const QString& currentText) {
    if (savedBaselineHash.isEmpty())
        return !currentText.isEmpty();
    return computeScriptContentHash(currentText) != savedBaselineHash;
}

QStringList updateRecentScriptFiles(const QStringList& existingPaths,
                                    const QString& openedPath,
                                    int maxEntries) {
    const int cap = qBound(1, maxEntries, 100);
    const QString normOpened = normalizeScriptBindingPath(openedPath);
    QStringList out;
    if (!normOpened.isEmpty())
        out.append(normOpened);
    QSet<QString> seen;
    if (!normOpened.isEmpty())
        seen.insert(normOpened.toCaseFolded());

    for (const QString& raw : existingPaths) {
        if (out.size() >= cap)
            break;
        const QString norm = normalizeScriptBindingPath(raw);
        if (norm.isEmpty())
            continue;
        const QString fold = norm.toCaseFolded();
        if (seen.contains(fold))
            continue;
        seen.insert(fold);
        out.append(norm);
    }
    return out;
}

QStringList filterRecentScriptFiles(const QStringList& paths, const QString& query) {
    const QString q = query.trimmed();
    if (q.isEmpty())
        return paths;
    QStringList nameHits;
    QStringList pathHits;
    for (const QString& p : paths) {
        const QString base = QFileInfo(p).fileName();
        if (base.contains(q, Qt::CaseInsensitive))
            nameHits.append(p);
        else if (p.contains(q, Qt::CaseInsensitive))
            pathHits.append(p);
    }
    nameHits.append(pathHits);
    return nameHits;
}

ExternalReloadAction decideExternalScriptReload(bool autoReloadEnabled,
                                                bool hasUnsavedLocalEdits,
                                                const QByteArray& loadedFingerprint,
                                                const QByteArray& diskFingerprint,
                                                bool fileExistsOnDisk) {
    if (!fileExistsOnDisk)
        return ExternalReloadAction::FileRemoved;
    if (loadedFingerprint == diskFingerprint)
        return ExternalReloadAction::NoChange;
    if (hasUnsavedLocalEdits)
        return ExternalReloadAction::PromptConflict;
    return autoReloadEnabled ? ExternalReloadAction::AutoReload : ExternalReloadAction::PromptConflict;
}

namespace {

QString sanitizeQueryDirSegment(QString segment, const QString& fallback) {
    segment = segment.trimmed();
    segment.replace(QStringLiteral(".."), QStringLiteral("_"));
    QString out;
    out.reserve(segment.size());
    for (const QChar ch : segment) {
        if (ch == QLatin1Char('/') || ch == QLatin1Char('\\') || ch == QLatin1Char(':') ||
            ch == QLatin1Char('*') || ch == QLatin1Char('?') || ch == QLatin1Char('"') ||
            ch == QLatin1Char('<') || ch == QLatin1Char('>') || ch == QLatin1Char('|') ||
            ch.unicode() < 0x20) {
            out.append(QLatin1Char('_'));
        } else {
            out.append(ch);
        }
    }
    out = out.trimmed();
    if (out.isEmpty() || out == QLatin1String(".") || out == QLatin1String("_"))
        return fallback;
    return out;
}

} // namespace

QString buildDatabaseQueryDirectoryPath(const QString& baseQueriesDir,
                                        const QString& profileId,
                                        const QString& databaseName) {
    const QString base = baseQueriesDir.trimmed();
    const QString prof = profileId.trimmed();
    if (base.isEmpty() || prof.isEmpty())
        return {};
    const QString safeProf = sanitizeQueryDirSegment(prof, QStringLiteral("connection"));
    const QString safeDb = databaseName.trimmed().isEmpty()
        ? QStringLiteral("_default")
        : sanitizeQueryDirSegment(databaseName, QStringLiteral("_default"));
    return QDir::cleanPath(QDir(base).filePath(safeProf + QLatin1Char('/') + safeDb));
}

QVector<ScopedQueryFileEntry> searchScopedQueryFiles(
    const QVector<ScopedQueryFileEntry>& entries,
    const QString& profileId,
    const QString& database,
    const QString& keyword) {
    const QString targetProf = profileId.trimmed();
    const QString targetDb = database.trimmed();
    const QString kw = keyword.trimmed();

    QVector<ScopedQueryFileEntry> out;
    for (const ScopedQueryFileEntry& entry : entries) {
        if (!targetProf.isEmpty() && entry.profileId.trimmed() != targetProf)
            continue;
        if (!targetDb.isEmpty() && entry.database.trimmed().compare(targetDb, Qt::CaseInsensitive) != 0)
            continue;
        if (!kw.isEmpty()) {
            const QString fileName = QFileInfo(entry.filePath).fileName();
            bool matched = fileName.contains(kw, Qt::CaseInsensitive) ||
                           entry.filePath.contains(kw, Qt::CaseInsensitive);
            if (!matched) {
                for (const QString& tag : entry.tags) {
                    if (tag.contains(kw, Qt::CaseInsensitive)) {
                        matched = true;
                        break;
                    }
                }
            }
            if (!matched)
                continue;
        }
        out.append(entry);
    }
    return out;
}

ResolvedScriptContext resolveOpenedScriptContext(
    const QString& scriptFilePath,
    const QVector<ScriptFolderBinding>& bindings,
    const ScriptContextTarget& activeContext,
    const QStringList& availableProfileIds) {
    auto isAvailable = [&](const QString& rawId) -> bool {
        const QString id = rawId.trimmed();
        if (id.isEmpty())
            return false;
        return availableProfileIds.isEmpty() || availableProfileIds.contains(id);
    };

    const QString activeProfile = activeContext.profileId.trimmed();
    const QString activeDb = activeContext.database.trimmed();
    const QString activeSchema = activeContext.schema.trimmed();

    const std::optional<ScriptFolderBinding> binding = resolveScriptFolderBinding(scriptFilePath, bindings);
    if (binding.has_value() && isAvailable(binding->profileId)) {
        ResolvedScriptContext out;
        out.source = ScriptContextSource::FolderBinding;
        out.target.profileId = binding->profileId.trimmed();
        out.target.database = binding->database.trimmed();
        out.target.schema = binding->schema.trimmed();

        const bool sameProfile = (out.target.profileId == activeProfile);
        const bool compatibleDb =
            out.target.database.isEmpty() ||
            activeDb.isEmpty() ||
            out.target.database.compare(activeDb, Qt::CaseInsensitive) == 0;
        if (out.target.schema.isEmpty() && sameProfile && compatibleDb && !activeSchema.isEmpty()) {
            out.target.schema = activeSchema;
            out.preservedActiveSchema = true;
        }
        return out;
    }

    if (isAvailable(activeProfile)) {
        ResolvedScriptContext out;
        out.source = ScriptContextSource::ActiveContext;
        out.target.profileId = activeProfile;
        out.target.database = activeDb;
        out.target.schema = activeSchema;
        out.preservedActiveSchema = !activeSchema.isEmpty();
        return out;
    }

    return {};
}

namespace {
QString recoveryDraftFilePath(const QString& recoveryDir, const QString& tabId) {
    const QString dir = recoveryDir.trimmed();
    const QString rawId = tabId.trimmed();
    if (dir.isEmpty() || rawId.isEmpty())
        return {};
    const QString hash = QString::fromLatin1(
        QCryptographicHash::hash(rawId.toUtf8(), QCryptographicHash::Sha256).toHex().left(24));
    return QDir(dir).filePath(QStringLiteral("draft-%1.json").arg(hash));
}
} // namespace

bool savePreExecutionRecoveryDraft(const QString& recoveryDir,
                                   const PreExecutionRecoveryDraft& draft,
                                   int maxSqlBytes,
                                   QString* error) {
    const QString path = recoveryDraftFilePath(recoveryDir, draft.tabId);
    if (path.isEmpty()) {
        if (error) *error = QStringLiteral("恢复目录或标签页标识不能为空。");
        return false;
    }
    const int cap = qBound(1024, maxSqlBytes, 32 * 1024 * 1024);
    if (draft.sql.toUtf8().size() > cap) {
        if (error) *error = quesail::trText(QStringLiteral("待恢复 SQL 体积超过上限（%1 字节）。")).arg(cap);
        return false;
    }
    QDir().mkpath(QFileInfo(path).absolutePath());
    QJsonObject obj{
        {QStringLiteral("version"), 1},
        {QStringLiteral("tabId"), draft.tabId.trimmed()},
        {QStringLiteral("profileId"), draft.profileId.trimmed()},
        {QStringLiteral("database"), draft.database.trimmed()},
        {QStringLiteral("schema"), draft.schema.trimmed()},
        {QStringLiteral("sql"), draft.sql},
        {QStringLiteral("savedAtEpochMs"), draft.savedAtEpochMs},
    };
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error) *error = file.errorString();
        return false;
    }
    const QByteArray payload = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    if (file.write(payload) != payload.size() || !file.commit()) {
        if (error) *error = file.errorString();
        return false;
    }
    return true;
}

std::optional<PreExecutionRecoveryDraft> loadPreExecutionRecoveryDraft(const QString& recoveryDir,
                                                                       const QString& tabId) {
    const QString path = recoveryDraftFilePath(recoveryDir, tabId);
    if (path.isEmpty())
        return std::nullopt;
    QFile file(path);
    if (!file.exists() || !file.open(QIODevice::ReadOnly))
        return std::nullopt;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    if (!doc.isObject())
        return std::nullopt;
    const QJsonObject obj = doc.object();
    if (obj.value(QStringLiteral("version")).toInt() != 1)
        return std::nullopt;
    PreExecutionRecoveryDraft out;
    out.tabId = obj.value(QStringLiteral("tabId")).toString();
    out.profileId = obj.value(QStringLiteral("profileId")).toString();
    out.database = obj.value(QStringLiteral("database")).toString();
    out.schema = obj.value(QStringLiteral("schema")).toString();
    out.sql = obj.value(QStringLiteral("sql")).toString();
    out.savedAtEpochMs = static_cast<qint64>(obj.value(QStringLiteral("savedAtEpochMs")).toDouble(0));
    if (out.tabId.isEmpty())
        return std::nullopt;
    return out;
}

bool clearPreExecutionRecoveryDraft(const QString& recoveryDir, const QString& tabId) {
    const QString path = recoveryDraftFilePath(recoveryDir, tabId);
    if (path.isEmpty() || !QFileInfo::exists(path))
        return false;
    return QFile::remove(path);
}

QString formatScriptPickerEntryLabel(const QString& scriptFileName,
                                     const QString& connectionName,
                                     const QString& databaseName,
                                     const QString& schemaName) {
    const QString file = scriptFileName.trimmed();
    const QString conn = connectionName.trimmed();
    const QString db = databaseName.trimmed();
    const QString sch = schemaName.trimmed();

    QString ns;
    if (!db.isEmpty() && !sch.isEmpty())
        ns = QStringLiteral("%1.%2").arg(db, sch);
    else if (!db.isEmpty())
        ns = db;
    else if (!sch.isEmpty())
        ns = sch;

    QStringList scopeParts;
    if (!conn.isEmpty())
        scopeParts << conn;
    if (!ns.isEmpty())
        scopeParts << ns;

    if (scopeParts.isEmpty())
        return quesail::trText(QStringLiteral("%1  [未绑定连接]")).arg(file);
    return QStringLiteral("%1  [%2]").arg(file, scopeParts.join(QStringLiteral(" / ")));
}

QString decodeSavedSqlScriptSafely(const QByteArray& fileBytes, bool* strippedBom) {
    if (strippedBom)
        *strippedBom = false;
    if (fileBytes.isEmpty())
        return {};
    QString text;
    if (fileBytes.startsWith("\xEF\xBB\xBF")) {
        if (strippedBom) *strippedBom = true;
        text = QString::fromUtf8(fileBytes.mid(3));
    } else if (fileBytes.size() >= 2 &&
               static_cast<unsigned char>(fileBytes.at(0)) == 0xFF &&
               static_cast<unsigned char>(fileBytes.at(1)) == 0xFE) {
        if (strippedBom) *strippedBom = true;
        const int chars = (fileBytes.size() - 2) / 2;
        text.reserve(chars);
        for (int i = 2; i + 1 < fileBytes.size(); i += 2) {
            const ushort u = static_cast<unsigned char>(fileBytes.at(i)) |
                             (static_cast<unsigned char>(fileBytes.at(i + 1)) << 8);
            text.append(QChar(u));
        }
    } else if (fileBytes.size() >= 2 &&
               static_cast<unsigned char>(fileBytes.at(0)) == 0xFE &&
               static_cast<unsigned char>(fileBytes.at(1)) == 0xFF) {
        if (strippedBom) *strippedBom = true;
        const int chars = (fileBytes.size() - 2) / 2;
        text.reserve(chars);
        for (int i = 2; i + 1 < fileBytes.size(); i += 2) {
            const ushort u = (static_cast<unsigned char>(fileBytes.at(i)) << 8) |
                             static_cast<unsigned char>(fileBytes.at(i + 1));
            text.append(QChar(u));
        }
    } else {
        text = QString::fromUtf8(fileBytes);
    }
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    text.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    return text;
}

bool requiresSavePromptOnClose(bool isDirty, const QString& content, bool hasUnsavedDraft) {
    if (isDirty)
        return true;
    return hasUnsavedDraft && !content.trimmed().isEmpty();
}

bool validateSavedScriptFileReference(const QString& scriptFilePath, QString* diagnosticOut) {
    const QString p = scriptFilePath.trimmed();
    if (p.isEmpty() || !QFileInfo::exists(p)) {
        if (diagnosticOut)
            *diagnosticOut = quesail::trText(QStringLiteral("关联脚本文件已移动或不存在：%1")).arg(p);
        return false;
    }
    return true;
}
}
