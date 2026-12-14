#include "quesail/script_document.hpp"
#include <QFile>
#include <QFileInfo>
#include <QDir>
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
        fail("无法读取 SQL 文件：" + file.errorString());
    const auto size = file.size();
    if (size > maxBytes)
        fail("SQL 文件超过 " + limitLabel(maxBytes));
    auto bytes = file.read(size + 1);
    if (!file.atEnd() && bytes.size() <= maxBytes)
        bytes += file.read(qint64(maxBytes) + 1 - bytes.size());
    if (file.error() != QFileDevice::NoError)
        fail(file.errorString());
    if (bytes.size() > maxBytes)
        fail("SQL 文件超过 " + limitLabel(maxBytes));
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
    if(path.trimmed().isEmpty() || text.contains(QChar::Null) || text.size()>maxBytes)fail("SQL 文件名或文本内容无效，文本上限为 "+limitLabel(maxBytes));
    ScriptDocument document=original;document.path=absolutePath(path);auto normalized=text;normalized.replace("\r\n","\n").replace('\r','\n');document.text=normalized;if(document.crlf)normalized.replace("\n","\r\n");
    QTextCodec::ConverterState state(QTextCodec::IgnoreHeader);auto* codec=QTextCodec::codecForName(codecName(document.encoding));auto bytes=codec->fromUnicode(normalized.constData(),normalized.size(),&state);if(state.invalidChars || bytes.size()>maxBytes)fail("SQL 文本无法编码或超过 "+limitLabel(maxBytes));
    if(document.encoding==ScriptEncoding::Utf8Bom)bytes.prepend(QByteArray::fromHex("efbbbf"));else if(document.encoding==ScriptEncoding::Utf16LE)bytes.prepend(QByteArray::fromHex("fffe"));else if(document.encoding==ScriptEncoding::Utf16BE)bytes.prepend(QByteArray::fromHex("feff"));
    if(bytes.size()>maxBytes)fail("SQL 文本超过 "+limitLabel(maxBytes));
    const bool exists=QFileInfo::exists(document.path);if(!allowChanged){if(original.path!=document.path){if(exists)throw ScriptConflict();}else if(!exists || original.fingerprint.isEmpty() || fileDigest(document.path,maxBytes)!=original.fingerprint)throw ScriptConflict();}
    QSaveFile file(document.path);if(!file.open(QIODevice::WriteOnly))fail("无法保存 SQL 文件："+file.errorString());if(!exists)file.setPermissions(QFileDevice::ReadOwner|QFileDevice::WriteOwner);if(file.write(bytes)!=bytes.size() || !file.commit())fail("SQL 保存失败："+file.errorString());document.byteSize=bytes.size();document.fingerprint=digest(bytes);return document;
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
}
