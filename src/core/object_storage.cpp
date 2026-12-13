#include "quesail/object_storage.hpp"
#include "quesail/types.hpp"

#include <QCryptographicHash>
#include <QMessageAuthenticationCode>
#include <QUuid>
#include <QXmlStreamReader>
#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {

QByteArray hmacSha256(const QByteArray &key, const QByteArray &message) {
    return QMessageAuthenticationCode::hash(message, key, QCryptographicHash::Sha256);
}

QByteArray encodeS3Segment(const QString &text, bool keepSlash) {
    QByteArray out;
    const QByteArray utf8 = text.toUtf8();
    out.reserve(utf8.size() * 3);
    for (unsigned char ch : utf8) {
        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
            (ch >= '0' && ch <= '9') || ch == '_' || ch == '-' || ch == '~' ||
            ch == '.' || (keepSlash && ch == '/')) {
            out.append(char(ch));
        } else {
            out.append('%');
            static constexpr char hex[] = "0123456789ABCDEF";
            out.append(hex[(ch >> 4) & 0xF]);
            out.append(hex[ch & 0xF]);
        }
    }
    return out;
}

QString stripSchemeAndSlash(QString endpoint, bool *inferredTls, bool *hadScheme) {
    endpoint = endpoint.trimmed();
    if (hadScheme) *hadScheme = false;
    if (endpoint.startsWith(QStringLiteral("https://"), Qt::CaseInsensitive)) {
        if (inferredTls) *inferredTls = true;
        if (hadScheme) *hadScheme = true;
        endpoint = endpoint.mid(8);
    } else if (endpoint.startsWith(QStringLiteral("http://"), Qt::CaseInsensitive)) {
        if (inferredTls) *inferredTls = false;
        if (hadScheme) *hadScheme = true;
        endpoint = endpoint.mid(7);
    }
    while (endpoint.endsWith('/'))
        endpoint.chop(1);
    return endpoint;
}

} // namespace

QString objectStorageProviderName(ObjectStorageProvider provider) {
    switch (provider) {
    case ObjectStorageProvider::AmazonS3: return QStringLiteral("Amazon S3");
    case ObjectStorageProvider::AliyunOss: return QStringLiteral("阿里云 OSS");
    case ObjectStorageProvider::TencentCos: return QStringLiteral("腾讯云 COS");
    case ObjectStorageProvider::MinIo: return QStringLiteral("MinIO");
    case ObjectStorageProvider::QiniuKodo: return QStringLiteral("七牛云 Kodo");
    case ObjectStorageProvider::CustomS3: return QStringLiteral("自定义 S3");
    }
    return QStringLiteral("自定义 S3");
}

QString objectStorageProviderKey(ObjectStorageProvider provider) {
    switch (provider) {
    case ObjectStorageProvider::AmazonS3: return QStringLiteral("s3");
    case ObjectStorageProvider::AliyunOss: return QStringLiteral("oss");
    case ObjectStorageProvider::TencentCos: return QStringLiteral("cos");
    case ObjectStorageProvider::MinIo: return QStringLiteral("minio");
    case ObjectStorageProvider::QiniuKodo: return QStringLiteral("qiniu");
    case ObjectStorageProvider::CustomS3: return QStringLiteral("custom-s3");
    }
    return QStringLiteral("custom-s3");
}

ObjectStorageProvider objectStorageProviderFromKey(const QString &key) {
    const auto normalized = key.trimmed().toLower();
    if (normalized == QStringLiteral("s3")) return ObjectStorageProvider::AmazonS3;
    if (normalized == QStringLiteral("oss")) return ObjectStorageProvider::AliyunOss;
    if (normalized == QStringLiteral("cos")) return ObjectStorageProvider::TencentCos;
    if (normalized == QStringLiteral("minio")) return ObjectStorageProvider::MinIo;
    if (normalized == QStringLiteral("qiniu")) return ObjectStorageProvider::QiniuKodo;
    return ObjectStorageProvider::CustomS3;
}

QString objectStorageDefaultEndpointHint(ObjectStorageProvider provider) {
    switch (provider) {
    case ObjectStorageProvider::AmazonS3: return QStringLiteral("s3.us-east-1.amazonaws.com");
    case ObjectStorageProvider::AliyunOss: return QStringLiteral("oss-cn-hangzhou.aliyuncs.com");
    case ObjectStorageProvider::TencentCos: return QStringLiteral("cos.ap-guangzhou.myqcloud.com");
    case ObjectStorageProvider::MinIo: return QStringLiteral("127.0.0.1:9000");
    case ObjectStorageProvider::QiniuKodo: return QStringLiteral("s3.cn-east-1.qiniucs.com");
    case ObjectStorageProvider::CustomS3: return QStringLiteral("s3.example.internal");
    }
    return {};
}

QString objectStorageDefaultRegion(ObjectStorageProvider provider) {
    switch (provider) {
    case ObjectStorageProvider::AmazonS3: return QStringLiteral("us-east-1");
    case ObjectStorageProvider::AliyunOss: return QStringLiteral("cn-hangzhou");
    case ObjectStorageProvider::TencentCos: return QStringLiteral("ap-guangzhou");
    case ObjectStorageProvider::QiniuKodo: return QStringLiteral("cn-east-1");
    case ObjectStorageProvider::MinIo:
    case ObjectStorageProvider::CustomS3:
        return QStringLiteral("us-east-1");
    }
    return QStringLiteral("us-east-1");
}

ObjectStorageProvider objectStorageProviderForKind(DatabaseKind kind) {
    switch (kind) {
    case DatabaseKind::AliyunOss: return ObjectStorageProvider::AliyunOss;
    case DatabaseKind::TencentCos: return ObjectStorageProvider::TencentCos;
    case DatabaseKind::QiniuKodo: return ObjectStorageProvider::QiniuKodo;
    case DatabaseKind::AmazonS3:
    default:
        return ObjectStorageProvider::AmazonS3;
    }
}

ObjectStorageProfile objectStorageProfileFromConnection(const ConnectionProfile &conn) {
    ObjectStorageProfile profile;
    profile.id = conn.id;
    profile.name = conn.name;
    profile.provider = objectStorageProviderForKind(conn.driver);
    QString endpoint = conn.host.trimmed();
    if (!endpoint.isEmpty() && conn.port > 0 && conn.port != 443 && conn.port != 80 && !endpoint.contains(':'))
        endpoint += QLatin1Char(':') + QString::number(conn.port);
    profile.endpoint = endpoint;
    profile.region = conn.objectStorage.region.trimmed().isEmpty()
        ? objectStorageDefaultRegion(profile.provider)
        : conn.objectStorage.region.trimmed();
    profile.bucket = conn.objectStorage.bucket.trimmed();
    profile.accessKeyId = conn.user.trimmed();
    profile.secretAccessKey = conn.password;
    profile.pathStyle = conn.objectStorage.pathStyle;
    profile.useTls = conn.tls;
    return profile;
}

QJsonObject objectStorageProfileJson(const ObjectStorageProfile &profile) {
    return QJsonObject{
        {QStringLiteral("id"), profile.id},
        {QStringLiteral("name"), profile.name},
        {QStringLiteral("provider"), objectStorageProviderKey(profile.provider)},
        {QStringLiteral("endpoint"), profile.endpoint},
        {QStringLiteral("region"), profile.region},
        {QStringLiteral("bucket"), profile.bucket},
        {QStringLiteral("accessKeyId"), profile.accessKeyId},
        {QStringLiteral("pathStyle"), profile.pathStyle},
        {QStringLiteral("useTls"), profile.useTls},
    };
}

ObjectStorageProfile readObjectStorageProfile(const QJsonObject &json) {
    ObjectStorageProfile p;
    p.id = json.value(QStringLiteral("id")).toString();
    if (p.id.isEmpty())
        p.id = QUuid::createUuid().toString(QUuid::Id128);
    p.name = json.value(QStringLiteral("name")).toString();
    p.provider = objectStorageProviderFromKey(json.value(QStringLiteral("provider")).toString());
    p.endpoint = json.value(QStringLiteral("endpoint")).toString().trimmed();
    p.region = json.value(QStringLiteral("region")).toString(QStringLiteral("us-east-1")).trimmed();
    p.bucket = json.value(QStringLiteral("bucket")).toString().trimmed();
    p.accessKeyId = json.value(QStringLiteral("accessKeyId")).toString().trimmed();
    p.pathStyle = json.value(QStringLiteral("pathStyle")).toBool(p.provider == ObjectStorageProvider::MinIo);
    p.useTls = json.value(QStringLiteral("useTls")).toBool(true);
    return p;
}

SignedS3Request signS3Request(const ObjectStorageProfile &profile,
                              const QByteArray &method,
                              const QString &bucket,
                              const QString &objectKey,
                              const QMap<QString, QString> &queryParams,
                              const QByteArray &payload,
                              const QByteArray &contentType,
                              const QDateTime &utcTimestamp) {
    bool inferredTls = profile.useTls;
    bool hadScheme = false;
    const QString cleanHost = stripSchemeAndSlash(profile.endpoint, &inferredTls, &hadScheme);
    if (cleanHost.isEmpty() || cleanHost.contains('/'))
        throw std::runtime_error("请输入有效的对象存储 Endpoint（例如 127.0.0.1:9000 或 oss-cn-hangzhou.aliyuncs.com）");

    const QString accessKey = profile.accessKeyId.trimmed();
    const QString secretKey = profile.secretAccessKey;
    if (accessKey.isEmpty() || secretKey.isEmpty())
        throw std::runtime_error("请先填写 Access Key ID 与 Secret Access Key");

    const QString region = profile.region.trimmed().isEmpty()
        ? QStringLiteral("us-east-1")
        : profile.region.trimmed();
    const bool useTls = hadScheme ? inferredTls : profile.useTls;
    const QString scheme = useTls ? QStringLiteral("https") : QStringLiteral("http");

    QString cleanBucket = bucket.trimmed();
    QString cleanKey = objectKey;
    while (cleanKey.startsWith('/'))
        cleanKey = cleanKey.mid(1);

    const bool virtualHost = !profile.pathStyle && !cleanBucket.isEmpty();
    const QString authority = virtualHost ? (cleanBucket + '.' + cleanHost) : cleanHost;

    QString pathString = QStringLiteral("/");
    if (!cleanBucket.isEmpty()) {
        if (!virtualHost) {
            pathString += QString::fromLatin1(encodeS3Segment(cleanBucket, false));
            if (!cleanKey.isEmpty())
                pathString += '/' + QString::fromLatin1(encodeS3Segment(cleanKey, true));
        } else if (!cleanKey.isEmpty()) {
            pathString += QString::fromLatin1(encodeS3Segment(cleanKey, true));
        }
    }

    QVector<QPair<QByteArray, QByteArray>> encodedQuery;
    encodedQuery.reserve(queryParams.size());
    for (auto it = queryParams.cbegin(); it != queryParams.cend(); ++it)
        encodedQuery.append({encodeS3Segment(it.key(), false), encodeS3Segment(it.value(), false)});
    std::sort(encodedQuery.begin(), encodedQuery.end(), [](const auto &a, const auto &b) {
        return a.first == b.first ? a.second < b.second : a.first < b.first;
    });
    QByteArray canonicalQuery;
    for (qsizetype i = 0; i < encodedQuery.size(); ++i) {
        if (i > 0) canonicalQuery += '&';
        canonicalQuery += encodedQuery[i].first + '=' + encodedQuery[i].second;
    }

    const QDateTime now = (utcTimestamp.isValid() ? utcTimestamp : QDateTime::currentDateTimeUtc()).toUTC();
    const QByteArray amzDate = now.toString(QStringLiteral("yyyyMMdd'T'HHmmss'Z'")).toLatin1();
    const QByteArray dateStamp = now.toString(QStringLiteral("yyyyMMdd")).toLatin1();
    const QByteArray payloadHash = QCryptographicHash::hash(payload, QCryptographicHash::Sha256).toHex();
    const QByteArray hostHeader = authority.toUtf8();

    QMap<QByteArray, QByteArray> headersToSign;
    headersToSign.insert("host", hostHeader);
    headersToSign.insert("x-amz-content-sha256", payloadHash);
    headersToSign.insert("x-amz-date", amzDate);
    if (!contentType.isEmpty())
        headersToSign.insert("content-type", contentType.trimmed());

    QByteArray canonicalHeaders;
    QByteArray signedHeaders;
    for (auto it = headersToSign.cbegin(); it != headersToSign.cend(); ++it) {
        canonicalHeaders += it.key() + ':' + it.value() + '\n';
        if (!signedHeaders.isEmpty()) signedHeaders += ';';
        signedHeaders += it.key();
    }

    const QByteArray canonicalRequest =
        method.toUpper() + '\n' +
        pathString.toUtf8() + '\n' +
        canonicalQuery + '\n' +
        canonicalHeaders + '\n' +
        signedHeaders + '\n' +
        payloadHash;

    const QByteArray scope = dateStamp + '/' + region.toUtf8() + "/s3/aws4_request";
    const QByteArray stringToSign =
        "AWS4-HMAC-SHA256\n" +
        amzDate + '\n' +
        scope + '\n' +
        QCryptographicHash::hash(canonicalRequest, QCryptographicHash::Sha256).toHex();

    const QByteArray kDate = hmacSha256("AWS4" + secretKey.toUtf8(), dateStamp);
    const QByteArray kRegion = hmacSha256(kDate, region.toUtf8());
    const QByteArray kService = hmacSha256(kRegion, "s3");
    const QByteArray kSigning = hmacSha256(kService, "aws4_request");
    const QByteArray signature = hmacSha256(kSigning, stringToSign).toHex();

    const QByteArray authorization =
        "AWS4-HMAC-SHA256 Credential=" + accessKey.toUtf8() + '/' + scope +
        ", SignedHeaders=" + signedHeaders +
        ", Signature=" + signature;

    QString fullUrl = scheme + QStringLiteral("://") + authority + pathString;
    if (!canonicalQuery.isEmpty())
        fullUrl += '?' + QString::fromLatin1(canonicalQuery);

    SignedS3Request result;
    result.url = QUrl(fullUrl, QUrl::StrictMode);
    result.headers = headersToSign;
    result.headers.insert("authorization", authorization);
    return result;
}

QVector<ObjectStorageBucket> parseS3BucketsXml(const QByteArray &xml) {
    QVector<ObjectStorageBucket> buckets;
    QXmlStreamReader reader(xml);
    while (!reader.atEnd()) {
        reader.readNext();
        if (reader.isStartElement() && reader.name() == QStringLiteral("Bucket")) {
            ObjectStorageBucket b;
            while (!reader.atEnd()) {
                reader.readNext();
                if (reader.isEndElement() && reader.name() == QStringLiteral("Bucket"))
                    break;
                if (!reader.isStartElement())
                    continue;
                if (reader.name() == QStringLiteral("Name"))
                    b.name = reader.readElementText().trimmed();
                else if (reader.name() == QStringLiteral("CreationDate"))
                    b.createdAt = reader.readElementText().trimmed();
            }
            if (!b.name.isEmpty())
                buckets.append(std::move(b));
        }
    }
    return buckets;
}

ObjectStorageListResult parseS3ListObjectsV2Xml(const QByteArray &xml, const QString &prefix) {
    ObjectStorageListResult out;
    const QString cleanPrefix = normalizeObjectStoragePrefix(prefix);
    QXmlStreamReader reader(xml);
    while (!reader.atEnd()) {
        reader.readNext();
        if (!reader.isStartElement())
            continue;
        const auto tag = reader.name();
        if (tag == QStringLiteral("IsTruncated")) {
            out.truncated = reader.readElementText().trimmed().compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0;
        } else if (tag == QStringLiteral("NextContinuationToken")) {
            out.nextContinuationToken = reader.readElementText().trimmed();
        } else if (tag == QStringLiteral("CommonPrefixes")) {
            QString folderPrefix;
            while (!reader.atEnd()) {
                reader.readNext();
                if (reader.isEndElement() && reader.name() == QStringLiteral("CommonPrefixes"))
                    break;
                if (reader.isStartElement() && reader.name() == QStringLiteral("Prefix"))
                    folderPrefix = reader.readElementText();
            }
            if (!folderPrefix.isEmpty()) {
                ObjectStorageEntry entry;
                entry.key = folderPrefix;
                entry.displayName = folderPrefix.startsWith(cleanPrefix)
                    ? folderPrefix.mid(cleanPrefix.size())
                    : folderPrefix;
                while (entry.displayName.endsWith('/'))
                    entry.displayName.chop(1);
                entry.folder = true;
                out.entries.append(std::move(entry));
            }
        } else if (tag == QStringLiteral("Contents")) {
            ObjectStorageEntry entry;
            while (!reader.atEnd()) {
                reader.readNext();
                if (reader.isEndElement() && reader.name() == QStringLiteral("Contents"))
                    break;
                if (!reader.isStartElement())
                    continue;
                const auto field = reader.name();
                if (field == QStringLiteral("Key"))
                    entry.key = reader.readElementText();
                else if (field == QStringLiteral("Size"))
                    entry.size = reader.readElementText().toLongLong();
                else if (field == QStringLiteral("LastModified"))
                    entry.lastModified = reader.readElementText().trimmed();
                else if (field == QStringLiteral("ETag")) {
                    entry.etag = reader.readElementText().trimmed();
                    if (entry.etag.startsWith('"') && entry.etag.endsWith('"') && entry.etag.size() >= 2)
                        entry.etag = entry.etag.mid(1, entry.etag.size() - 2);
                }
            }
            if (!entry.key.isEmpty() && entry.key != cleanPrefix) {
                entry.displayName = entry.key.startsWith(cleanPrefix)
                    ? entry.key.mid(cleanPrefix.size())
                    : entry.key;
                out.entries.append(std::move(entry));
            }
        }
    }
    return out;
}

QString normalizeObjectStoragePrefix(const QString &prefix) {
    QString clean = prefix.trimmed();
    while (clean.startsWith('/'))
        clean = clean.mid(1);
    if (!clean.isEmpty() && !clean.endsWith('/'))
        clean += '/';
    return clean;
}

QString parentObjectStoragePrefix(const QString &prefix) {
    QString clean = normalizeObjectStoragePrefix(prefix);
    if (clean.isEmpty())
        return {};
    clean.chop(1);
    const auto slash = clean.lastIndexOf('/');
    return slash < 0 ? QString{} : clean.left(slash + 1);
}

} // namespace quesail
