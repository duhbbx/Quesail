#include "quesail/file_open_routing.hpp"
#include "quesail/brand_compatibility.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QUrl>

#ifdef Q_OS_MACOS
#include <CoreFoundation/CoreFoundation.h>
#endif

namespace quesail {
namespace {

constexpr qint64 kMaxErInspectBytes = 64LL * 1024 * 1024;

bool hasDedicatedErExtension(const QString &lowerPath) {
    return lowerPath.endsWith(QLatin1String(".qmodel")) ||
           lowerPath.endsWith(QLatin1String(".qer")) ||
           lowerPath.endsWith(QLatin1String(".naver.json"));
}

bool isSqlScriptSuffix(const QString &suffix) {
    return suffix == QLatin1String("sql") ||
           suffix == QLatin1String("ddl") ||
           suffix == QLatin1String("dml") ||
           suffix == QLatin1String("prc") ||
           suffix == QLatin1String("fnc") ||
           suffix == QLatin1String("trg") ||
           suffix == QLatin1String("pks") ||
           suffix == QLatin1String("pkb");
}

bool hasH2MvStoreMagicHeader(const QString &path) {
    QFileInfo info(path);
    if (!info.exists() || !info.isFile())
        return false;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return false;
    const QByteArray head = file.read(16);
    return head.startsWith(QByteArrayLiteral("H:2,"));
}

bool isH2DatabaseFilePath(const QString &path) {
    return QFileInfo(path).fileName().endsWith(QLatin1String(".mv.db"), Qt::CaseInsensitive) ||
           hasH2MvStoreMagicHeader(path);
}

bool hasFirebirdOdsHeader(const QString &path) {
    QFileInfo info(path);
    if (!info.exists() || !info.isFile() || info.size() < 24)
        return false;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return false;
    const QByteArray head = file.read(24);
    if (head.size() < 20 || static_cast<unsigned char>(head.at(0)) != 0x01)
        return false;
    const quint16 pageSize = static_cast<unsigned char>(head.at(16)) |
                             (static_cast<unsigned char>(head.at(17)) << 8);
    const quint16 odsMajor = (static_cast<unsigned char>(head.at(18)) |
                              (static_cast<unsigned char>(head.at(19)) << 8)) & 0x7FFFu;
    return (pageSize == 1024 || pageSize == 2048 || pageSize == 4096 ||
            pageSize == 8192 || pageSize == 16384 || pageSize == 32768) &&
           odsMajor >= 10 && odsMajor <= 30;
}

bool isFirebirdDatabaseFilePath(const QString &path) {
    const QString ext = QFileInfo(path).suffix().toLower();
    return ext == QLatin1String("fdb") || ext == QLatin1String("gdb");
}

bool hasAccessMagicHeader(const QString &path) {
    QFileInfo info(path);
    if (!info.exists() || !info.isFile())
        return false;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return false;
    const QByteArray head = file.read(32);
    if (head.size() < 20)
        return false;
    const QByteArray marker = head.mid(4, 15);
    return marker == QByteArrayLiteral("Standard Jet DB") ||
           marker == QByteArrayLiteral("Standard ACE DB");
}

QString normalizeOpenPath(const QString &filePath) {
    const QString trimmed = filePath.trimmed();
    if (trimmed.isEmpty() || trimmed.contains(QChar::Null))
        return {};
    const QFileInfo info(trimmed);
    const QString abs = info.absoluteFilePath();
    return abs.isEmpty() ? QDir::cleanPath(trimmed) : QDir::cleanPath(abs);
}

bool containsNameCaseInsensitive(const QStringList &existingNames, const QString &candidate) {
    for (const QString &name : existingNames) {
        if (name.compare(candidate, Qt::CaseInsensitive) == 0)
            return true;
    }
    return false;
}

} // namespace

bool isQuesailErModelFile(const QString &filePath) {
    const QString normalized = normalizeOpenPath(filePath);
    if (normalized.isEmpty())
        return false;
    const QString lower = normalized.toLower();
    if (hasDedicatedErExtension(lower))
        return true;

    const QFileInfo info(normalized);
    if (!info.exists() || !info.isFile() || info.size() <= 0 || info.size() > kMaxErInspectBytes)
        return false;

    QFile file(normalized);
    if (!file.open(QIODevice::ReadOnly))
        return false;
    QJsonParseError error{};
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &error);
    if (error.error != QJsonParseError::NoError || !doc.isObject())
        return false;
    const QJsonObject obj = doc.object();
    return acceptsProductFormat(obj.value(QStringLiteral("format")).toString(), QStringLiteral("er")) &&
           obj.value(QStringLiteral("version")).toInt() == 1 &&
           obj.value(QStringLiteral("objects")).isArray();
}

DatabaseKind detectFileDatabaseKindForOpen(const QString &filePath) {
    const QString normalized = normalizeOpenPath(filePath);
    if (normalized.isEmpty())
        return DatabaseKind::Unknown;

    if (isH2DatabaseFilePath(normalized))
        return DatabaseKind::H2;

    if (isFirebirdDatabaseFilePath(normalized))
        return DatabaseKind::Firebird;

    const DatabaseKind detected = detectLocalDatabaseFileKind(normalized);
    if (detected != DatabaseKind::Unknown)
        return detected;

    if (hasAccessMagicHeader(normalized))
        return DatabaseKind::Access;

    const QString ext = QFileInfo(normalized).suffix().toLower();
    if (ext == QLatin1String("db3") || ext == QLatin1String("s3db") || ext == QLatin1String("sl3"))
        return DatabaseKind::SQLite;
    if (ext == QLatin1String("ddb"))
        return DatabaseKind::DuckDb;
    if (ext == QLatin1String("mdb") || ext == QLatin1String("accdb"))
        return DatabaseKind::Access;
    if (ext.isEmpty() && hasFirebirdOdsHeader(normalized))
        return DatabaseKind::Firebird;
    return DatabaseKind::Unknown;
}

OpenFileRoute classifyOpenFilePath(const QString &filePath) {
    OpenFileRoute route;
    route.normalizedPath = normalizeOpenPath(filePath);
    if (route.normalizedPath.isEmpty())
        return route;

    const QString lower = route.normalizedPath.toLower();
    const QString ext = QFileInfo(route.normalizedPath).suffix().toLower();

    if (isSqlScriptSuffix(ext)) {
        route.action = OpenFileAction::SqlScript;
        return route;
    }

    if (hasDedicatedErExtension(lower)) {
        route.action = OpenFileAction::ErModel;
        return route;
    }

    const DatabaseKind dbKind = detectFileDatabaseKindForOpen(route.normalizedPath);
    if (dbKind != DatabaseKind::Unknown) {
        route.action = OpenFileAction::FileDatabase;
        route.databaseKind = dbKind;
        return route;
    }

    if (ext == QLatin1String("json")) {
        if (isQuesailErModelFile(route.normalizedPath)) {
            route.action = OpenFileAction::ErModel;
            return route;
        }
        route.action = OpenFileAction::TabularSqlFile;
        route.tabularFormat = LocalFileFormat::Json;
        return route;
    }

    if (ext == QLatin1String("csv") || ext == QLatin1String("tsv") ||
        ext == QLatin1String("parquet") || ext == QLatin1String("ndjson") ||
        ext == QLatin1String("jsonl") || ext == QLatin1String("xlsx")) {
        route.action = OpenFileAction::TabularSqlFile;
        route.tabularFormat = detectLocalFileFormat(route.normalizedPath);
        return route;
    }

    if (ext.isEmpty()) {
        const LocalFileFormat sniffed = detectLocalFileFormat(route.normalizedPath);
        if (sniffed != LocalFileFormat::Auto) {
            route.action = OpenFileAction::TabularSqlFile;
            route.tabularFormat = sniffed;
            return route;
        }
    }

    return route;
}

QString resolveDroppedLocalFileUrl(const QUrl &url) {
    if (!url.isLocalFile())
        return {};
    QString path = url.toLocalFile();
#ifdef Q_OS_MACOS
    if (path.startsWith(QLatin1String("/.file/id="))) {
        const QString encoded = url.toString(QUrl::FullyEncoded);
        CFStringRef cfUrlStr = encoded.toCFString();
        if (cfUrlStr) {
            CFURLRef refUrl = CFURLCreateWithString(kCFAllocatorDefault, cfUrlStr, nullptr);
            CFRelease(cfUrlStr);
            if (refUrl) {
                CFURLRef filePathUrl = CFURLCreateFilePathURL(kCFAllocatorDefault, refUrl, nullptr);
                CFRelease(refUrl);
                if (filePathUrl) {
                    CFStringRef cfPosix = CFURLCopyFileSystemPath(filePathUrl, kCFURLPOSIXPathStyle);
                    CFRelease(filePathUrl);
                    if (cfPosix) {
                        const QString resolved = QString::fromCFString(cfPosix);
                        CFRelease(cfPosix);
                        if (!resolved.isEmpty())
                            path = resolved;
                    }
                }
            }
        }
    }
#endif
    return path.isEmpty() ? QString{} : QDir::cleanPath(path);
}

QString suggestFileDatabaseConnectionName(const QString &filePath,
                                          const QStringList &existingNames) {
    const QFileInfo info(filePath.trimmed());
    QString base;
    const QString fileName = info.fileName();
    if (fileName.endsWith(QLatin1String(".mv.db"), Qt::CaseInsensitive) && fileName.size() > 6) {
        base = fileName.left(fileName.size() - 6).trimmed();
    } else {
        base = info.completeBaseName().trimmed();
    }
    if (base.isEmpty())
        base = fileName.trimmed();
    if (base.isEmpty())
        base = QStringLiteral("Database");

    if (!containsNameCaseInsensitive(existingNames, base))
        return base;

    const QString parentName = info.dir().dirName().trimmed();
    if (!parentName.isEmpty()) {
        const QString withParent = QStringLiteral("%1 (%2)").arg(base, parentName);
        if (!containsNameCaseInsensitive(existingNames, withParent))
            return withParent;
    }

    for (int index = 2; index < 10000; ++index) {
        const QString numbered = QStringLiteral("%1 (%2)").arg(base).arg(index);
        if (!containsNameCaseInsensitive(existingNames, numbered))
            return numbered;
    }
    return base;
}

} // namespace quesail
