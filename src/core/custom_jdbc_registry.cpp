#include "quesail/custom_jdbc_registry.hpp"
#include "quesail/database.hpp"
#include "quesail/driver_packages.hpp"
#include "quesail/i18n.hpp"
#include "quesail/types.hpp"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QUrl>
#include <tuple>

namespace quesail {
namespace {

constexpr qint64 kMaxRegistryBytes = 16 * 1024 * 1024;
constexpr qint64 kMaxBundleManifestBytes = 4 * 1024 * 1024;
constexpr qint64 kMaxSingleJarBytes = 512LL * 1024 * 1024;
constexpr qint64 kHashChunkBytes = 64 * 1024;
constexpr int kRegistryFormatVersion = 1;

bool isHexChar(QChar ch) {
    const ushort c = ch.unicode();
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

bool isValidSha256Hex(const QString &hex) {
    if (hex.size() != 64)
        return false;
    for (const QChar ch : hex) {
        if (!isHexChar(ch))
            return false;
    }
    return true;
}

bool containsPathTraversal(const QString &rawPath) {
    if (rawPath.contains(QChar::Null))
        return true;
    QString normalized = rawPath;
    normalized.replace(QLatin1Char('\\'), QLatin1Char('/'));
    const QStringList segments = normalized.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    for (const QString &seg : segments) {
        if (seg == QLatin1String(".."))
            return true;
    }
    return false;
}

bool sanitizeBundleRelativePath(const QString &rawRelPath, QString &cleanRelOut, QString *error) {
    QString rel = rawRelPath.trimmed();
    if (rel.isEmpty()) {
        if (error)
            *error = quesail::trText(QStringLiteral("清单条目缺少 relativePath 路径"));
        return false;
    }
    if (rel.contains(QChar::Null)) {
        if (error)
            *error = quesail::trText(QStringLiteral("清单路径包含非法空字符"));
        return false;
    }
    rel.replace(QLatin1Char('\\'), QLatin1Char('/'));
    if (QDir::isAbsolutePath(rel) || rel.startsWith(QLatin1Char('/')) ||
        (rel.size() >= 2 && rel.at(1) == QLatin1Char(':') && rel.at(0).isLetter())) {
        if (error)
            *error = quesail::trText(QStringLiteral("清单路径必须为包内相对路径：%1")).arg(rawRelPath);
        return false;
    }
    const QStringList rawParts = rel.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    QStringList cleanParts;
    cleanParts.reserve(rawParts.size());
    for (const QString &part : rawParts) {
        if (part == QLatin1String("..")) {
            if (error)
                *error = quesail::trText(QStringLiteral("清单路径包含非法目录穿越 (..)：%1")).arg(rawRelPath);
            return false;
        }
        if (part == QLatin1String("."))
            continue;
        cleanParts.append(part);
    }
    if (cleanParts.isEmpty()) {
        if (error)
            *error = quesail::trText(QStringLiteral("清单相对路径无效：%1")).arg(rawRelPath);
        return false;
    }
    cleanRelOut = cleanParts.join(QLatin1Char('/'));
    return true;
}

bool isLoopbackHost(const QString &host) {
    QString h = host.trimmed().toLower();
    if (h.startsWith(QLatin1Char('[')) && h.endsWith(QLatin1Char(']')) && h.size() >= 2)
        h = h.mid(1, h.size() - 2);
    return h == QLatin1String("localhost") || h == QLatin1String("127.0.0.1") || h == QLatin1String("::1");
}

bool validateSingleMirrorUrl(const QString &rawUrl, const QString &label, QString *error) {
    const QString trimmed = rawUrl.trimmed();
    if (trimmed.isEmpty())
        return true;
    const QUrl url(trimmed, QUrl::StrictMode);
    if (!url.isValid() || url.host().trimmed().isEmpty()) {
        if (error)
            *error = quesail::trText(QStringLiteral("%1 地址无效，请填写完整的 URL。")).arg(label);
        return false;
    }
    if (!url.userInfo().isEmpty() || url.hasQuery() || url.hasFragment()) {
        if (error)
            *error = quesail::trText(QStringLiteral("%1 不能包含账号凭据、查询参数或锚点。")).arg(label);
        return false;
    }
    const QString scheme = url.scheme().toLower();
    if (scheme == QLatin1String("https"))
        return true;
    if (scheme == QLatin1String("http") && isLoopbackHost(url.host()))
        return true;
    if (error)
        *error = quesail::trText(QStringLiteral("%1 必须使用 HTTPS 协议（仅 localhost / 127.0.0.1 / [::1] 允许 HTTP）。")).arg(label);
    return false;
}

QString joinUrlBaseAndSuffix(const QString &baseUrl, const QString &suffix) {
    QString base = baseUrl.trimmed();
    while (base.endsWith(QLatin1Char('/')))
        base.chop(1);
    QString rel = suffix.trimmed();
    while (rel.startsWith(QLatin1Char('/')))
        rel.remove(0, 1);
    if (rel.isEmpty())
        return base + QLatin1Char('/');
    return base + QLatin1Char('/') + rel;
}

bool hasForbiddenCredentialKey(const QJsonObject &obj) {
    static const QSet<QString> forbiddenKeys{
        QStringLiteral("password"),
        QStringLiteral("passwd"),
        QStringLiteral("pwd"),
        QStringLiteral("secret"),
        QStringLiteral("token"),
        QStringLiteral("apiKey"),
        QStringLiteral("api_key"),
        QStringLiteral("privateKey"),
        QStringLiteral("private_key"),
        QStringLiteral("passphrase"),
    };
    for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
        if (forbiddenKeys.contains(it.key().trimmed().toLower()))
            return true;
    }
    return false;
}

QJsonObject customSpecToJson(const CustomJdbcDriverSpec &spec) {
    QJsonObject obj;
    obj.insert(QStringLiteral("id"), spec.id.trimmed());
    obj.insert(QStringLiteral("name"), spec.name.trimmed());
    obj.insert(QStringLiteral("driverClass"), spec.driverClass.trimmed());
    obj.insert(QStringLiteral("urlTemplate"), spec.urlTemplate.trimmed());
    obj.insert(QStringLiteral("defaultPort"), spec.defaultPort);
    obj.insert(QStringLiteral("versionTag"), spec.versionTag.trimmed());

    QJsonArray jars;
    for (const QString &jarPath : spec.jarPaths) {
        const QString trimmed = jarPath.trimmed();
        if (!trimmed.isEmpty())
            jars.append(trimmed);
    }
    obj.insert(QStringLiteral("jarPaths"), jars);

    QJsonObject shaObj;
    for (auto it = spec.jarSha256Map.constBegin(); it != spec.jarSha256Map.constEnd(); ++it) {
        const QString key = it.key().trimmed();
        const QString val = it.value().trimmed().toLower();
        if (!key.isEmpty() && !val.isEmpty())
            shaObj.insert(key, val);
    }
    obj.insert(QStringLiteral("jarSha256Map"), shaObj);
    obj.insert(QStringLiteral("isolatedProcess"), spec.isolatedProcess);
    obj.insert(QStringLiteral("licenseNote"), spec.licenseNote.trimmed());
    obj.insert(QStringLiteral("sampleTestSql"), spec.sampleTestSql.trimmed());
    return obj;
}

bool parseCustomSpecJson(const QJsonObject &obj, CustomJdbcDriverSpec &out, QString *error) {
    if (hasForbiddenCredentialKey(obj)) {
        if (error)
            *error = quesail::trText(QStringLiteral("自定义驱动注册表严禁持久化任何密码或密钥字段"));
        return false;
    }
    out = CustomJdbcDriverSpec{};
    out.id = obj.value(QStringLiteral("id")).toString().trimmed();
    out.name = obj.value(QStringLiteral("name")).toString().trimmed();
    out.driverClass = obj.value(QStringLiteral("driverClass")).toString().trimmed();
    out.urlTemplate = obj.value(QStringLiteral("urlTemplate")).toString().trimmed();
    out.defaultPort = obj.value(QStringLiteral("defaultPort")).toInt(0);
    out.versionTag = obj.value(QStringLiteral("versionTag")).toString().trimmed();

    const QJsonValue jarsVal = obj.value(QStringLiteral("jarPaths"));
    if (!jarsVal.isArray()) {
        if (error)
            *error = quesail::trText(QStringLiteral("驱动配置缺少有效的 jarPaths 数组"));
        return false;
    }
    const QJsonArray jarsArr = jarsVal.toArray();
    for (const QJsonValue &val : jarsArr) {
        if (!val.isString()) {
            if (error)
                *error = quesail::trText(QStringLiteral("jarPaths 数组元素必须为字符串"));
            return false;
        }
        out.jarPaths.append(val.toString().trimmed());
    }

    const QJsonValue shaVal = obj.value(QStringLiteral("jarSha256Map"));
    if (shaVal.isObject()) {
        const QJsonObject shaObj = shaVal.toObject();
        for (auto it = shaObj.constBegin(); it != shaObj.constEnd(); ++it)
            out.jarSha256Map.insert(it.key().trimmed(), it.value().toString().trimmed().toLower());
    }
    out.isolatedProcess = obj.value(QStringLiteral("isolatedProcess")).toBool(true);
    out.licenseNote = obj.value(QStringLiteral("licenseNote")).toString().trimmed();
    const QString sampleSql = obj.value(QStringLiteral("sampleTestSql")).toString().trimmed();
    out.sampleTestSql = sampleSql.isEmpty() ? QStringLiteral("SELECT 1") : sampleSql;
    return validateCustomJdbcDriverSpec(out, false, error);
}

QJsonObject mirrorConfigToJson(const DriverMirrorConfig &cfg) {
    QJsonObject obj;
    obj.insert(QStringLiteral("releaseMirrorBaseUrl"), cfg.releaseMirrorBaseUrl.trimmed());
    obj.insert(QStringLiteral("mavenMirrorBaseUrl"), cfg.mavenMirrorBaseUrl.trimmed());
    obj.insert(QStringLiteral("allowCustomMirrors"), cfg.allowCustomMirrors);
    obj.insert(QStringLiteral("verifyTls"), cfg.verifyTls);
    return obj;
}

bool parseMirrorConfigJson(const QJsonObject &obj, DriverMirrorConfig &out, QString *error) {
    out = DriverMirrorConfig{};
    out.releaseMirrorBaseUrl = obj.value(QStringLiteral("releaseMirrorBaseUrl")).toString().trimmed();
    out.mavenMirrorBaseUrl = obj.value(QStringLiteral("mavenMirrorBaseUrl")).toString().trimmed();
    out.allowCustomMirrors = obj.value(QStringLiteral("allowCustomMirrors")).toBool(false);
    out.verifyTls = obj.value(QStringLiteral("verifyTls")).toBool(true);
    return validateDriverMirrorConfig(out, error);
}

bool parseStrictInt64(const QJsonValue &val, qint64 &out) {
    if (!val.isDouble())
        return false;
    bool ok = false;
    const qint64 parsed = val.toVariant().toLongLong(&ok);
    if (!ok)
        return false;
    out = parsed;
    return true;
}

bool canonicalInsideRoot(const QString &canonicalFile, const QString &canonicalRoot) {
    const Qt::CaseSensitivity cs =
#ifdef Q_OS_WIN
        Qt::CaseInsensitive
#else
        Qt::CaseSensitive
#endif
        ;
    if (canonicalRoot.isEmpty() || canonicalFile.isEmpty())
        return false;
    const QString prefix = canonicalRoot.endsWith(QLatin1Char('/'))
        ? canonicalRoot
        : (canonicalRoot + QLatin1Char('/'));
    return canonicalFile.startsWith(prefix, cs);
}

const CustomJdbcDriverSpec *findMatchingCustomSpec(const QVector<CustomJdbcDriverSpec> &specs,
                                                   const QStringList &keywords) {
    for (const CustomJdbcDriverSpec &spec : specs) {
        const QString haystack =
            (spec.id + QLatin1Char(' ') + spec.name + QLatin1Char(' ') +
             spec.driverClass + QLatin1Char(' ') + spec.urlTemplate)
                .toLower();
        for (const QString &kw : keywords) {
            if (haystack.contains(kw)) {
                if (validateCustomJdbcDriverSpec(spec, true, nullptr))
                    return &spec;
            }
        }
    }
    return nullptr;
}

bool checkOracleInstantClientHint() {
    const QString oracleHome = qEnvironmentVariable("ORACLE_HOME").trimmed();
    const QString ociDir = qEnvironmentVariable("OCI_LIB_DIR").trimmed();
    const QStringList candidateDirs{oracleHome, QDir(oracleHome).filePath(QStringLiteral("lib")), ociDir};
#ifdef Q_OS_MACOS
    const QString libName = QStringLiteral("libclntsh.dylib");
#elif defined(Q_OS_WIN)
    const QString libName = QStringLiteral("oci.dll");
#else
    const QString libName = QStringLiteral("libclntsh.so");
#endif
    for (const QString &dir : candidateDirs) {
        if (dir.isEmpty())
            continue;
        const QFileInfo libInfo(QDir(dir).filePath(libName));
        if (libInfo.exists() && libInfo.isFile())
            return true;
    }
    return false;
}

} // namespace

bool CustomJdbcDriverSpec::operator==(const CustomJdbcDriverSpec &other) const {
    return std::tie(id, name, driverClass, urlTemplate, defaultPort, versionTag,
                    jarPaths, jarSha256Map, isolatedProcess, licenseNote, sampleTestSql) ==
           std::tie(other.id, other.name, other.driverClass, other.urlTemplate, other.defaultPort,
                    other.versionTag, other.jarPaths, other.jarSha256Map, other.isolatedProcess,
                    other.licenseNote, other.sampleTestSql);
}

bool DriverMirrorConfig::operator==(const DriverMirrorConfig &other) const {
    return std::tie(releaseMirrorBaseUrl, mavenMirrorBaseUrl, allowCustomMirrors, verifyTls) ==
           std::tie(other.releaseMirrorBaseUrl, other.mavenMirrorBaseUrl,
                    other.allowCustomMirrors, other.verifyTls);
}

bool OfflineDriverBundleEntry::operator==(const OfflineDriverBundleEntry &other) const {
    return std::tie(id, assetName, relativePath, sha256Hex, maxBytes, isJre) ==
           std::tie(other.id, other.assetName, other.relativePath, other.sha256Hex,
                    other.maxBytes, other.isJre);
}

bool OfflineDriverBundleManifest::operator==(const OfflineDriverBundleManifest &other) const {
    return std::tie(bundleVersion, platform, entries) ==
           std::tie(other.bundleVersion, other.platform, other.entries);
}

QString expandCustomJdbcUrl(const QString &urlTemplate,
                            const QString &host,
                            int port,
                            const QString &database,
                            const QString &schema) {
    const QString trimmed = urlTemplate.trimmed();
    if (trimmed.isEmpty())
        return {};
    static const QRegularExpression controlChars(QStringLiteral("[\\x00-\\x1f\\x7f]"));
    if (controlChars.match(trimmed).hasMatch())
        return {};

    const QString cleanHost = host.trimmed();
    const QString cleanPort = port > 0 ? QString::number(port) : QString();
    const QString cleanDb = database.trimmed();
    const QString cleanSchema = schema.trimmed();

    QString out = trimmed;
    out.replace(QStringLiteral("${host}"), cleanHost);
    out.replace(QStringLiteral("${port}"), cleanPort);
    out.replace(QStringLiteral("${database}"), cleanDb);
    out.replace(QStringLiteral("${schema}"), cleanSchema);

    out.replace(QStringLiteral("{host}"), cleanHost);
    out.replace(QStringLiteral("{port}"), cleanPort);
    out.replace(QStringLiteral("{database}"), cleanDb);
    out.replace(QStringLiteral("{schema}"), cleanSchema);
    return out;
}

bool validateCustomJdbcDriverSpec(const CustomJdbcDriverSpec &spec,
                                  bool checkFilesOnDisk,
                                  QString *error) {
    if (error)
        error->clear();

    const QString id = spec.id.trimmed();
    static const QRegularExpression validIdRe(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9._-]{0,127}$"));
    if (id.isEmpty() || containsPathTraversal(id) || !validIdRe.match(id).hasMatch()) {
        if (error)
            *error = quesail::trText(QStringLiteral("驱动 ID 不能为空，且仅允许字母、数字、点、下划线和连字符。"));
        return false;
    }

    const QString name = spec.name.trimmed();
    static const QRegularExpression controlChars(QStringLiteral("[\\x00-\\x1f\\x7f]"));
    if (name.isEmpty() || name.size() > 256 || controlChars.match(name).hasMatch()) {
        if (error)
            *error = quesail::trText(QStringLiteral("驱动名称不能为空且不能包含控制字符。"));
        return false;
    }

    const QString driverClass = spec.driverClass.trimmed();
    static const QRegularExpression qualifiedClassRe(
        QStringLiteral("^[A-Za-z_$][A-Za-z0-9_$]*(?:\\.[A-Za-z_$][A-Za-z0-9_$]*)+$"));
    if (driverClass.isEmpty() || driverClass.size() > 256 || !qualifiedClassRe.match(driverClass).hasMatch()) {
        if (error)
            *error = quesail::trText(QStringLiteral("请填写合法的完整 JDBC 驱动类名（例如 com.example.Driver）。"));
        return false;
    }

    const QString urlTemplate = spec.urlTemplate.trimmed();
    const QString decodedUrl = QUrl::fromPercentEncoding(urlTemplate.toUtf8());
    if (urlTemplate.isEmpty() || urlTemplate.size() > 4096 ||
        !urlTemplate.startsWith(QLatin1String("jdbc:"), Qt::CaseInsensitive) ||
        controlChars.match(decodedUrl).hasMatch()) {
        if (error)
            *error = quesail::trText(QStringLiteral("JDBC URL 模板必须以 jdbc: 开头且不包含控制字符。"));
        return false;
    }

    static const QRegularExpression embeddedSecretRe(
        QStringLiteral("(?i)(?:[?;&,:({\\[]\\s*(?:user(?:name)?|uid|pwd|password|passwd|(?:access|oauth|auth|refresh)[_-]?token|token|api[_-]?key|secret|client[_-]?secret|private[_-]?key)\\s*=)|(?://[^/?#;]*@)"));
    if (embeddedSecretRe.match(decodedUrl).hasMatch()) {
        if (error)
            *error = quesail::trText(QStringLiteral("JDBC URL 模板中禁止包含账号、密码或令牌，请在连接凭据字段单独配置。"));
        return false;
    }

    if (spec.defaultPort < 0 || spec.defaultPort > 65535) {
        if (error)
            *error = quesail::trText(QStringLiteral("默认端口范围必须为 0 至 65535。"));
        return false;
    }

    if (spec.jarPaths.isEmpty()) {
        if (error)
            *error = quesail::trText(QStringLiteral("请至少配置一个 JDBC JAR 依赖路径。"));
        return false;
    }

    QSet<QString> seenJars;
    for (const QString &rawJar : spec.jarPaths) {
        const QString jarPath = rawJar.trimmed();
        if (jarPath.isEmpty()) {
            if (error)
                *error = quesail::trText(QStringLiteral("JAR 依赖路径列表不能包含空路径。"));
            return false;
        }
        if (containsPathTraversal(jarPath)) {
            if (error)
                *error = quesail::trText(QStringLiteral("JAR 路径禁止包含目录穿越片段 (..)：%1")).arg(jarPath);
            return false;
        }
        const QString canonicalKey = QDir::cleanPath(jarPath);
        if (seenJars.contains(jarPath) || seenJars.contains(canonicalKey)) {
            if (error)
                *error = quesail::trText(QStringLiteral("存在重复的 JAR 依赖路径：%1")).arg(jarPath);
            return false;
        }
        seenJars.insert(jarPath);
        seenJars.insert(canonicalKey);

        if (checkFilesOnDisk) {
            const QFileInfo info(jarPath);
            if (!info.exists() || !info.isFile() || !info.isReadable() || info.size() <= 0 ||
                info.size() > kMaxSingleJarBytes) {
                if (error)
                    *error = quesail::trText(QStringLiteral("JAR 文件不存在、不可读或大小异常：%1")).arg(jarPath);
                return false;
            }
        }
    }

    for (auto it = spec.jarSha256Map.constBegin(); it != spec.jarSha256Map.constEnd(); ++it) {
        const QString jarKey = it.key().trimmed();
        const QString sha = it.value().trimmed().toLower();
        if (jarKey.isEmpty() || containsPathTraversal(jarKey)) {
            if (error)
                *error = quesail::trText(QStringLiteral("SHA-256 映射中包含无效的 JAR 路径键：%1")).arg(jarKey);
            return false;
        }
        if (!sha.isEmpty() && !isValidSha256Hex(sha)) {
            if (error)
                *error = quesail::trText(QStringLiteral("JAR 文件 %1 的 SHA-256 校验和格式无效（需 64 位十六进制）。")).arg(jarKey);
            return false;
        }
        if (checkFilesOnDisk && !sha.isEmpty()) {
            QString hashErr;
            const QString actual = computeFileSha256Hex(jarKey, cancellation(), &hashErr);
            if (actual.isEmpty()) {
                if (error)
                    *error = hashErr;
                return false;
            }
            if (actual != sha) {
                if (error)
                    *error = quesail::trText(QStringLiteral("JAR 文件 %1 的 SHA-256 校验不匹配。")).arg(jarKey);
                return false;
            }
        }
    }

    return true;
}

bool validateDriverMirrorConfig(const DriverMirrorConfig &cfg, QString *error) {
    if (error)
        error->clear();
    if (!validateSingleMirrorUrl(cfg.releaseMirrorBaseUrl,
                                 quesail::trText(QStringLiteral("GitHub Release 镜像地址")),
                                 error)) {
        return false;
    }
    if (!validateSingleMirrorUrl(cfg.mavenMirrorBaseUrl,
                                 quesail::trText(QStringLiteral("Maven 镜像地址")),
                                 error)) {
        return false;
    }
    return true;
}

QString resolveMirroredAssetUrl(const QString &originalUrl, const DriverMirrorConfig &cfg) {
    const QString trimmed = originalUrl.trimmed();
    if (trimmed.isEmpty() || !cfg.allowCustomMirrors)
        return trimmed;
    if (!validateDriverMirrorConfig(cfg, nullptr))
        return trimmed;

    const QUrl parsed(trimmed, QUrl::StrictMode);
    if (!parsed.isValid())
        return trimmed;

    static const QString kQuesailReleasePrefix =
        QStringLiteral("https://github.com/duhbbx/Quesail/releases/download/");
    static const QString kMavenCentralPrefix =
        QStringLiteral("https://repo.maven.apache.org/maven2/");
    static const QString kMavenRepo1Prefix =
        QStringLiteral("https://repo1.maven.org/maven2/");

    const QString releaseMirror = cfg.releaseMirrorBaseUrl.trimmed();
    if (!releaseMirror.isEmpty()) {
        if (trimmed.startsWith(kQuesailReleasePrefix, Qt::CaseInsensitive)) {
            const QString suffix = trimmed.mid(kQuesailReleasePrefix.size());
            return joinUrlBaseAndSuffix(releaseMirror, suffix);
        }
        if (parsed.scheme().compare(QLatin1String("https"), Qt::CaseInsensitive) == 0 &&
            parsed.host().compare(QLatin1String("github.com"), Qt::CaseInsensitive) == 0) {
            const QString path = parsed.path();
            const QString marker = QStringLiteral("/releases/download/");
            const int idx = path.indexOf(marker, 0, Qt::CaseInsensitive);
            if (idx >= 0) {
                const QString suffix = path.mid(idx + marker.size());
                return joinUrlBaseAndSuffix(releaseMirror, suffix);
            }
        }
    }

    const QString mavenMirror = cfg.mavenMirrorBaseUrl.trimmed();
    if (!mavenMirror.isEmpty()) {
        if (trimmed.startsWith(kMavenCentralPrefix, Qt::CaseInsensitive)) {
            const QString suffix = trimmed.mid(kMavenCentralPrefix.size());
            return joinUrlBaseAndSuffix(mavenMirror, suffix);
        }
        if (trimmed.startsWith(kMavenRepo1Prefix, Qt::CaseInsensitive)) {
            const QString suffix = trimmed.mid(kMavenRepo1Prefix.size());
            return joinUrlBaseAndSuffix(mavenMirror, suffix);
        }
    }

    return trimmed;
}

bool loadCustomJdbcRegistry(const QString &filePath,
                            QVector<CustomJdbcDriverSpec> &specs,
                            DriverMirrorConfig &mirrorOut,
                            QString *error) {
    if (error)
        error->clear();
    specs.clear();
    mirrorOut = DriverMirrorConfig{};

    const QString path = filePath.trimmed();
    if (path.isEmpty()) {
        if (error)
            *error = quesail::trText(QStringLiteral("注册表文件路径为空"));
        return false;
    }

    const QFileInfo info(path);
    if (!info.exists())
        return true;
    if (!info.isFile()) {
        if (error)
            *error = quesail::trText(QStringLiteral("注册表路径不是有效文件：%1")).arg(path);
        return false;
    }
    if (info.size() > kMaxRegistryBytes) {
        if (error)
            *error = quesail::trText(QStringLiteral("自定义 JDBC 注册表文件超过 16 MiB 上限"));
        return false;
    }

    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = quesail::trText(QStringLiteral("无法读取自定义 JDBC 注册表：%1")).arg(file.errorString());
        return false;
    }

    QJsonParseError jsonErr;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &jsonErr);
    if (jsonErr.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error) {
            *error = jsonErr.error != QJsonParseError::NoError
                ? quesail::trText(QStringLiteral("自定义 JDBC 注册表 JSON 解析失败：%1")).arg(jsonErr.errorString())
                : quesail::trText(QStringLiteral("自定义 JDBC 注册表根节点必须为 JSON 对象"));
        }
        return false;
    }

    const QJsonObject root = doc.object();
    if (hasForbiddenCredentialKey(root)) {
        if (error)
            *error = quesail::trText(QStringLiteral("自定义 JDBC 注册表严禁包含密码或密钥字段"));
        return false;
    }

    const QJsonValue mirrorVal = root.value(QStringLiteral("mirror"));
    if (!mirrorVal.isUndefined()) {
        if (!mirrorVal.isObject()) {
            if (error)
                *error = quesail::trText(QStringLiteral("mirror 字段必须为 JSON 对象"));
            return false;
        }
        if (!parseMirrorConfigJson(mirrorVal.toObject(), mirrorOut, error))
            return false;
    }

    const QJsonValue driversVal = root.value(QStringLiteral("drivers"));
    if (!driversVal.isUndefined() && !driversVal.isArray()) {
        if (error)
            *error = quesail::trText(QStringLiteral("drivers 字段必须为 JSON 数组"));
        return false;
    }

    const QJsonArray arr = driversVal.toArray();
    QVector<CustomJdbcDriverSpec> loaded;
    loaded.reserve(arr.size());
    QSet<QString> seenIds;
    for (int i = 0; i < arr.size(); ++i) {
        if (!arr.at(i).isObject()) {
            if (error)
                *error = quesail::trText(QStringLiteral("第 %1 条自定义驱动配置不是有效对象")).arg(i + 1);
            return false;
        }
        CustomJdbcDriverSpec spec;
        QString specErr;
        if (!parseCustomSpecJson(arr.at(i).toObject(), spec, &specErr)) {
            if (error)
                *error = quesail::trText(QStringLiteral("第 %1 条自定义驱动无效：%2")).arg(i + 1).arg(specErr);
            return false;
        }
        if (seenIds.contains(spec.id)) {
            if (error)
                *error = quesail::trText(QStringLiteral("存在重复的自定义驱动 ID：%1")).arg(spec.id);
            return false;
        }
        seenIds.insert(spec.id);
        loaded.append(std::move(spec));
    }

    specs = std::move(loaded);
    return true;
}

bool saveCustomJdbcRegistry(const QString &filePath,
                            const QVector<CustomJdbcDriverSpec> &specs,
                            const DriverMirrorConfig &mirror,
                            QString *error) {
    if (error)
        error->clear();

    const QString path = filePath.trimmed();
    if (path.isEmpty()) {
        if (error)
            *error = quesail::trText(QStringLiteral("注册表保存路径为空"));
        return false;
    }

    if (!validateDriverMirrorConfig(mirror, error))
        return false;

    QSet<QString> seenIds;
    QJsonArray driversArr;
    for (int i = 0; i < specs.size(); ++i) {
        QString specErr;
        if (!validateCustomJdbcDriverSpec(specs.at(i), false, &specErr)) {
            if (error)
                *error = quesail::trText(QStringLiteral("第 %1 条自定义驱动无效：%2")).arg(i + 1).arg(specErr);
            return false;
        }
        const QString cleanId = specs.at(i).id.trimmed();
        if (seenIds.contains(cleanId)) {
            if (error)
                *error = quesail::trText(QStringLiteral("存在重复的自定义驱动 ID：%1")).arg(cleanId);
            return false;
        }
        seenIds.insert(cleanId);
        driversArr.append(customSpecToJson(specs.at(i)));
    }

    const QFileInfo info(path);
    const QString parentDir = info.absolutePath();
    if (!parentDir.isEmpty() && !QDir().mkpath(parentDir)) {
        if (error)
            *error = quesail::trText(QStringLiteral("无法创建注册表目录：%1")).arg(parentDir);
        return false;
    }

    QJsonObject root;
    root.insert(QStringLiteral("formatVersion"), kRegistryFormatVersion);
    root.insert(QStringLiteral("mirror"), mirrorConfigToJson(mirror));
    root.insert(QStringLiteral("drivers"), driversArr);

    const QByteArray bytes = QJsonDocument(root).toJson(QJsonDocument::Indented);
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error)
            *error = quesail::trText(QStringLiteral("无法写入自定义 JDBC 注册表：%1")).arg(file.errorString());
        return false;
    }
    if (file.write(bytes) != bytes.size() || !file.commit()) {
        if (error)
            *error = quesail::trText(QStringLiteral("保存自定义 JDBC 注册表失败：%1")).arg(file.errorString());
        return false;
    }
    return true;
}

OfflineDriverBundleManifest parseOfflineDriverBundleManifest(const QByteArray &jsonBytes, QString *error) {
    if (error)
        error->clear();

    OfflineDriverBundleManifest out;
    if (jsonBytes.trimmed().isEmpty()) {
        if (error)
            *error = quesail::trText(QStringLiteral("离线驱动包清单内容为空"));
        return out;
    }
    if (jsonBytes.size() > kMaxBundleManifestBytes) {
        if (error)
            *error = quesail::trText(QStringLiteral("离线驱动包清单超过 4 MiB 上限"));
        return out;
    }

    QJsonParseError jsonErr;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes, &jsonErr);
    if (jsonErr.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error) {
            *error = jsonErr.error != QJsonParseError::NoError
                ? quesail::trText(QStringLiteral("离线驱动包清单 JSON 解析失败：%1")).arg(jsonErr.errorString())
                : quesail::trText(QStringLiteral("离线驱动包清单根节点必须为 JSON 对象"));
        }
        return out;
    }

    const QJsonObject root = doc.object();
    out.bundleVersion = root.value(QStringLiteral("bundleVersion")).toString().trimmed();
    out.platform = root.value(QStringLiteral("platform")).toString().trimmed();
    if (out.bundleVersion.isEmpty()) {
        if (error)
            *error = quesail::trText(QStringLiteral("离线驱动包清单缺少 bundleVersion 字段"));
        return OfflineDriverBundleManifest{};
    }

    const QJsonValue entriesVal = root.value(QStringLiteral("entries"));
    if (!entriesVal.isArray()) {
        if (error)
            *error = quesail::trText(QStringLiteral("离线驱动包清单缺少 entries 数组"));
        return OfflineDriverBundleManifest{};
    }

    const QJsonArray arr = entriesVal.toArray();
    out.entries.reserve(arr.size());
    for (int i = 0; i < arr.size(); ++i) {
        if (!arr.at(i).isObject()) {
            if (error)
                *error = quesail::trText(QStringLiteral("清单第 %1 项不是有效的 JSON 对象")).arg(i + 1);
            return OfflineDriverBundleManifest{};
        }
        const QJsonObject entryObj = arr.at(i).toObject();
        OfflineDriverBundleEntry entry;
        entry.id = entryObj.value(QStringLiteral("id")).toString().trimmed();
        entry.assetName = entryObj.value(QStringLiteral("assetName")).toString().trimmed();
        const QString rawRel = entryObj.value(QStringLiteral("relativePath")).toString().trimmed();
        QString cleanRel;
        QString pathErr;
        if (!sanitizeBundleRelativePath(rawRel, cleanRel, &pathErr)) {
            if (error)
                *error = quesail::trText(QStringLiteral("清单第 %1 项路径无效：%2")).arg(i + 1).arg(pathErr);
            return OfflineDriverBundleManifest{};
        }
        entry.relativePath = cleanRel;
        if (entry.assetName.isEmpty())
            entry.assetName = QFileInfo(cleanRel).fileName();
        if (entry.id.isEmpty())
            entry.id = entry.assetName;

        entry.sha256Hex = entryObj.value(QStringLiteral("sha256Hex")).toString().trimmed().toLower();
        if (!isValidSha256Hex(entry.sha256Hex)) {
            if (error)
                *error = quesail::trText(QStringLiteral("清单条目 %1 缺少有效的 64 位 SHA-256 校验和")).arg(entry.relativePath);
            return OfflineDriverBundleManifest{};
        }

        const QJsonValue maxVal = entryObj.value(QStringLiteral("maxBytes"));
        if (!maxVal.isUndefined()) {
            qint64 parsedMax = 0;
            if (!parseStrictInt64(maxVal, parsedMax) || parsedMax < 0) {
                if (error)
                    *error = quesail::trText(QStringLiteral("清单条目 %1 的 maxBytes 字段必须为非负整数")).arg(entry.relativePath);
                return OfflineDriverBundleManifest{};
            }
            entry.maxBytes = parsedMax;
        }
        entry.isJre = entryObj.value(QStringLiteral("isJre")).toBool(false);
        out.entries.append(std::move(entry));
    }

    return out;
}

QString computeFileSha256Hex(const QString &filePath, const Cancellation &cancel, QString *error) {
    if (error)
        error->clear();
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = quesail::trText(QStringLiteral("无法打开文件进行 SHA-256 计算：%1")).arg(file.errorString());
        return {};
    }

    QCryptographicHash hasher(QCryptographicHash::Sha256);
    QByteArray buffer;
    buffer.resize(static_cast<int>(kHashChunkBytes));
    while (!file.atEnd()) {
        if (cancel && cancel->load(std::memory_order_relaxed)) {
            if (error)
                *error = quesail::trText(QStringLiteral("校验操作已取消"));
            return {};
        }
        const qint64 readBytes = file.read(buffer.data(), buffer.size());
        if (readBytes < 0) {
            if (error)
                *error = quesail::trText(QStringLiteral("读取文件内容失败：%1")).arg(file.errorString());
            return {};
        }
        if (readBytes > 0)
            hasher.addData(buffer.constData(), static_cast<int>(readBytes));
    }
    return QString::fromLatin1(hasher.result().toHex()).toLower();
}

OfflineBundleVerification verifyOfflineDriverBundle(const QString &bundleDir,
                                                    const OfflineDriverBundleManifest &manifest,
                                                    const Cancellation &cancel) {
    OfflineBundleVerification result;
    const QFileInfo dirInfo(bundleDir);
    if (!dirInfo.exists() || !dirInfo.isDir()) {
        result.error = quesail::trText(QStringLiteral("离线驱动包目录不存在：%1")).arg(bundleDir);
        return result;
    }

    const QString canonicalRoot = dirInfo.canonicalFilePath();
    if (canonicalRoot.isEmpty()) {
        result.error = quesail::trText(QStringLiteral("无法解析离线驱动包目录的规范路径"));
        return result;
    }

    if (manifest.entries.isEmpty()) {
        result.error = quesail::trText(QStringLiteral("离线驱动包清单不包含任何待校验文件条目"));
        return result;
    }

    const QDir rootDir(canonicalRoot);
    for (const OfflineDriverBundleEntry &entry : manifest.entries) {
        if (cancel && cancel->load(std::memory_order_relaxed)) {
            result.valid = false;
            result.error = quesail::trText(QStringLiteral("离线驱动包校验已取消"));
            return result;
        }

        QString cleanRel;
        QString pathErr;
        if (!sanitizeBundleRelativePath(entry.relativePath, cleanRel, &pathErr)) {
            result.valid = false;
            result.error = pathErr;
            return result;
        }

        const QString expectedSha = entry.sha256Hex.trimmed().toLower();
        if (!isValidSha256Hex(expectedSha)) {
            result.checksumMismatches.append(cleanRel);
            continue;
        }

        const QString targetPath = rootDir.filePath(cleanRel);
        const QFileInfo fileInfo(targetPath);
        if (!fileInfo.exists()) {
            result.missingFiles.append(cleanRel);
            continue;
        }

        const QString canonicalFile = fileInfo.canonicalFilePath();
        if (!canonicalInsideRoot(canonicalFile, canonicalRoot)) {
            result.valid = false;
            result.error = quesail::trText(QStringLiteral("检测到越界符号链接或路径穿越：%1")).arg(entry.relativePath);
            return result;
        }

        if (!fileInfo.isFile() || !fileInfo.isReadable()) {
            result.missingFiles.append(cleanRel);
            continue;
        }

        if (entry.maxBytes > 0 && fileInfo.size() > entry.maxBytes) {
            result.checksumMismatches.append(cleanRel);
            if (result.error.isEmpty()) {
                result.error = quesail::trText(QStringLiteral("文件 %1 大小 (%2 字节) 超出清单上限 (%3 字节)"))
                                   .arg(cleanRel)
                                   .arg(fileInfo.size())
                                   .arg(entry.maxBytes);
            }
            continue;
        }

        QString hashErr;
        const QString actualSha = computeFileSha256Hex(canonicalFile, cancel, &hashErr);
        if (actualSha.isEmpty()) {
            result.valid = false;
            result.error = hashErr;
            return result;
        }
        if (actualSha != expectedSha) {
            result.checksumMismatches.append(cleanRel);
            continue;
        }

        ++result.verifiedFiles;
    }

    result.valid = result.error.isEmpty() &&
                   result.missingFiles.isEmpty() &&
                   result.checksumMismatches.isEmpty() &&
                   result.verifiedFiles == manifest.entries.size();

    if (!result.valid && result.error.isEmpty()) {
        result.error = quesail::trText(QStringLiteral("离线驱动包校验未通过：缺失 %1 个文件，校验不匹配 %2 个文件。"))
                           .arg(result.missingFiles.size())
                           .arg(result.checksumMismatches.size());
    }
    return result;
}

QVector<PriorityEngineReadiness> inspectDeferredPriorityEnginesReadiness(const QString &customRegistryPath) {
    QVector<CustomJdbcDriverSpec> customSpecs;
    if (!customRegistryPath.trimmed().isEmpty()) {
        DriverMirrorConfig unusedMirror;
        QString unusedError;
        (void)loadCustomJdbcRegistry(customRegistryPath, customSpecs, unusedMirror, &unusedError);
    }

    const QVector<DatabaseKind> compiled = availableDrivers();
    QVector<PriorityEngineReadiness> report;
    report.reserve(5);

    auto inspectJdbcEngine = [&](DatabaseKind kind,
                                 const QString &protocol,
                                 const QStringList &customKeywords,
                                 const QString &recipe) -> PriorityEngineReadiness {
        PriorityEngineReadiness item;
        item.kind = kind;
        item.engineName = quesail::trText(databaseKindName(kind));
        item.protocol = protocol;
        item.ephemeralContainerRecipe = recipe;

        ConnectionProfile probe;
        probe.driver = kind;
        probe.host = QStringLiteral("127.0.0.1");
        if (kind == DatabaseKind::Oracle)
            probe.oracle.driverMode = OracleDriverMode::Thin;

        const MissingDriverCheck check = checkMissingDriverForConnection(probe);
        const CustomJdbcDriverSpec *customSpec = findMatchingCustomSpec(customSpecs, customKeywords);

        if (kind == DatabaseKind::Oracle) {
#ifdef QUESAIL_HAS_ORACLE
            const bool hasNativeOciCompiled = compiled.contains(DatabaseKind::Oracle);
#else
            const bool hasNativeOciCompiled = false;
#endif
            const bool hasInstantClient = checkOracleInstantClientHint();
            const bool hasManagedJdbc = (check.reason == MissingDriverReason::None);
            item.driverReady = hasManagedJdbc || (hasNativeOciCompiled && hasInstantClient) || (customSpec != nullptr);

            if (hasManagedJdbc) {
                item.readinessNote = quesail::trText(QStringLiteral("免客户端 JDBC Thin (ojdbc11) 与 Java 运行时均已就绪；需自行配置临时 Oracle 容器进行端到端验证。"));
            } else if (customSpec) {
                item.readinessNote = quesail::trText(QStringLiteral("已通过自定义 JDBC 注册表匹配多 JAR 驱动「%1」。")).arg(customSpec->name);
            } else if (hasNativeOciCompiled && hasInstantClient) {
                item.readinessNote = quesail::trText(QStringLiteral("检测到本地 Oracle Instant Client 与 OCI 支持。"));
            } else {
                item.readinessNote = check.message.isEmpty()
                    ? quesail::trText(QStringLiteral("未检测到 Oracle ojdbc11 JAR、Java 运行时或本地 Instant Client。"))
                    : check.message;
            }
            return item;
        }

        if (check.reason == MissingDriverReason::None) {
            item.driverReady = true;
            item.readinessNote = quesail::trText(QStringLiteral("托管或本地 JDBC 驱动与 Java 运行时已就绪。"));
        } else if (customSpec) {
            item.driverReady = true;
            item.readinessNote = quesail::trText(QStringLiteral("已通过自定义 JDBC 注册表匹配多 JAR 驱动「%1」。")).arg(customSpec->name);
        } else {
            item.driverReady = false;
            item.readinessNote = check.message;
        }
        return item;
    };

    // 1. Oracle
    report.append(inspectJdbcEngine(
        DatabaseKind::Oracle,
        QStringLiteral("OCI / JDBC Thin"),
        {QStringLiteral("oracle"), QStringLiteral("ojdbc")},
        QStringLiteral("docker run --rm -d --name quesail-oracle-ephemeral -p 127.0.0.1:1521:1521 "
                       "-e ORACLE_PASSWORD=${TEST_PASSWORD} gvenzl/oracle-free:23-slim")));

    // 2. Dameng DM8
    report.append(inspectJdbcEngine(
        DatabaseKind::Dameng,
        QStringLiteral("JDBC (dm.jdbc.driver.DmDriver)"),
        {QStringLiteral("dameng"), QStringLiteral("dmjdbc"), QStringLiteral("jdbc:dm:")},
        QStringLiteral("docker run --rm -d --name quesail-dm8-ephemeral -p 127.0.0.1:5236:5236 "
                       "-e CASE_SENSITIVE=0 -e SYSDBA_PWD=${TEST_PASSWORD} dm8-local:latest")));

    // 3. KingbaseES
    report.append(inspectJdbcEngine(
        DatabaseKind::Kingbase,
        QStringLiteral("JDBC (com.kingbase8.Driver)"),
        {QStringLiteral("kingbase"), QStringLiteral("kingbase8")},
        QStringLiteral("docker run --rm -d --name quesail-kingbase-ephemeral -p 127.0.0.1:54321:54321 "
                       "-e KINGBASE_USER=system -e KINGBASE_PASSWORD=${TEST_PASSWORD} kingbase-es:v8")));

    // 4. OceanBase
    {
        PriorityEngineReadiness ob;
        ob.kind = DatabaseKind::OceanBase;
        ob.engineName = quesail::trText(databaseKindName(DatabaseKind::OceanBase));
        ob.protocol = QStringLiteral("MySQL Wire (2881) / Oracle Mode JDBC");
        ob.ephemeralContainerRecipe = QStringLiteral(
            "docker run --rm -d --name quesail-ob-ephemeral -p 127.0.0.1:2881:2881 "
            "-e MODE=slim -e OB_SYS_PASSWORD=${TEST_PASSWORD} oceanbase/oceanbase-ce:latest");

        const bool mysqlWireReady = compiled.contains(DatabaseKind::OceanBase);
        ConnectionProfile obOracleProbe;
        obOracleProbe.driver = DatabaseKind::OceanBaseOracle;
        const bool oracleJdbcReady =
            checkMissingDriverForConnection(obOracleProbe).reason == MissingDriverReason::None;
        const CustomJdbcDriverSpec *customSpec =
            findMatchingCustomSpec(customSpecs, {QStringLiteral("oceanbase")});

        ob.driverReady = mysqlWireReady || oracleJdbcReady || (customSpec != nullptr);
        if (mysqlWireReady && oracleJdbcReady) {
            ob.readinessNote = quesail::trText(QStringLiteral(
                "MySQL 兼容线协议与 Oracle 模式 JDBC 均已就绪；注意单机容器冷启动通常超过 90 秒且内存占用较高。"));
        } else if (mysqlWireReady) {
            ob.readinessNote = quesail::trText(QStringLiteral(
                "MySQL 兼容线协议驱动已就绪（Oracle 模式需补充 oceanbase-client JDBC JAR）；单机容器冷启动通常超过 90 秒。"));
        } else if (customSpec) {
            ob.readinessNote = quesail::trText(QStringLiteral(
                "已通过自定义 JDBC 注册表匹配驱动「%1」；单机容器冷启动通常超过 90 秒。")).arg(customSpec->name);
        } else {
            ob.readinessNote = quesail::trText(QStringLiteral(
                "未检测到 OceanBase MySQL 原生客户端或 oceanbase-client JDBC JAR。"));
        }
        report.append(std::move(ob));
    }

    // 5. Kafka
    {
        PriorityEngineReadiness kafka;
        kafka.kind = DatabaseKind::Kafka;
        kafka.engineName = quesail::trText(databaseKindName(DatabaseKind::Kafka));
        kafka.protocol = QStringLiteral("librdkafka / Out-of-process Worker");
        kafka.ephemeralContainerRecipe = QStringLiteral(
            "docker run --rm -d --name quesail-kafka-ephemeral -p 127.0.0.1:9092:9092 "
            "-e KAFKA_NODE_ID=1 -e KAFKA_PROCESS_ROLES=broker,controller "
            "-e KAFKA_LISTENERS=PLAINTEXT://0.0.0.0:9092,CONTROLLER://0.0.0.0:9093 "
            "-e KAFKA_ADVERTISED_LISTENERS=PLAINTEXT://127.0.0.1:9092 "
            "-e KAFKA_CONTROLLER_LISTENER_NAMES=CONTROLLER "
            "-e KAFKA_LISTENER_SECURITY_PROTOCOL_MAP=CONTROLLER:PLAINTEXT,PLAINTEXT:PLAINTEXT "
            "-e KAFKA_CONTROLLER_QUORUM_VOTERS=1@127.0.0.1:9093 "
            "-e KAFKA_OFFSETS_TOPIC_REPLICATION_FACTOR=1 apache/kafka:latest");

        ConnectionProfile kafkaProbe;
        kafkaProbe.driver = DatabaseKind::Kafka;
        const MissingDriverCheck kafkaCheck = checkMissingDriverForConnection(kafkaProbe);
        const bool workerOrNativeReady =
            compiled.contains(DatabaseKind::Kafka) && kafkaCheck.reason == MissingDriverReason::None;
        kafka.driverReady = workerOrNativeReady;
        if (workerOrNativeReady) {
            kafka.readinessNote = quesail::trText(QStringLiteral("Kafka 客户端或独立 Worker 组件已就绪，可通过 KRaft 单节点临时容器验证。"));
        } else {
            kafka.readinessNote = kafkaCheck.message.isEmpty()
                ? quesail::trText(QStringLiteral("当前构建未启用 librdkafka（QUESAIL_RDKAFKA_ROOT）且未检测到独立 Kafka Worker 组件。"))
                : kafkaCheck.message;
        }
        report.append(std::move(kafka));
    }

    return report;
}

} // namespace quesail
