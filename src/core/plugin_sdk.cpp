#include "quesail/plugin_sdk.hpp"
#include "quesail/i18n.hpp"

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QProcess>
#include <QSaveFile>
#include <QScopeGuard>
#include <QVariant>
#include <tuple>

#if (defined(QUESAIL_HAS_MYSQL) || (!defined(Q_OS_WIN) && !defined(Q_OS_MACOS))) && defined(__has_include)
#if __has_include(<openssl/evp.h>)
#include <openssl/crypto.h>
#include <openssl/evp.h>
#if defined(EVP_PKEY_ED25519) && (!defined(OPENSSL_VERSION_NUMBER) || OPENSSL_VERSION_NUMBER >= 0x10101000L)
#define QUESAIL_HAS_OPENSSL_ED25519 1
#endif
#endif
#endif

namespace quesail {
namespace {

constexpr qint64 kMaxManifestBytes = 2 * 1024 * 1024;
constexpr qint64 kMaxRegistryBytes = 16 * 1024 * 1024;
constexpr qint64 kMaxRpcBytes = 4 * 1024 * 1024;

QString normalizeExtensionToken(const QString &key) {
    QString out;
    out.reserve(key.size());
    for (const QChar ch : key) {
        if (ch == QLatin1Char('_') || ch == QLatin1Char('-') || ch == QLatin1Char(' '))
            continue;
        out.append(ch.toLower());
    }
    return out;
}

bool tryParseExtensionPoint(const QString &key, PluginExtensionPoint &out) {
    const QString norm = normalizeExtensionToken(key.trimmed());
    if (norm == QLatin1String("datasourcedriver")) {
        out = PluginExtensionPoint::DataSourceDriver;
        return true;
    }
    if (norm == QLatin1String("cellrenderer")) {
        out = PluginExtensionPoint::CellRenderer;
        return true;
    }
    if (norm == QLatin1String("exportformat")) {
        out = PluginExtensionPoint::ExportFormat;
        return true;
    }
    if (norm == QLatin1String("workspacetool")) {
        out = PluginExtensionPoint::WorkspaceTool;
        return true;
    }
    if (norm == QLatin1String("aitool")) {
        out = PluginExtensionPoint::AiTool;
        return true;
    }
    return false;
}

bool isHexChar(QChar ch) {
    const ushort c = ch.unicode();
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

bool isValidHexOfBytes(const QString &text, int expectedBytes) {
    if (text.size() != expectedBytes * 2)
        return false;
    for (const QChar ch : text) {
        if (!isHexChar(ch))
            return false;
    }
    return true;
}

bool parseStrictInt(const QJsonValue &val, int &out) {
    if (!val.isDouble())
        return false;
    const double d = val.toDouble();
    const int i = val.toVariant().toInt();
    if (static_cast<double>(i) != d)
        return false;
    out = i;
    return true;
}

bool parseStrictInt64(const QJsonValue &val, qint64 &out) {
    if (!val.isDouble())
        return false;
    bool ok = false;
    const qint64 v = val.toVariant().toLongLong(&ok);
    if (!ok)
        return false;
    out = v;
    return true;
}

bool sanitizeRelativeExecutablePath(const QString &rawRelPath, QString &normalizedOut, QString *error) {
    QString rel = rawRelPath.trimmed();
    if (rel.isEmpty()) {
        if (error)
            *error = QStringLiteral("清单缺少可执行文件相对路径 (executableRelPath)");
        return false;
    }
    if (rel.contains(QLatin1Char('\0'))) {
        if (error)
            *error = QStringLiteral("可执行文件路径包含非法空字符");
        return false;
    }
    rel.replace(QLatin1Char('\\'), QLatin1Char('/'));
    if (QDir::isAbsolutePath(rel) || rel.startsWith(QLatin1Char('/')) ||
        (rel.size() >= 2 && rel.at(1) == QLatin1Char(':') && rel.at(0).isLetter())) {
        if (error)
            *error = QStringLiteral("可执行文件路径必须为包内相对路径，禁止使用绝对路径");
        return false;
    }

    const QStringList rawParts = rel.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    if (rawParts.isEmpty()) {
        if (error)
            *error = QStringLiteral("可执行文件相对路径无效");
        return false;
    }

    QStringList cleanParts;
    cleanParts.reserve(rawParts.size());
    for (const QString &part : rawParts) {
        if (part == QLatin1String("..")) {
            if (error)
                *error = QStringLiteral("可执行文件路径包含非法目录穿越片段 (..)");
            return false;
        }
        if (part == QLatin1String("."))
            continue;
        cleanParts.append(part);
    }
    if (cleanParts.isEmpty()) {
        if (error)
            *error = QStringLiteral("可执行文件相对路径未指向有效文件");
        return false;
    }

    normalizedOut = cleanParts.join(QLatin1Char('/'));
    return true;
}

PluginManifest parsePluginManifestObject(const QJsonObject &obj, QString *error) {
    if (error)
        error->clear();

    PluginManifest manifest;
    manifest.id = obj.value(QStringLiteral("id")).toString().trimmed();
    manifest.name = obj.value(QStringLiteral("name")).toString().trimmed();
    manifest.version = obj.value(QStringLiteral("version")).toString().trimmed();
    manifest.author = obj.value(QStringLiteral("author")).toString().trimmed();
    manifest.description = obj.value(QStringLiteral("description")).toString().trimmed();
    manifest.executableRelPath = obj.value(QStringLiteral("executableRelPath")).toString().trimmed();
    manifest.packageSha256 = obj.value(QStringLiteral("packageSha256")).toString().trimmed().toLower();
    manifest.ed25519SignatureHex = obj.value(QStringLiteral("ed25519SignatureHex")).toString().trimmed().toLower();

    if (manifest.id.isEmpty()) {
        if (error)
            *error = QStringLiteral("插件清单缺少必填字段 id");
        return {};
    }
    if (manifest.id.contains(QLatin1Char('/')) || manifest.id.contains(QLatin1Char('\\')) ||
        manifest.id.contains(QStringLiteral(".."))) {
        if (error)
            *error = QStringLiteral("插件 id 不能包含路径分隔符或 ..");
        return {};
    }
    if (manifest.name.isEmpty()) {
        if (error)
            *error = QStringLiteral("插件清单缺少必填字段 name");
        return {};
    }
    if (manifest.executableRelPath.isEmpty()) {
        if (error)
            *error = QStringLiteral("插件清单缺少必填字段 executableRelPath");
        return {};
    }

    if (obj.contains(QStringLiteral("apiVersion"))) {
        int apiVer = 0;
        if (!parseStrictInt(obj.value(QStringLiteral("apiVersion")), apiVer) || apiVer <= 0) {
            if (error)
                *error = QStringLiteral("插件清单中的 apiVersion 必须为正整数");
            return {};
        }
        manifest.apiVersion = apiVer;
    } else {
        manifest.apiVersion = pluginHostApiVersion;
    }

    if (obj.contains(QStringLiteral("enabled"))) {
        const QJsonValue enabledVal = obj.value(QStringLiteral("enabled"));
        if (!enabledVal.isBool()) {
            if (error)
                *error = QStringLiteral("插件清单中的 enabled 必须为布尔值");
            return {};
        }
        manifest.enabled = enabledVal.toBool();
    } else {
        manifest.enabled = true;
    }

    if (obj.contains(QStringLiteral("arguments"))) {
        const QJsonValue argsVal = obj.value(QStringLiteral("arguments"));
        if (!argsVal.isArray()) {
            if (error)
                *error = QStringLiteral("插件清单中的 arguments 必须为字符串数组");
            return {};
        }
        const QJsonArray argsArr = argsVal.toArray();
        for (const QJsonValue &item : argsArr) {
            if (!item.isString()) {
                if (error)
                    *error = QStringLiteral("插件清单中的 arguments 元素必须为字符串");
                return {};
            }
            manifest.arguments.append(item.toString());
        }
    }

    if (obj.contains(QStringLiteral("extensionPoints"))) {
        const QJsonValue epsVal = obj.value(QStringLiteral("extensionPoints"));
        if (!epsVal.isArray()) {
            if (error)
                *error = QStringLiteral("插件清单中的 extensionPoints 必须为数组");
            return {};
        }
        const QJsonArray epsArr = epsVal.toArray();
        for (const QJsonValue &item : epsArr) {
            if (!item.isString()) {
                if (error)
                    *error = QStringLiteral("插件扩展点类型必须为字符串");
                return {};
            }
            PluginExtensionPoint point = PluginExtensionPoint::WorkspaceTool;
            if (!tryParseExtensionPoint(item.toString(), point)) {
                if (error)
                    *error = quesail::trText(QStringLiteral("未知的插件扩展点：%1")).arg(item.toString());
                return {};
            }
            if (!manifest.extensionPoints.contains(point))
                manifest.extensionPoints.append(point);
        }
    }

    return manifest;
}

bool resolveSafeExecutablePath(const QString &pluginDir,
                               const QString &rawRelPath,
                               QString &rootCanonicalOut,
                               QString &exeCanonicalOut,
                               QString *error) {
    rootCanonicalOut.clear();
    exeCanonicalOut.clear();

    const QString trimmedDir = pluginDir.trimmed();
    if (trimmedDir.isEmpty()) {
        if (error)
            *error = QStringLiteral("插件目录路径为空");
        return false;
    }

    const QFileInfo dirInfo(trimmedDir);
    if (!dirInfo.exists() || !dirInfo.isDir()) {
        if (error)
            *error = quesail::trText(QStringLiteral("插件目录不存在：%1")).arg(trimmedDir);
        return false;
    }

    const QString rootCanonical = dirInfo.canonicalFilePath();
    if (rootCanonical.isEmpty()) {
        if (error)
            *error = QStringLiteral("无法解析插件目录的规范路径");
        return false;
    }

    QString normalizedRelPath;
    if (!sanitizeRelativeExecutablePath(rawRelPath, normalizedRelPath, error))
        return false;

    const QString candidateExePath = QDir(rootCanonical).filePath(normalizedRelPath);
    const QFileInfo exeInfo(candidateExePath);
    if (!exeInfo.exists() || !exeInfo.isFile()) {
        if (error)
            *error = quesail::trText(QStringLiteral("找不到插件可执行文件：%1")).arg(normalizedRelPath);
        return false;
    }

    const QString exeCanonical = exeInfo.canonicalFilePath();
#ifdef Q_OS_WIN
    const Qt::CaseSensitivity fsCase = Qt::CaseInsensitive;
#else
    const Qt::CaseSensitivity fsCase = Qt::CaseSensitive;
#endif
    const QString rootPrefix =
        rootCanonical.endsWith(QLatin1Char('/')) ? rootCanonical : rootCanonical + QLatin1Char('/');
    if (exeCanonical.isEmpty() || !exeCanonical.startsWith(rootPrefix, fsCase)) {
        if (error)
            *error = QStringLiteral("可执行文件路径越界（禁止指向插件目录之外）");
        return false;
    }

    rootCanonicalOut = rootCanonical;
    exeCanonicalOut = exeCanonical;
    return true;
}

PluginVerificationResult verifyPluginPackageInternal(const QString &pluginDir,
                                                     bool requireSignature,
                                                     PluginManifest *manifestOut) {
    PluginVerificationResult result;
    if (manifestOut)
        *manifestOut = PluginManifest{};

    const QString trimmedDir = pluginDir.trimmed();
    if (trimmedDir.isEmpty()) {
        result.error = QStringLiteral("插件目录路径为空");
        return result;
    }

    const QFileInfo dirInfo(trimmedDir);
    if (!dirInfo.exists() || !dirInfo.isDir()) {
        result.error = quesail::trText(QStringLiteral("插件目录不存在：%1")).arg(trimmedDir);
        return result;
    }

    const QString rootCanonical = dirInfo.canonicalFilePath();
    if (rootCanonical.isEmpty()) {
        result.error = QStringLiteral("无法解析插件目录的规范路径");
        return result;
    }

    const QString manifestPath = QDir(rootCanonical).filePath(QStringLiteral("manifest.json"));
    const QFileInfo manifestInfo(manifestPath);
    if (!manifestInfo.exists() || !manifestInfo.isFile()) {
        result.error = QStringLiteral("插件包缺少 manifest.json");
        return result;
    }
    if (manifestInfo.size() > kMaxManifestBytes) {
        result.error = QStringLiteral("manifest.json 体积超过 2 MiB 上限");
        return result;
    }

    QFile manifestFile(manifestPath);
    if (!manifestFile.open(QIODevice::ReadOnly)) {
        result.error = quesail::trText(QStringLiteral("无法读取 manifest.json：%1")).arg(manifestFile.errorString());
        return result;
    }

    QString manifestError;
    const PluginManifest manifest = parsePluginManifest(manifestFile.readAll(), &manifestError);
    if (!manifestError.isEmpty()) {
        result.error = manifestError;
        return result;
    }
    result.manifestOk = true;

    result.apiCompatible = isPluginApiCompatible(manifest.apiVersion, pluginHostApiVersion);
    if (!result.apiCompatible) {
        result.error = quesail::trText(QStringLiteral("插件 API 版本 (%1) 与当前宿主版本 (%2) 不兼容"))
                           .arg(manifest.apiVersion)
                           .arg(pluginHostApiVersion);
        return result;
    }

    QString resolvedRoot;
    QString exeCanonical;
    if (!resolveSafeExecutablePath(rootCanonical, manifest.executableRelPath, resolvedRoot, exeCanonical, &result.error))
        return result;
    result.executablePresent = true;

    QFile exeFile(exeCanonical);
    if (!exeFile.open(QIODevice::ReadOnly)) {
        result.error = quesail::trText(QStringLiteral("无法打开插件可执行文件进行校验：%1")).arg(exeFile.errorString());
        return result;
    }

    QCryptographicHash hasher(QCryptographicHash::Sha256);
    if (!hasher.addData(&exeFile)) {
        result.error = QStringLiteral("读取插件可执行文件以计算 SHA-256 时失败");
        return result;
    }
    result.computedSha256 = QString::fromLatin1(hasher.result().toHex()).toLower();

    const QString expectedSha = manifest.packageSha256.trimmed().toLower();
    if (!expectedSha.isEmpty()) {
        if (!isValidHexOfBytes(expectedSha, 32)) {
            result.error = QStringLiteral("manifest.json 中的 packageSha256 格式无效（需要 64 位十六进制字符串）");
            return result;
        }
        if (expectedSha != result.computedSha256) {
            result.error = quesail::trText(QStringLiteral("可执行文件 SHA-256 校验失败：期望 %1，实际 %2"))
                               .arg(expectedSha, result.computedSha256);
            return result;
        }
        result.sha256Matched = true;
    }

    const QString sigHex = manifest.ed25519SignatureHex.trimmed();
    if (!sigHex.isEmpty()) {
        if (!isValidHexOfBytes(sigHex, 64)) {
            result.error = QStringLiteral("Ed25519 签名格式无效（需要 64 字节 / 128 位十六进制字符串）");
            return result;
        }
        result.signaturePresent = true;
    } else if (requireSignature) {
        result.error = QStringLiteral("插件包缺少必需的 Ed25519 签名");
        return result;
    }

    if (manifestOut)
        *manifestOut = manifest;
    result.valid = true;
    return result;
}

bool isSensitiveEnvKey(const QString &upperKey) {
    if (upperKey == QLatin1String("PGPASSWORD") ||
        upperKey == QLatin1String("MYSQL_PWD") ||
        upperKey.startsWith(QLatin1String("QUESAIL_"))) {
        return true;
    }
    return upperKey.contains(QLatin1String("PASSWORD")) ||
           upperKey.contains(QLatin1String("SECRET")) ||
           upperKey.contains(QLatin1String("TOKEN")) ||
           upperKey.contains(QLatin1String("KEY"));
}

bool isAllowedEnvKey(const QString &upperKey) {
    return upperKey == QLatin1String("PATH") ||
           upperKey == QLatin1String("LANG") ||
           upperKey == QLatin1String("LC_ALL") ||
           upperKey == QLatin1String("TMPDIR") ||
           upperKey == QLatin1String("TEMP") ||
           upperKey == QLatin1String("SYSTEMROOT") ||
           upperKey == QLatin1String("QT_QPA_PLATFORM");
}

QStringList normalizeHexList(const QStringList &items) {
    QStringList out;
    out.reserve(items.size());
    for (const QString &item : items) {
        const QString clean = item.trimmed().toLower();
        if (!clean.isEmpty() && !out.contains(clean))
            out.append(clean);
    }
    return out;
}

} // namespace

QString pluginExtensionPointKey(PluginExtensionPoint point) {
    switch (point) {
    case PluginExtensionPoint::DataSourceDriver:
        return QStringLiteral("dataSourceDriver");
    case PluginExtensionPoint::CellRenderer:
        return QStringLiteral("cellRenderer");
    case PluginExtensionPoint::ExportFormat:
        return QStringLiteral("exportFormat");
    case PluginExtensionPoint::WorkspaceTool:
        return QStringLiteral("workspaceTool");
    case PluginExtensionPoint::AiTool:
        return QStringLiteral("aiTool");
    }
    return QStringLiteral("workspaceTool");
}

PluginExtensionPoint pluginExtensionPointFromKey(const QString &key) {
    PluginExtensionPoint out = PluginExtensionPoint::WorkspaceTool;
    tryParseExtensionPoint(key, out);
    return out;
}

QString pluginExtensionPointLabel(PluginExtensionPoint point) {
    switch (point) {
    case PluginExtensionPoint::DataSourceDriver:
        return QStringLiteral("数据源驱动");
    case PluginExtensionPoint::CellRenderer:
        return QStringLiteral("单元格渲染器");
    case PluginExtensionPoint::ExportFormat:
        return QStringLiteral("导出格式");
    case PluginExtensionPoint::WorkspaceTool:
        return QStringLiteral("工作区工具");
    case PluginExtensionPoint::AiTool:
        return QStringLiteral("AI 工具");
    }
    return QStringLiteral("工作区工具");
}

bool PluginManifest::operator==(const PluginManifest &other) const {
    return std::tie(id, name, version, author, description, apiVersion, executableRelPath, arguments,
                    extensionPoints, packageSha256, ed25519SignatureHex, enabled) ==
           std::tie(other.id, other.name, other.version, other.author, other.description, other.apiVersion,
                    other.executableRelPath, other.arguments, other.extensionPoints, other.packageSha256,
                    other.ed25519SignatureHex, other.enabled);
}

bool PluginVerificationResult::operator==(const PluginVerificationResult &other) const {
    return std::tie(valid, manifestOk, apiCompatible, executablePresent, sha256Matched, signaturePresent,
                    computedSha256, error) ==
           std::tie(other.valid, other.manifestOk, other.apiCompatible, other.executablePresent,
                    other.sha256Matched, other.signaturePresent, other.computedSha256, other.error);
}

bool PluginRpcRequest::operator==(const PluginRpcRequest &other) const {
    return std::tie(id, method, params) == std::tie(other.id, other.method, other.params);
}

bool PluginRpcResponse::operator==(const PluginRpcResponse &other) const {
    return std::tie(id, ok, result, errorCode, errorMessage) ==
           std::tie(other.id, other.ok, other.result, other.errorCode, other.errorMessage);
}

QJsonObject pluginManifestToJson(const PluginManifest &manifest) {
    QJsonObject obj;
    obj.insert(QStringLiteral("id"), manifest.id);
    obj.insert(QStringLiteral("name"), manifest.name);
    obj.insert(QStringLiteral("version"), manifest.version);
    obj.insert(QStringLiteral("author"), manifest.author);
    obj.insert(QStringLiteral("description"), manifest.description);
    obj.insert(QStringLiteral("apiVersion"), manifest.apiVersion);
    obj.insert(QStringLiteral("executableRelPath"), manifest.executableRelPath);

    QJsonArray argsArr;
    for (const QString &arg : manifest.arguments)
        argsArr.append(arg);
    obj.insert(QStringLiteral("arguments"), argsArr);

    QJsonArray epsArr;
    for (const PluginExtensionPoint point : manifest.extensionPoints)
        epsArr.append(pluginExtensionPointKey(point));
    obj.insert(QStringLiteral("extensionPoints"), epsArr);

    obj.insert(QStringLiteral("packageSha256"), manifest.packageSha256);
    obj.insert(QStringLiteral("ed25519SignatureHex"), manifest.ed25519SignatureHex);
    obj.insert(QStringLiteral("enabled"), manifest.enabled);
    return obj;
}

PluginManifest parsePluginManifest(const QByteArray &jsonBytes, QString *error) {
    if (error)
        error->clear();

    if (jsonBytes.size() > kMaxManifestBytes) {
        if (error)
            *error = QStringLiteral("插件清单体积超过 2 MiB 上限");
        return {};
    }

    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error) {
            *error = parseError.error != QJsonParseError::NoError
                         ? quesail::trText(QStringLiteral("插件清单 JSON 解析失败：%1")).arg(parseError.errorString())
                         : QStringLiteral("插件清单根节点必须为 JSON 对象");
        }
        return {};
    }

    return parsePluginManifestObject(doc.object(), error);
}

bool isPluginApiCompatible(int apiVersion, int hostApiVersion) {
    return apiVersion > 0 && hostApiVersion > 0 && apiVersion == hostApiVersion;
}

PluginVerificationResult verifyPluginPackage(const QString &pluginDir, bool requireSignature) {
    return verifyPluginPackageInternal(pluginDir, requireSignature, nullptr);
}

bool Ed25519KeyPair::operator==(const Ed25519KeyPair &other) const {
    return std::tie(publicKeyHex, privateKeyHex) == std::tie(other.publicKeyHex, other.privateKeyHex);
}

bool PluginTrustPolicy::operator==(const PluginTrustPolicy &other) const {
    return std::tie(requireCryptographicSignature, trustedPublicKeysHex, revokedPluginIds, revokedPublisherKeysHex) ==
           std::tie(other.requireCryptographicSignature, other.trustedPublicKeysHex, other.revokedPluginIds,
                    other.revokedPublisherKeysHex);
}

Ed25519KeyPair generateEd25519KeyPair() {
    Ed25519KeyPair pair;
#ifdef QUESAIL_HAS_OPENSSL_ED25519
    EVP_PKEY_CTX *pctx = EVP_PKEY_CTX_new_id(EVP_PKEY_ED25519, nullptr);
    if (!pctx)
        return pair;
    auto pctxGuard = qScopeGuard([&] { EVP_PKEY_CTX_free(pctx); });

    if (EVP_PKEY_keygen_init(pctx) != 1)
        return pair;

    EVP_PKEY *pkey = nullptr;
    if (EVP_PKEY_keygen(pctx, &pkey) != 1 || !pkey)
        return pair;
    auto pkeyGuard = qScopeGuard([&] { EVP_PKEY_free(pkey); });

    unsigned char pubBuf[32] = {};
    unsigned char privBuf[32] = {};
    auto privCleanse = qScopeGuard([&] { OPENSSL_cleanse(privBuf, sizeof(privBuf)); });
    size_t pubLen = sizeof(pubBuf);
    size_t privLen = sizeof(privBuf);
    if (EVP_PKEY_get_raw_public_key(pkey, pubBuf, &pubLen) != 1 || pubLen != 32)
        return pair;
    if (EVP_PKEY_get_raw_private_key(pkey, privBuf, &privLen) != 1 || privLen != 32)
        return pair;

    pair.publicKeyHex =
        QString::fromLatin1(QByteArray(reinterpret_cast<const char *>(pubBuf), static_cast<int>(pubLen)).toHex())
            .toLower();
    pair.privateKeyHex =
        QString::fromLatin1(QByteArray(reinterpret_cast<const char *>(privBuf), static_cast<int>(privLen)).toHex())
            .toLower();
#endif
    return pair;
}

QString signEd25519Hex(const QByteArray &message, const QString &privateKeyHex, QString *error) {
    if (error)
        error->clear();

    const QString trimmedKey = privateKeyHex.trimmed();
    if (!isValidHexOfBytes(trimmedKey, 32)) {
        if (error)
            *error = QStringLiteral("Ed25519 私钥格式无效（需要 32 字节 / 64 位十六进制字符串）");
        return {};
    }

#ifdef QUESAIL_HAS_OPENSSL_ED25519
    QByteArray rawPriv = QByteArray::fromHex(trimmedKey.toLatin1());
    auto privCleanse = qScopeGuard([&] {
        if (!rawPriv.isEmpty())
            OPENSSL_cleanse(rawPriv.data(), static_cast<size_t>(rawPriv.size()));
    });
    if (rawPriv.size() != 32) {
        if (error)
            *error = QStringLiteral("Ed25519 私钥解码长度无效");
        return {};
    }

    EVP_PKEY *pkey = EVP_PKEY_new_raw_private_key(
        EVP_PKEY_ED25519, nullptr,
        reinterpret_cast<const unsigned char *>(rawPriv.constData()),
        static_cast<size_t>(rawPriv.size()));
    if (!pkey) {
        if (error)
            *error = QStringLiteral("无法加载 Ed25519 私钥");
        return {};
    }
    auto pkeyGuard = qScopeGuard([&] { EVP_PKEY_free(pkey); });

    EVP_MD_CTX *mctx = EVP_MD_CTX_new();
    if (!mctx) {
        if (error)
            *error = QStringLiteral("无法创建 Ed25519 签名上下文");
        return {};
    }
    auto mctxGuard = qScopeGuard([&] { EVP_MD_CTX_free(mctx); });

    if (EVP_DigestSignInit(mctx, nullptr, nullptr, nullptr, pkey) != 1) {
        if (error)
            *error = QStringLiteral("初始化 Ed25519 签名失败");
        return {};
    }

    unsigned char sigBuf[64] = {};
    size_t sigLen = sizeof(sigBuf);
    const unsigned char emptyByte = 0;
    const unsigned char *msgPtr =
        message.isEmpty() ? &emptyByte : reinterpret_cast<const unsigned char *>(message.constData());
    if (EVP_DigestSign(mctx, sigBuf, &sigLen, msgPtr, static_cast<size_t>(message.size())) != 1 || sigLen != 64) {
        if (error)
            *error = QStringLiteral("计算 Ed25519 签名失败");
        return {};
    }

    return QString::fromLatin1(QByteArray(reinterpret_cast<const char *>(sigBuf), static_cast<int>(sigLen)).toHex())
        .toLower();
#else
    Q_UNUSED(message);
    if (error)
        *error = QStringLiteral("当前构建未启用 OpenSSL Ed25519 支持");
    return {};
#endif
}

bool verifyEd25519Hex(const QByteArray &message,
                      const QString &signatureHex,
                      const QString &publicKeyHex,
                      QString *error) {
    if (error)
        error->clear();

    const QString trimmedSig = signatureHex.trimmed();
    if (!isValidHexOfBytes(trimmedSig, 64)) {
        if (error)
            *error = QStringLiteral("Ed25519 签名格式无效（需要 64 字节 / 128 位十六进制字符串）");
        return false;
    }

    const QString trimmedKey = publicKeyHex.trimmed();
    if (!isValidHexOfBytes(trimmedKey, 32)) {
        if (error)
            *error = QStringLiteral("Ed25519 公钥格式无效（需要 32 字节 / 64 位十六进制字符串）");
        return false;
    }

#ifdef QUESAIL_HAS_OPENSSL_ED25519
    const QByteArray rawSig = QByteArray::fromHex(trimmedSig.toLatin1());
    const QByteArray rawPub = QByteArray::fromHex(trimmedKey.toLatin1());
    if (rawSig.size() != 64 || rawPub.size() != 32) {
        if (error)
            *error = QStringLiteral("Ed25519 签名或公钥字节长度无效");
        return false;
    }

    EVP_PKEY *pkey = EVP_PKEY_new_raw_public_key(
        EVP_PKEY_ED25519, nullptr,
        reinterpret_cast<const unsigned char *>(rawPub.constData()),
        static_cast<size_t>(rawPub.size()));
    if (!pkey) {
        if (error)
            *error = QStringLiteral("无法加载 Ed25519 公钥");
        return false;
    }
    auto pkeyGuard = qScopeGuard([&] { EVP_PKEY_free(pkey); });

    EVP_MD_CTX *mctx = EVP_MD_CTX_new();
    if (!mctx) {
        if (error)
            *error = QStringLiteral("无法创建 Ed25519 验签上下文");
        return false;
    }
    auto mctxGuard = qScopeGuard([&] { EVP_MD_CTX_free(mctx); });

    if (EVP_DigestVerifyInit(mctx, nullptr, nullptr, nullptr, pkey) != 1) {
        if (error)
            *error = QStringLiteral("初始化 Ed25519 验签失败");
        return false;
    }

    const unsigned char emptyByte = 0;
    const unsigned char *msgPtr =
        message.isEmpty() ? &emptyByte : reinterpret_cast<const unsigned char *>(message.constData());
    const int rc = EVP_DigestVerify(mctx,
                                    reinterpret_cast<const unsigned char *>(rawSig.constData()),
                                    static_cast<size_t>(rawSig.size()),
                                    msgPtr,
                                    static_cast<size_t>(message.size()));
    if (rc != 1) {
        if (error)
            *error = QStringLiteral("Ed25519 数字签名校验不匹配");
        return false;
    }
    return true;
#else
    Q_UNUSED(message);
    if (error)
        *error = QStringLiteral("当前构建未启用 OpenSSL Ed25519 支持");
    return false;
#endif
}

PluginVerificationResult verifyPluginPackageWithTrust(const QString &pluginDir,
                                                      const PluginTrustPolicy &policy) {
    PluginManifest manifest;
    PluginVerificationResult result =
        verifyPluginPackageInternal(pluginDir, policy.requireCryptographicSignature, &manifest);
    if (!result.valid)
        return result;

    for (const QString &revokedId : policy.revokedPluginIds) {
        if (revokedId.trimmed() == manifest.id) {
            result.valid = false;
            result.error = quesail::trText(QStringLiteral("插件已被吊销，禁止加载：%1")).arg(manifest.id);
            return result;
        }
    }

    const QString sigHex = manifest.ed25519SignatureHex.trimmed();
    if (sigHex.isEmpty()) {
        // verifyPluginPackageInternal already enforces missing signature when requireCryptographicSignature is true.
        return result;
    }

    const QByteArray payload =
        (manifest.id + QLatin1Char(':') + manifest.version + QLatin1Char(':') + result.computedSha256).toUtf8();
    const QStringList revokedKeys = normalizeHexList(policy.revokedPublisherKeysHex);
    for (const QString &revokedKey : revokedKeys) {
        if (verifyEd25519Hex(payload, sigHex, revokedKey, nullptr)) {
            result.valid = false;
            result.error = QStringLiteral("插件签名对应的发布者公钥已被吊销");
            return result;
        }
    }

    const QStringList trustedKeys = normalizeHexList(policy.trustedPublicKeysHex);
    QStringList activeTrustedKeys;
    activeTrustedKeys.reserve(trustedKeys.size());
    for (const QString &trustedKey : trustedKeys) {
        if (!revokedKeys.contains(trustedKey))
            activeTrustedKeys.append(trustedKey);
    }

    if (!policy.requireCryptographicSignature && activeTrustedKeys.isEmpty())
        return result;

    if (activeTrustedKeys.isEmpty()) {
        result.valid = false;
        result.error = QStringLiteral("未配置有效的受信任插件发布者公钥");
        return result;
    }

    QString lastVerifyErr;
    for (const QString &pubKey : activeTrustedKeys) {
        if (verifyEd25519Hex(payload, sigHex, pubKey, &lastVerifyErr)) {
            result.valid = true;
            return result;
        }
    }

    result.valid = false;
    result.error = lastVerifyErr.isEmpty() ? QStringLiteral("插件 Ed25519 数字签名未通过受信任公钥验证")
                                           : lastVerifyErr;
    return result;
}

QProcessEnvironment PluginProcessHost::sanitizeEnvironment(const QProcessEnvironment &baseEnv) {
    QProcessEnvironment cleanEnv;
    const QStringList keys = baseEnv.keys();
    for (const QString &key : keys) {
        const QString upperKey = key.toUpper();
        if (isSensitiveEnvKey(upperKey))
            continue;
        if (isAllowedEnvKey(upperKey))
            cleanEnv.insert(key, baseEnv.value(key));
    }
    return cleanEnv;
}

PluginRpcResponse PluginProcessHost::invokeRpc(const PluginManifest &manifest,
                                               const QString &pluginDir,
                                               const PluginRpcRequest &req,
                                               int timeoutMs,
                                               qint64 maxResponseBytes) {
    PluginRpcResponse resp;
    resp.id = req.id;

    if (!manifest.enabled) {
        resp.errorCode = -32001;
        resp.errorMessage = QStringLiteral("插件已被禁用");
        return resp;
    }

    if (!isPluginApiCompatible(manifest.apiVersion, pluginHostApiVersion)) {
        resp.errorCode = -32002;
        resp.errorMessage = quesail::trText(QStringLiteral("插件 API 版本 (%1) 与当前宿主版本 (%2) 不兼容"))
                                .arg(manifest.apiVersion)
                                .arg(pluginHostApiVersion);
        return resp;
    }

    QString rootCanonical;
    QString exeCanonical;
    QString pathError;
    if (!resolveSafeExecutablePath(pluginDir, manifest.executableRelPath, rootCanonical, exeCanonical, &pathError)) {
        resp.errorCode = -32003;
        resp.errorMessage = pathError;
        return resp;
    }

    const int boundedTimeoutMs = qBound(50, timeoutMs, 300000);
    const qint64 boundedMaxBytes = qBound<qint64>(qint64(256), maxResponseBytes, qint64(16 * 1024 * 1024));

    QProcess process;
    process.setWorkingDirectory(rootCanonical);
    process.setProcessEnvironment(sanitizeEnvironment(QProcessEnvironment::systemEnvironment()));
    process.setProcessChannelMode(QProcess::SeparateChannels);

    QElapsedTimer timer;
    timer.start();

    process.start(exeCanonical, manifest.arguments, QIODevice::ReadWrite);
    if (!process.waitForStarted(qMin(boundedTimeoutMs, 3000))) {
        resp.errorCode = -32004;
        resp.errorMessage = quesail::trText(QStringLiteral("启动插件进程失败：%1")).arg(process.errorString());
        return resp;
    }

    const QByteArray requestFrame = encodePluginRpcRequest(req);
    if (process.write(requestFrame) != requestFrame.size()) {
        process.kill();
        process.waitForFinished(500);
        resp.errorCode = -32005;
        resp.errorMessage = QStringLiteral("向插件进程写入 JSON-RPC 请求失败");
        return resp;
    }
    const qint64 writeWaitMs = qMax<qint64>(1, boundedTimeoutMs - timer.elapsed());
    process.waitForBytesWritten(static_cast<int>(qMin<qint64>(writeWaitMs, 1000)));
    process.closeWriteChannel();

    QByteArray stdoutBuf;
    QByteArray firstLine;
    bool gotLine = false;

    while (true) {
        const QByteArray chunk = process.readAllStandardOutput();
        if (!chunk.isEmpty()) {
            stdoutBuf.append(chunk);
            const int nlIdx = stdoutBuf.indexOf('\n');
            if (nlIdx >= 0) {
                if (nlIdx > boundedMaxBytes) {
                    process.kill();
                    process.waitForFinished(500);
                    resp.errorCode = -32006;
                    resp.errorMessage = QStringLiteral("插件 JSON-RPC 响应超过最大字节限制");
                    return resp;
                }
                firstLine = stdoutBuf.left(nlIdx);
                gotLine = true;
                break;
            }
            if (stdoutBuf.size() > boundedMaxBytes) {
                process.kill();
                process.waitForFinished(500);
                resp.errorCode = -32006;
                resp.errorMessage = QStringLiteral("插件 JSON-RPC 响应超过最大字节限制");
                return resp;
            }
        }

        if (process.state() == QProcess::NotRunning) {
            const QByteArray tail = process.readAllStandardOutput();
            if (!tail.isEmpty())
                stdoutBuf.append(tail);
            if (stdoutBuf.size() > boundedMaxBytes) {
                resp.errorCode = -32006;
                resp.errorMessage = QStringLiteral("插件 JSON-RPC 响应超过最大字节限制");
                return resp;
            }
            const int nlIdx = stdoutBuf.indexOf('\n');
            firstLine = nlIdx >= 0 ? stdoutBuf.left(nlIdx) : stdoutBuf;
            gotLine = !firstLine.trimmed().isEmpty();
            break;
        }

        const qint64 remainingMs = boundedTimeoutMs - timer.elapsed();
        if (remainingMs <= 0) {
            process.kill();
            process.waitForFinished(1000);
            resp.errorCode = -32007;
            resp.errorMessage = QStringLiteral("插件进程执行超时");
            return resp;
        }

        process.waitForReadyRead(static_cast<int>(qMin<qint64>(remainingMs, 100)));
    }

    if (process.state() != QProcess::NotRunning) {
        const qint64 remainingMs = qMax<qint64>(1, boundedTimeoutMs - timer.elapsed());
        if (!process.waitForFinished(static_cast<int>(qMin<qint64>(remainingMs, 500)))) {
            process.kill();
            process.waitForFinished(500);
        }
    }

    if (!gotLine || firstLine.trimmed().isEmpty()) {
        const QByteArray stderrTail = process.readAllStandardError().left(4096).trimmed();
        if (process.exitStatus() == QProcess::CrashExit) {
            resp.errorCode = -32008;
            resp.errorMessage = QStringLiteral("插件进程异常崩溃");
            return resp;
        }
        resp.errorCode = -32009;
        resp.errorMessage = stderrTail.isEmpty()
                                ? QStringLiteral("插件进程未返回有效的 JSON-RPC 响应")
                                : quesail::trText(QStringLiteral("插件进程未返回有效响应：%1"))
                                      .arg(QString::fromUtf8(stderrTail));
        return resp;
    }

    QString parseError;
    PluginRpcResponse decoded = decodePluginRpcResponse(firstLine, &parseError);
    if (!parseError.isEmpty()) {
        resp.errorCode = -32700;
        resp.errorMessage = parseError;
        return resp;
    }
    if (decoded.id != req.id) {
        resp.errorCode = -32603;
        resp.errorMessage = quesail::trText(QStringLiteral("JSON-RPC 响应 id (%1) 与请求 id (%2) 不匹配"))
                                .arg(decoded.id)
                                .arg(req.id);
        return resp;
    }

    return decoded;
}

QByteArray encodePluginRpcRequest(const PluginRpcRequest &req) {
    QJsonObject obj;
    obj.insert(QStringLiteral("jsonrpc"), QStringLiteral("2.0"));
    obj.insert(QStringLiteral("id"), req.id);
    obj.insert(QStringLiteral("method"), req.method);
    obj.insert(QStringLiteral("params"), req.params);

    QByteArray frame = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    frame.append('\n');
    return frame;
}

PluginRpcResponse decodePluginRpcResponse(const QByteArray &jsonBytes, QString *parseError) {
    if (parseError)
        parseError->clear();

    PluginRpcResponse response;
    if (jsonBytes.size() > kMaxRpcBytes) {
        if (parseError)
            *parseError = QStringLiteral("JSON-RPC 响应帧超过 4 MiB 上限");
        return response;
    }

    const QByteArray trimmed = jsonBytes.trimmed();
    if (trimmed.isEmpty()) {
        if (parseError)
            *parseError = QStringLiteral("JSON-RPC 响应为空");
        return response;
    }

    QJsonParseError jsonErr;
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed, &jsonErr);
    if (jsonErr.error != QJsonParseError::NoError || !doc.isObject()) {
        if (parseError) {
            *parseError = jsonErr.error != QJsonParseError::NoError
                              ? quesail::trText(QStringLiteral("JSON-RPC 响应解析失败：%1")).arg(jsonErr.errorString())
                              : QStringLiteral("JSON-RPC 响应必须为 JSON 对象");
        }
        return response;
    }

    const QJsonObject obj = doc.object();
    if (obj.value(QStringLiteral("jsonrpc")).toString() != QLatin1String("2.0")) {
        if (parseError)
            *parseError = QStringLiteral("JSON-RPC 协议版本必须为 2.0");
        return response;
    }

    qint64 rpcId = 0;
    if (!parseStrictInt64(obj.value(QStringLiteral("id")), rpcId)) {
        if (parseError)
            *parseError = QStringLiteral("JSON-RPC 响应缺少有效的整数 id");
        return response;
    }
    response.id = rpcId;

    const bool hasError = obj.contains(QStringLiteral("error")) && !obj.value(QStringLiteral("error")).isNull();
    const bool hasResult = obj.contains(QStringLiteral("result"));

    if (hasError) {
        const QJsonValue errVal = obj.value(QStringLiteral("error"));
        if (!errVal.isObject()) {
            if (parseError)
                *parseError = QStringLiteral("JSON-RPC error 字段必须为对象");
            return {};
        }
        const QJsonObject errObj = errVal.toObject();
        int errCode = 0;
        if (!parseStrictInt(errObj.value(QStringLiteral("code")), errCode)) {
            if (parseError)
                *parseError = QStringLiteral("JSON-RPC error.code 必须为整数");
            return {};
        }
        response.ok = false;
        response.errorCode = errCode;
        response.errorMessage = errObj.value(QStringLiteral("message")).toString();
        return response;
    }

    if (hasResult) {
        response.ok = true;
        response.result = obj.value(QStringLiteral("result"));
        return response;
    }

    if (parseError)
        *parseError = QStringLiteral("JSON-RPC 响应既不包含 result 也不包含 error");
    return {};
}

bool loadInstalledPlugins(const QString &registryJsonPath, QVector<PluginManifest> &out, QString *error) {
    out.clear();
    if (error)
        error->clear();

    if (registryJsonPath.trimmed().isEmpty()) {
        if (error)
            *error = QStringLiteral("插件注册表路径为空");
        return false;
    }

    const QFileInfo info(registryJsonPath);
    if (!info.exists())
        return true;
    if (!info.isFile()) {
        if (error)
            *error = quesail::trText(QStringLiteral("插件注册表路径不是有效文件：%1")).arg(registryJsonPath);
        return false;
    }
    if (info.size() > kMaxRegistryBytes) {
        if (error)
            *error = QStringLiteral("插件注册表文件超过 16 MiB 上限");
        return false;
    }

    QFile file(registryJsonPath);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = quesail::trText(QStringLiteral("无法打开插件注册表：%1")).arg(file.errorString());
        return false;
    }

    QJsonParseError jsonErr;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &jsonErr);
    if (jsonErr.error != QJsonParseError::NoError) {
        if (error)
            *error = quesail::trText(QStringLiteral("插件注册表 JSON 解析失败：%1")).arg(jsonErr.errorString());
        return false;
    }

    QJsonArray items;
    if (doc.isArray()) {
        items = doc.array();
    } else if (doc.isObject()) {
        const QJsonObject root = doc.object();
        const QJsonValue pluginsVal = root.value(QStringLiteral("plugins"));
        if (!pluginsVal.isUndefined() && !pluginsVal.isArray()) {
            if (error)
                *error = QStringLiteral("插件注册表 plugins 字段必须为数组");
            return false;
        }
        items = pluginsVal.toArray();
    } else {
        if (error)
            *error = QStringLiteral("插件注册表格式无效");
        return false;
    }

    QVector<PluginManifest> parsed;
    parsed.reserve(items.size());
    for (int i = 0; i < items.size(); ++i) {
        if (!items.at(i).isObject()) {
            if (error)
                *error = quesail::trText(QStringLiteral("插件注册表第 %1 项不是有效对象")).arg(i + 1);
            return false;
        }
        QString entryError;
        const PluginManifest m = parsePluginManifestObject(items.at(i).toObject(), &entryError);
        if (!entryError.isEmpty()) {
            if (error)
                *error = quesail::trText(QStringLiteral("插件注册表第 %1 项无效：%2")).arg(i + 1).arg(entryError);
            return false;
        }
        parsed.append(m);
    }

    out = std::move(parsed);
    return true;
}

bool saveInstalledPlugins(const QString &registryJsonPath, const QVector<PluginManifest> &plugins, QString *error) {
    if (error)
        error->clear();

    if (registryJsonPath.trimmed().isEmpty()) {
        if (error)
            *error = QStringLiteral("插件注册表路径为空");
        return false;
    }

    const QFileInfo info(registryJsonPath);
    const QString parentPath = info.absolutePath();
    if (!parentPath.isEmpty() && !QDir().mkpath(parentPath)) {
        if (error)
            *error = quesail::trText(QStringLiteral("无法创建插件注册表目录：%1")).arg(parentPath);
        return false;
    }

    QJsonArray arr;
    for (const PluginManifest &m : plugins)
        arr.append(pluginManifestToJson(m));

    QJsonObject root;
    root.insert(QStringLiteral("formatVersion"), 1);
    root.insert(QStringLiteral("plugins"), arr);

    const QByteArray bytes = QJsonDocument(root).toJson(QJsonDocument::Indented);
    QSaveFile file(registryJsonPath);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error)
            *error = quesail::trText(QStringLiteral("无法写入插件注册表：%1")).arg(file.errorString());
        return false;
    }
    if (file.write(bytes) != bytes.size() || !file.commit()) {
        if (error)
            *error = quesail::trText(QStringLiteral("保存插件注册表失败：%1")).arg(file.errorString());
        return false;
    }
    return true;
}

} // namespace quesail
