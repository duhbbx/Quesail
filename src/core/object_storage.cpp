// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/object_storage.hpp"
#include "quesail/i18n.hpp"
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
    out.reserve(int(utf8.size()) * 3);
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

QByteArray buildCanonicalQuery(const QMap<QString, QString> &queryParams) {
    QVector<QPair<QByteArray, QByteArray>> encodedQuery;
    encodedQuery.reserve(int(queryParams.size()));
    for (auto it = queryParams.cbegin(); it != queryParams.cend(); ++it)
        encodedQuery.append({encodeS3Segment(it.key(), false), encodeS3Segment(it.value(), false)});
    std::sort(encodedQuery.begin(), encodedQuery.end(), [](const auto &a, const auto &b) {
        return a.first == b.first ? a.second < b.second : a.first < b.first;
    });
    QByteArray canonicalQuery;
    for (int i = 0; i < int(encodedQuery.size()); ++i) {
        if (i > 0) canonicalQuery += '&';
        canonicalQuery += encodedQuery.at(i).first + '=' + encodedQuery.at(i).second;
    }
    return canonicalQuery;
}

void resolveS3Target(const ObjectStorageProfile &profile,
                     const QString &bucket,
                     const QString &objectKey,
                     QString *schemeOut,
                     QString *authorityOut,
                     QString *pathOut) {
    bool inferredTls = profile.useTls;
    bool hadScheme = false;
    const QString cleanHost = stripSchemeAndSlash(profile.endpoint, &inferredTls, &hadScheme);
    if (cleanHost.isEmpty() || cleanHost.contains('/'))
        throw std::runtime_error("请输入有效的对象存储 Endpoint（例如 127.0.0.1:9000 或 oss-cn-hangzhou.aliyuncs.com）");

    const bool useTls = hadScheme ? inferredTls : profile.useTls;
    *schemeOut = useTls ? QStringLiteral("https") : QStringLiteral("http");

    const QString cleanBucket = bucket.trimmed();
    QString cleanKey = objectKey;
    while (cleanKey.startsWith('/'))
        cleanKey = cleanKey.mid(1);

    const bool virtualHost = !profile.pathStyle && !cleanBucket.isEmpty();
    *authorityOut = virtualHost ? (cleanBucket + QLatin1Char('.') + cleanHost) : cleanHost;

    QString pathString = QStringLiteral("/");
    if (!cleanBucket.isEmpty()) {
        if (!virtualHost) {
            pathString += QString::fromLatin1(encodeS3Segment(cleanBucket, false));
            if (!cleanKey.isEmpty())
                pathString += QLatin1Char('/') + QString::fromLatin1(encodeS3Segment(cleanKey, true));
        } else if (!cleanKey.isEmpty()) {
            pathString += QString::fromLatin1(encodeS3Segment(cleanKey, true));
        }
    }
    *pathOut = pathString;
}

QByteArray deriveSigningKey(const QByteArray &secretKey,
                            const QByteArray &dateStamp,
                            const QByteArray &region) {
    const QByteArray kDate = hmacSha256("AWS4" + secretKey, dateStamp);
    const QByteArray kRegion = hmacSha256(kDate, region);
    const QByteArray kService = hmacSha256(kRegion, "s3");
    return hmacSha256(kService, "aws4_request");
}

} // namespace

QVector<ObjectStorageProvider> allObjectStorageProviders() {
    return QVector<ObjectStorageProvider>{
        ObjectStorageProvider::AliyunOss,
        ObjectStorageProvider::TencentCos,
        ObjectStorageProvider::AmazonS3,
        ObjectStorageProvider::QiniuKodo,
        ObjectStorageProvider::MinIo,
        ObjectStorageProvider::RustFs,
        ObjectStorageProvider::CephRgw,
        ObjectStorageProvider::HuaweiObs,
        ObjectStorageProvider::CloudflareR2,
        ObjectStorageProvider::CustomS3,
        ObjectStorageProvider::WebDav,
        ObjectStorageProvider::AzureBlob,
        ObjectStorageProvider::GoogleCloudStorage,
        ObjectStorageProvider::WebHdfs,
        ObjectStorageProvider::Ftp,
        ObjectStorageProvider::Smb,
        ObjectStorageProvider::Sftp,
        ObjectStorageProvider::BackblazeB2,
        ObjectStorageProvider::Wasabi,
        ObjectStorageProvider::BaiduBos,
        ObjectStorageProvider::JdOss
    };
}

QString objectStorageProviderName(ObjectStorageProvider provider) {
    switch (provider) {
    case ObjectStorageProvider::AmazonS3: return QStringLiteral("Amazon S3");
    case ObjectStorageProvider::AliyunOss: return QStringLiteral("阿里云 OSS");
    case ObjectStorageProvider::TencentCos: return QStringLiteral("腾讯云 COS");
    case ObjectStorageProvider::QiniuKodo: return QStringLiteral("七牛云 Kodo");
    case ObjectStorageProvider::MinIo: return QStringLiteral("MinIO");
    case ObjectStorageProvider::RustFs: return QStringLiteral("RustFS");
    case ObjectStorageProvider::CephRgw: return QStringLiteral("Ceph RGW");
    case ObjectStorageProvider::HuaweiObs: return QStringLiteral("华为云 OBS");
    case ObjectStorageProvider::CloudflareR2: return QStringLiteral("Cloudflare R2");
    case ObjectStorageProvider::CustomS3: return QStringLiteral("自定义 S3");
    case ObjectStorageProvider::WebDav: return QStringLiteral("WebDAV");
    case ObjectStorageProvider::AzureBlob: return QStringLiteral("Azure Blob");
    case ObjectStorageProvider::GoogleCloudStorage: return QStringLiteral("Google Cloud Storage");
    case ObjectStorageProvider::WebHdfs: return QStringLiteral("Apache WebHDFS");
    case ObjectStorageProvider::Ftp: return QStringLiteral("FTP / FTPS");
    case ObjectStorageProvider::Smb: return QStringLiteral("SMB / CIFS (NAS)");
    case ObjectStorageProvider::Sftp: return QStringLiteral("SFTP 文件存储");
    case ObjectStorageProvider::BackblazeB2: return QStringLiteral("Backblaze B2");
    case ObjectStorageProvider::Wasabi: return QStringLiteral("Wasabi");
    case ObjectStorageProvider::BaiduBos: return QStringLiteral("百度智能云 BOS");
    case ObjectStorageProvider::JdOss: return QStringLiteral("京东云对象存储 OSS");
    }
    return QStringLiteral("自定义 S3");
}

QString objectStorageProviderKey(ObjectStorageProvider provider) {
    switch (provider) {
    case ObjectStorageProvider::AmazonS3: return QStringLiteral("s3");
    case ObjectStorageProvider::AliyunOss: return QStringLiteral("oss");
    case ObjectStorageProvider::TencentCos: return QStringLiteral("cos");
    case ObjectStorageProvider::QiniuKodo: return QStringLiteral("qiniu");
    case ObjectStorageProvider::MinIo: return QStringLiteral("minio");
    case ObjectStorageProvider::RustFs: return QStringLiteral("rustfs");
    case ObjectStorageProvider::CephRgw: return QStringLiteral("ceph");
    case ObjectStorageProvider::HuaweiObs: return QStringLiteral("obs");
    case ObjectStorageProvider::CloudflareR2: return QStringLiteral("r2");
    case ObjectStorageProvider::CustomS3: return QStringLiteral("custom-s3");
    case ObjectStorageProvider::WebDav: return QStringLiteral("webdav");
    case ObjectStorageProvider::AzureBlob: return QStringLiteral("azure_blob");
    case ObjectStorageProvider::GoogleCloudStorage: return QStringLiteral("gcs");
    case ObjectStorageProvider::WebHdfs: return QStringLiteral("webhdfs");
    case ObjectStorageProvider::Ftp: return QStringLiteral("ftp");
    case ObjectStorageProvider::Smb: return QStringLiteral("smb");
    case ObjectStorageProvider::Sftp: return QStringLiteral("sftp");
    case ObjectStorageProvider::BackblazeB2: return QStringLiteral("backblaze_b2");
    case ObjectStorageProvider::Wasabi: return QStringLiteral("wasabi");
    case ObjectStorageProvider::BaiduBos: return QStringLiteral("baidu_bos");
    case ObjectStorageProvider::JdOss: return QStringLiteral("jd_oss");
    }
    return QStringLiteral("custom-s3");
}

ObjectStorageProvider objectStorageProviderFromKey(const QString &key) {
    const auto n = key.trimmed().toLower();
    if (n == QLatin1String("s3") || n == QLatin1String("amazon_s3")) return ObjectStorageProvider::AmazonS3;
    if (n == QLatin1String("oss") || n == QLatin1String("aliyun_oss")) return ObjectStorageProvider::AliyunOss;
    if (n == QLatin1String("cos") || n == QLatin1String("tencent_cos")) return ObjectStorageProvider::TencentCos;
    if (n == QLatin1String("qiniu") || n == QLatin1String("qiniu_kodo")) return ObjectStorageProvider::QiniuKodo;
    if (n == QLatin1String("minio")) return ObjectStorageProvider::MinIo;
    if (n == QLatin1String("rustfs")) return ObjectStorageProvider::RustFs;
    if (n == QLatin1String("ceph") || n == QLatin1String("ceph_rgw")) return ObjectStorageProvider::CephRgw;
    if (n == QLatin1String("obs") || n == QLatin1String("huawei_obs")) return ObjectStorageProvider::HuaweiObs;
    if (n == QLatin1String("r2") || n == QLatin1String("cloudflare_r2")) return ObjectStorageProvider::CloudflareR2;
    if (n == QLatin1String("webdav") || n == QLatin1String("dav")) return ObjectStorageProvider::WebDav;
    if (n == QLatin1String("azure_blob") || n == QLatin1String("azure")) return ObjectStorageProvider::AzureBlob;
    if (n == QLatin1String("gcs") || n == QLatin1String("google_cloud_storage")) return ObjectStorageProvider::GoogleCloudStorage;
    if (n == QLatin1String("webhdfs") || n == QLatin1String("hdfs")) return ObjectStorageProvider::WebHdfs;
    if (n == QLatin1String("ftp") || n == QLatin1String("ftps")) return ObjectStorageProvider::Ftp;
    if (n == QLatin1String("smb") || n == QLatin1String("cifs") || n == QLatin1String("smb2") || n == QLatin1String("smb3")) return ObjectStorageProvider::Smb;
    if (n == QLatin1String("sftp")) return ObjectStorageProvider::Sftp;
    if (n == QLatin1String("backblaze_b2") || n == QLatin1String("b2")) return ObjectStorageProvider::BackblazeB2;
    if (n == QLatin1String("wasabi")) return ObjectStorageProvider::Wasabi;
    if (n == QLatin1String("baidu_bos") || n == QLatin1String("bos")) return ObjectStorageProvider::BaiduBos;
    if (n == QLatin1String("jd_oss") || n == QLatin1String("jdcloud_oss")) return ObjectStorageProvider::JdOss;
    return ObjectStorageProvider::CustomS3;
}

QString objectStorageDefaultEndpointHint(ObjectStorageProvider provider) {
    switch (provider) {
    case ObjectStorageProvider::AmazonS3: return QStringLiteral("s3.us-east-1.amazonaws.com");
    case ObjectStorageProvider::AliyunOss: return QStringLiteral("oss-cn-hangzhou.aliyuncs.com");
    case ObjectStorageProvider::TencentCos: return QStringLiteral("cos.ap-guangzhou.myqcloud.com");
    case ObjectStorageProvider::QiniuKodo: return QStringLiteral("s3.cn-east-1.qiniucs.com");
    case ObjectStorageProvider::MinIo: return QStringLiteral("127.0.0.1:9000");
    case ObjectStorageProvider::RustFs: return QStringLiteral("127.0.0.1:9000");
    case ObjectStorageProvider::CephRgw: return QStringLiteral("127.0.0.1:7480");
    case ObjectStorageProvider::HuaweiObs: return QStringLiteral("obs.cn-north-4.myhuaweicloud.com");
    case ObjectStorageProvider::CloudflareR2: return QStringLiteral("<account-id>.r2.cloudflarestorage.com");
    case ObjectStorageProvider::CustomS3: return QStringLiteral("s3.example.internal");
    case ObjectStorageProvider::WebDav: return QStringLiteral("dav.example.com/dav");
    case ObjectStorageProvider::AzureBlob: return QStringLiteral("<account>.blob.core.windows.net");
    case ObjectStorageProvider::GoogleCloudStorage: return QStringLiteral("storage.googleapis.com");
    case ObjectStorageProvider::WebHdfs: return QStringLiteral("namenode:9870");
    case ObjectStorageProvider::Ftp: return QStringLiteral("ftp.example.com:21");
    case ObjectStorageProvider::Smb: return QStringLiteral("nas.local:445");
    case ObjectStorageProvider::Sftp: return QStringLiteral("sftp.example.com:22");
    case ObjectStorageProvider::BackblazeB2: return QStringLiteral("s3.us-west-004.backblazeb2.com");
    case ObjectStorageProvider::Wasabi: return QStringLiteral("s3.wasabisys.com");
    case ObjectStorageProvider::BaiduBos: return QStringLiteral("s3.bj.bcebos.com");
    case ObjectStorageProvider::JdOss: return QStringLiteral("s3.cn-north-1.jdcloud-oss.com");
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
    case ObjectStorageProvider::RustFs:
    case ObjectStorageProvider::CustomS3:
        return QStringLiteral("us-east-1");
    case ObjectStorageProvider::CephRgw: return QStringLiteral("default");
    case ObjectStorageProvider::HuaweiObs: return QStringLiteral("cn-north-4");
    case ObjectStorageProvider::CloudflareR2: return QStringLiteral("auto");
    case ObjectStorageProvider::WebDav: return QStringLiteral("default");
    case ObjectStorageProvider::AzureBlob: return QStringLiteral("default");
    case ObjectStorageProvider::GoogleCloudStorage: return QStringLiteral("auto");
    case ObjectStorageProvider::WebHdfs: return QStringLiteral("default");
    case ObjectStorageProvider::Ftp: return QStringLiteral("default");
    case ObjectStorageProvider::Smb: return QStringLiteral("default");
    case ObjectStorageProvider::Sftp: return QStringLiteral("default");
    case ObjectStorageProvider::BackblazeB2: return QStringLiteral("us-west-004");
    case ObjectStorageProvider::Wasabi: return QStringLiteral("us-east-1");
    case ObjectStorageProvider::BaiduBos: return QStringLiteral("bj");
    case ObjectStorageProvider::JdOss: return QStringLiteral("cn-north-1");
    }
    return QStringLiteral("us-east-1");
}

bool objectStorageDefaultPathStyle(ObjectStorageProvider provider) {
    return provider == ObjectStorageProvider::MinIo ||
           provider == ObjectStorageProvider::RustFs ||
           provider == ObjectStorageProvider::CephRgw ||
           provider == ObjectStorageProvider::CustomS3 ||
           provider == ObjectStorageProvider::WebDav ||
           provider == ObjectStorageProvider::GoogleCloudStorage ||
           provider == ObjectStorageProvider::AzureBlob ||
           provider == ObjectStorageProvider::WebHdfs ||
           provider == ObjectStorageProvider::Ftp ||
           provider == ObjectStorageProvider::Smb ||
           provider == ObjectStorageProvider::Sftp;
}

bool objectStorageDefaultTls(ObjectStorageProvider provider) {
    return provider != ObjectStorageProvider::MinIo &&
           provider != ObjectStorageProvider::RustFs &&
           provider != ObjectStorageProvider::CephRgw &&
           provider != ObjectStorageProvider::WebHdfs &&
           provider != ObjectStorageProvider::Ftp &&
           provider != ObjectStorageProvider::Smb &&
           provider != ObjectStorageProvider::Sftp;
}

int objectStorageDefaultPort(ObjectStorageProvider provider) {
    if (provider == ObjectStorageProvider::MinIo || provider == ObjectStorageProvider::RustFs)
        return 9000;
    if (provider == ObjectStorageProvider::CephRgw)
        return 7480;
    if (provider == ObjectStorageProvider::WebHdfs)
        return 9870;
    if (provider == ObjectStorageProvider::Ftp)
        return 21;
    if (provider == ObjectStorageProvider::Smb)
        return 445;
    if (provider == ObjectStorageProvider::Sftp)
        return 22;
    return 443;
}

ObjectStorageProvider objectStorageProviderForKind(DatabaseKind kind) {
    static constexpr struct { DatabaseKind kind; ObjectStorageProvider provider; } kTable[] = {
        {DatabaseKind::AliyunOss, ObjectStorageProvider::AliyunOss},
        {DatabaseKind::TencentCos, ObjectStorageProvider::TencentCos},
        {DatabaseKind::QiniuKodo, ObjectStorageProvider::QiniuKodo},
        {DatabaseKind::MinIo, ObjectStorageProvider::MinIo},
        {DatabaseKind::RustFs, ObjectStorageProvider::RustFs},
        {DatabaseKind::CephRgw, ObjectStorageProvider::CephRgw},
        {DatabaseKind::HuaweiObs, ObjectStorageProvider::HuaweiObs},
        {DatabaseKind::CloudflareR2, ObjectStorageProvider::CloudflareR2},
        {DatabaseKind::CustomS3, ObjectStorageProvider::CustomS3},
        {DatabaseKind::WebDav, ObjectStorageProvider::WebDav},
        {DatabaseKind::AzureBlob, ObjectStorageProvider::AzureBlob},
        {DatabaseKind::GoogleCloudStorage, ObjectStorageProvider::GoogleCloudStorage},
        {DatabaseKind::WebHdfs, ObjectStorageProvider::WebHdfs},
        {DatabaseKind::Ftp, ObjectStorageProvider::Ftp},
        {DatabaseKind::Smb, ObjectStorageProvider::Smb},
        {DatabaseKind::Sftp, ObjectStorageProvider::Sftp},
        {DatabaseKind::BackblazeB2, ObjectStorageProvider::BackblazeB2},
        {DatabaseKind::Wasabi, ObjectStorageProvider::Wasabi},
        {DatabaseKind::BaiduBos, ObjectStorageProvider::BaiduBos},
        {DatabaseKind::JdOss, ObjectStorageProvider::JdOss},
    };
    for (int i = 0; i < int(sizeof(kTable) / sizeof(kTable[0])); ++i) {
        if (kTable[i].kind == kind)
            return kTable[i].provider;
    }
    return ObjectStorageProvider::AmazonS3;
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
    profile.customDomain = conn.objectStorage.customDomain.trimmed();
    profile.accessKeyId = conn.user.trimmed();
    profile.secretAccessKey = conn.password;
    profile.pathStyle = conn.objectStorage.pathStyle;
    profile.useTls = conn.tls;
    profile.ignoreSslErrors = conn.objectStorage.ignoreSslErrors;
    return profile;
}

QJsonObject objectStorageProfileJson(const ObjectStorageProfile &profile) {
    // Secret Access Key and STS Session Token are session-only and never persisted.
    return QJsonObject{
        {QStringLiteral("id"), profile.id},
        {QStringLiteral("name"), profile.name},
        {QStringLiteral("provider"), objectStorageProviderKey(profile.provider)},
        {QStringLiteral("endpoint"), profile.endpoint},
        {QStringLiteral("region"), profile.region},
        {QStringLiteral("bucket"), profile.bucket},
        {QStringLiteral("customDomain"), profile.customDomain},
        {QStringLiteral("accessKeyId"), profile.accessKeyId},
        {QStringLiteral("pathStyle"), profile.pathStyle},
        {QStringLiteral("useTls"), profile.useTls},
        {QStringLiteral("ignoreSslErrors"), profile.ignoreSslErrors},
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
    p.region = json.value(QStringLiteral("region")).toString(objectStorageDefaultRegion(p.provider)).trimmed();
    p.bucket = json.value(QStringLiteral("bucket")).toString().trimmed();
    p.customDomain = json.value(QStringLiteral("customDomain")).toString().trimmed();
    p.accessKeyId = json.value(QStringLiteral("accessKeyId")).toString().trimmed();
    p.pathStyle = json.value(QStringLiteral("pathStyle")).toBool(objectStorageDefaultPathStyle(p.provider));
    p.useTls = json.value(QStringLiteral("useTls")).toBool(objectStorageDefaultTls(p.provider));
    p.ignoreSslErrors = json.value(QStringLiteral("ignoreSslErrors")).toBool(false);
    return p;
}

SignedS3Request signS3Request(const ObjectStorageProfile &profile,
                              const QByteArray &method,
                              const QString &bucket,
                              const QString &objectKey,
                              const QMap<QString, QString> &queryParams,
                              const QByteArray &payload,
                              const QByteArray &contentType,
                              const QDateTime &utcTimestamp,
                              const QMap<QByteArray, QByteArray> &extraHeaders,
                              bool unsignedPayload) {
    const QString accessKey = profile.accessKeyId.trimmed();
    const QString secretKey = profile.secretAccessKey;
    if (accessKey.isEmpty() || secretKey.isEmpty())
        throw std::runtime_error("请先填写 Access Key ID 与 Secret Access Key");

    QString scheme, authority, pathString;
    resolveS3Target(profile, bucket, objectKey, &scheme, &authority, &pathString);

    const QString region = profile.region.trimmed().isEmpty()
        ? objectStorageDefaultRegion(profile.provider)
        : profile.region.trimmed();
    const QByteArray canonicalQuery = buildCanonicalQuery(queryParams);
    const QDateTime now = (utcTimestamp.isValid() ? utcTimestamp : QDateTime::currentDateTimeUtc()).toUTC();
    const QByteArray amzDate = now.toString(QStringLiteral("yyyyMMdd'T'HHmmss'Z'")).toLatin1();
    const QByteArray dateStamp = now.toString(QStringLiteral("yyyyMMdd")).toLatin1();
    const QByteArray payloadHash = unsignedPayload
        ? QByteArrayLiteral("UNSIGNED-PAYLOAD")
        : QCryptographicHash::hash(payload, QCryptographicHash::Sha256).toHex();

    QMap<QByteArray, QByteArray> headersToSign;
    headersToSign.insert("host", authority.toUtf8());
    headersToSign.insert("x-amz-content-sha256", payloadHash);
    headersToSign.insert("x-amz-date", amzDate);
    if (!contentType.trimmed().isEmpty())
        headersToSign.insert("content-type", contentType.trimmed());
    if (!profile.sessionToken.trimmed().isEmpty())
        headersToSign.insert("x-amz-security-token", profile.sessionToken.trimmed().toUtf8());

    QMap<QByteArray, QByteArray> allHeaders;
    for (auto it = extraHeaders.cbegin(); it != extraHeaders.cend(); ++it) {
        const QByteArray lowerKey = it.key().trimmed().toLower();
        const QByteArray val = it.value().trimmed();
        if (lowerKey.isEmpty())
            continue;
        allHeaders.insert(lowerKey, val);
        if (lowerKey.startsWith("x-amz-") || lowerKey == "content-md5" ||
            lowerKey == "cache-control" || lowerKey == "content-disposition" ||
            lowerKey == "content-encoding" || lowerKey == "content-type") {
            headersToSign.insert(lowerKey, val);
        }
    }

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

    const QByteArray kSigning = deriveSigningKey(secretKey.toUtf8(), dateStamp, region.toUtf8());
    const QByteArray signature = hmacSha256(kSigning, stringToSign).toHex();
    const QByteArray authorization =
        "AWS4-HMAC-SHA256 Credential=" + accessKey.toUtf8() + '/' + scope +
        ", SignedHeaders=" + signedHeaders +
        ", Signature=" + signature;

    QString fullUrl = scheme + QStringLiteral("://") + authority + pathString;
    if (!canonicalQuery.isEmpty())
        fullUrl += QLatin1Char('?') + QString::fromLatin1(canonicalQuery);

    SignedS3Request result;
    result.url = QUrl(fullUrl, QUrl::StrictMode);
    for (auto it = allHeaders.cbegin(); it != allHeaders.cend(); ++it)
        result.headers.insert(it.key(), it.value());
    for (auto it = headersToSign.cbegin(); it != headersToSign.cend(); ++it)
        result.headers.insert(it.key(), it.value());
    result.headers.insert("authorization", authorization);
    return result;
}

QUrl presignS3Url(const ObjectStorageProfile &profile,
                  const QByteArray &method,
                  const QString &bucket,
                  const QString &objectKey,
                  int expiresSeconds,
                  const QMap<QString, QString> &extraQuery,
                  const QDateTime &utcTimestamp) {
    const QString accessKey = profile.accessKeyId.trimmed();
    const QString secretKey = profile.secretAccessKey;
    if (accessKey.isEmpty() || secretKey.isEmpty())
        throw std::runtime_error("请先填写 Access Key ID 与 Secret Access Key");

    QString scheme, authority, pathString;
    resolveS3Target(profile, bucket, objectKey, &scheme, &authority, &pathString);

    const int clampedExpires = std::clamp(expiresSeconds, 1, 604800);
    const QString region = profile.region.trimmed().isEmpty()
        ? objectStorageDefaultRegion(profile.provider)
        : profile.region.trimmed();
    const QDateTime now = (utcTimestamp.isValid() ? utcTimestamp : QDateTime::currentDateTimeUtc()).toUTC();
    const QByteArray amzDate = now.toString(QStringLiteral("yyyyMMdd'T'HHmmss'Z'")).toLatin1();
    const QByteArray dateStamp = now.toString(QStringLiteral("yyyyMMdd")).toLatin1();
    const QByteArray scope = dateStamp + '/' + region.toUtf8() + "/s3/aws4_request";

    QMap<QString, QString> query = extraQuery;
    query.insert(QStringLiteral("X-Amz-Algorithm"), QStringLiteral("AWS4-HMAC-SHA256"));
    query.insert(QStringLiteral("X-Amz-Credential"), accessKey + QLatin1Char('/') + QString::fromLatin1(scope));
    query.insert(QStringLiteral("X-Amz-Date"), QString::fromLatin1(amzDate));
    query.insert(QStringLiteral("X-Amz-Expires"), QString::number(clampedExpires));
    query.insert(QStringLiteral("X-Amz-SignedHeaders"), QStringLiteral("host"));
    if (!profile.sessionToken.trimmed().isEmpty())
        query.insert(QStringLiteral("X-Amz-Security-Token"), profile.sessionToken.trimmed());

    const QByteArray canonicalQuery = buildCanonicalQuery(query);
    const QByteArray canonicalRequest =
        method.toUpper() + '\n' +
        pathString.toUtf8() + '\n' +
        canonicalQuery + '\n' +
        "host:" + authority.toUtf8() + '\n' +
        '\n' +
        "host\n" +
        "UNSIGNED-PAYLOAD";

    const QByteArray stringToSign =
        "AWS4-HMAC-SHA256\n" +
        amzDate + '\n' +
        scope + '\n' +
        QCryptographicHash::hash(canonicalRequest, QCryptographicHash::Sha256).toHex();

    const QByteArray kSigning = deriveSigningKey(secretKey.toUtf8(), dateStamp, region.toUtf8());
    const QByteArray signature = hmacSha256(kSigning, stringToSign).toHex();

    QString fullUrl = scheme + QStringLiteral("://") + authority + pathString +
                      QLatin1Char('?') + QString::fromLatin1(canonicalQuery) +
                      QStringLiteral("&X-Amz-Signature=") + QString::fromLatin1(signature);
    return QUrl(fullUrl, QUrl::StrictMode);
}

QString buildObjectPublicUrl(const ObjectStorageProfile &profile,
                             const QString &bucket,
                             const QString &objectKey) {
    QString cleanKey = objectKey;
    while (cleanKey.startsWith('/'))
        cleanKey = cleanKey.mid(1);
    const QString custom = profile.customDomain.trimmed();
    if (!custom.isEmpty()) {
        bool inferredTls = profile.useTls;
        bool hadScheme = false;
        const QString host = stripSchemeAndSlash(custom, &inferredTls, &hadScheme);
        const QString scheme = (hadScheme ? inferredTls : profile.useTls)
            ? QStringLiteral("https") : QStringLiteral("http");
        QString url = scheme + QStringLiteral("://") + host;
        if (!cleanKey.isEmpty())
            url += QLatin1Char('/') + QString::fromLatin1(encodeS3Segment(cleanKey, true));
        return url;
    }
    QString scheme, authority, pathString;
    resolveS3Target(profile, bucket, cleanKey, &scheme, &authority, &pathString);
    return scheme + QStringLiteral("://") + authority + pathString;
}

QString buildS3Uri(const QString &bucket, const QString &objectKey) {
    QString cleanKey = objectKey;
    while (cleanKey.startsWith('/'))
        cleanKey = cleanKey.mid(1);
    return QStringLiteral("s3://%1/%2").arg(bucket.trimmed(), cleanKey);
}

QByteArray buildS3CopySourceHeader(const QString &sourceBucket, const QString &sourceKey) {
    QString cleanKey = sourceKey;
    while (cleanKey.startsWith('/'))
        cleanKey = cleanKey.mid(1);
    return '/' + encodeS3Segment(sourceBucket.trimmed(), false) +
           '/' + encodeS3Segment(cleanKey, true);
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
    const int slash = clean.lastIndexOf('/');
    return slash < 0 ? QString{} : clean.left(slash + 1);
}

} // namespace quesail
