// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/object_storage.hpp"
#include "quesail/database.hpp"
#include "quesail/i18n.hpp"

#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>

namespace quesail {
namespace {

QString elementText(QXmlStreamReader &reader) {
    return reader.readElementText().trimmed();
}

} // namespace

QVector<DriverInfo> objectStorageDriverInfos() {
    return QVector<DriverInfo>{
        {DatabaseKind::AliyunOss, QStringLiteral("阿里云 OSS"), QStringLiteral("S3 V4 · 存储桶、对象、版本与策略管理"), {}, true, 443},
        {DatabaseKind::TencentCos, QStringLiteral("腾讯云 COS"), QStringLiteral("S3 V4 · 存储桶、对象、版本与策略管理"), {}, true, 443},
        {DatabaseKind::AmazonS3, QStringLiteral("Amazon S3"), QStringLiteral("AWS S3 V4 · 存储桶、对象、版本与策略管理"), {}, true, 443},
        {DatabaseKind::QiniuKodo, QStringLiteral("七牛云 Kodo"), QStringLiteral("S3 V4 · Kodo 空间、CDN 与对象管理"), {}, true, 443},
        {DatabaseKind::MinIo, QStringLiteral("MinIO"), QStringLiteral("S3 V4 · 自建 MinIO 存储桶、分片与策略"), {}, true, 9000},
        {DatabaseKind::RustFs, QStringLiteral("RustFS"), QStringLiteral("S3 V4 · 高性能 Rust 对象存储客户端"), {}, true, 9000},
        {DatabaseKind::CephRgw, QStringLiteral("Ceph RGW"), QStringLiteral("S3 V4 · Ceph RADOS Gateway 对象管理"), {}, true, 7480},
        {DatabaseKind::HuaweiObs, QStringLiteral("华为云 OBS"), QStringLiteral("S3 V4 · 华为云对象存储与版本管理"), {}, true, 443},
        {DatabaseKind::CloudflareR2, QStringLiteral("Cloudflare R2"), QStringLiteral("S3 V4 · 零出口费 R2 存储桶管理"), {}, true, 443},
        {DatabaseKind::CustomS3, QStringLiteral("自定义 S3"), QStringLiteral("S3 V4 · 任意 S3 兼容对象存储服务"), {}, true, 443},
        {DatabaseKind::WebDav, QStringLiteral("WebDAV"), QStringLiteral("WebDAV · NAS / Nextcloud / AList 文件管理"), {}, true, 443},
        {DatabaseKind::AzureBlob, QStringLiteral("Azure Blob"), QStringLiteral("Azure Blob REST · SharedKey / SAS 容器与对象管理"), {}, true, 443},
        {DatabaseKind::GoogleCloudStorage, QStringLiteral("Google Cloud Storage"), QStringLiteral("GCS S3 兼容 API · 存储桶与对象管理"), {}, true, 443},
        {DatabaseKind::WebHdfs, QStringLiteral("Apache WebHDFS"), QStringLiteral("WebHDFS REST · HDFS 目录、文件上传下载"), {}, true, 9870},
        {DatabaseKind::Ftp, QStringLiteral("FTP / FTPS"), QStringLiteral("RFC 959/4217 · 远程文件浏览与传输"), {}, true, 21},
        {DatabaseKind::Smb, QStringLiteral("SMB / CIFS (NAS)"), QStringLiteral("SMB2/SMB3 · NAS 共享目录与文件管理"), {}, true, 445},
        {DatabaseKind::Sftp, QStringLiteral("SFTP 文件存储"), QStringLiteral("SSH SFTP · 独立远程文件浏览与传输"), {}, true, 22},
        {DatabaseKind::BackblazeB2, QStringLiteral("Backblaze B2"), QStringLiteral("S3 V4 · 低成本云对象存储与归档"), {}, true, 443},
        {DatabaseKind::Wasabi, QStringLiteral("Wasabi"), QStringLiteral("S3 V4 · 零出口费云存储桶管理"), {}, true, 443},
        {DatabaseKind::BaiduBos, QStringLiteral("百度智能云 BOS"), QStringLiteral("S3 V4 · 百度云对象存储与版本管理"), {}, true, 443},
        {DatabaseKind::JdOss, QStringLiteral("京东云对象存储 OSS"), QStringLiteral("S3 V4 · 京东云对象存储与桶管理"), {}, true, 443}
    };
}

QVector<ObjectStorageRegionPreset> objectStorageRegionPresets(ObjectStorageProvider provider) {
    switch (provider) {
    case ObjectStorageProvider::QiniuKodo:
        return {
            {QStringLiteral("cn-east-1"), QStringLiteral("华东-浙江 (cn-east-1)"), QStringLiteral("s3.cn-east-1.qiniucs.com")},
            {QStringLiteral("cn-east-2"), QStringLiteral("华东-浙江2 (cn-east-2)"), QStringLiteral("s3.cn-east-2.qiniucs.com")},
            {QStringLiteral("cn-north-1"), QStringLiteral("华北-河北 (cn-north-1)"), QStringLiteral("s3.cn-north-1.qiniucs.com")},
            {QStringLiteral("cn-south-1"), QStringLiteral("华南-广东 (cn-south-1)"), QStringLiteral("s3.cn-south-1.qiniucs.com")},
            {QStringLiteral("us-north-1"), QStringLiteral("北美-洛杉矶 (us-north-1)"), QStringLiteral("s3.us-north-1.qiniucs.com")},
            {QStringLiteral("ap-southeast-1"), QStringLiteral("亚太-新加坡 (ap-southeast-1)"), QStringLiteral("s3.ap-southeast-1.qiniucs.com")}
        };
    case ObjectStorageProvider::AliyunOss:
        return {
            {QStringLiteral("cn-hangzhou"), QStringLiteral("华东1-杭州"), QStringLiteral("oss-cn-hangzhou.aliyuncs.com")},
            {QStringLiteral("cn-shanghai"), QStringLiteral("华东2-上海"), QStringLiteral("oss-cn-shanghai.aliyuncs.com")},
            {QStringLiteral("cn-beijing"), QStringLiteral("华北2-北京"), QStringLiteral("oss-cn-beijing.aliyuncs.com")},
            {QStringLiteral("cn-shenzhen"), QStringLiteral("华南1-深圳"), QStringLiteral("oss-cn-shenzhen.aliyuncs.com")},
            {QStringLiteral("cn-chengdu"), QStringLiteral("西南1-成都"), QStringLiteral("oss-cn-chengdu.aliyuncs.com")},
            {QStringLiteral("cn-hongkong"), QStringLiteral("中国香港"), QStringLiteral("oss-cn-hongkong.aliyuncs.com")},
            {QStringLiteral("ap-southeast-1"), QStringLiteral("新加坡"), QStringLiteral("oss-ap-southeast-1.aliyuncs.com")},
            {QStringLiteral("us-west-1"), QStringLiteral("美国硅谷"), QStringLiteral("oss-us-west-1.aliyuncs.com")}
        };
    case ObjectStorageProvider::TencentCos:
        return {
            {QStringLiteral("ap-guangzhou"), QStringLiteral("广州 (ap-guangzhou)"), QStringLiteral("cos.ap-guangzhou.myqcloud.com")},
            {QStringLiteral("ap-shanghai"), QStringLiteral("上海 (ap-shanghai)"), QStringLiteral("cos.ap-shanghai.myqcloud.com")},
            {QStringLiteral("ap-beijing"), QStringLiteral("北京 (ap-beijing)"), QStringLiteral("cos.ap-beijing.myqcloud.com")},
            {QStringLiteral("ap-chengdu"), QStringLiteral("成都 (ap-chengdu)"), QStringLiteral("cos.ap-chengdu.myqcloud.com")},
            {QStringLiteral("ap-hongkong"), QStringLiteral("中国香港 (ap-hongkong)"), QStringLiteral("cos.ap-hongkong.myqcloud.com")},
            {QStringLiteral("ap-singapore"), QStringLiteral("新加坡 (ap-singapore)"), QStringLiteral("cos.ap-singapore.myqcloud.com")}
        };
    case ObjectStorageProvider::AmazonS3:
        return {
            {QStringLiteral("us-east-1"), QStringLiteral("US East N. Virginia"), QStringLiteral("s3.us-east-1.amazonaws.com")},
            {QStringLiteral("us-west-2"), QStringLiteral("US West Oregon"), QStringLiteral("s3.us-west-2.amazonaws.com")},
            {QStringLiteral("eu-west-1"), QStringLiteral("Europe Ireland"), QStringLiteral("s3.eu-west-1.amazonaws.com")},
            {QStringLiteral("eu-central-1"), QStringLiteral("Europe Frankfurt"), QStringLiteral("s3.eu-central-1.amazonaws.com")},
            {QStringLiteral("ap-northeast-1"), QStringLiteral("Asia Pacific Tokyo"), QStringLiteral("s3.ap-northeast-1.amazonaws.com")},
            {QStringLiteral("ap-southeast-1"), QStringLiteral("Asia Pacific Singapore"), QStringLiteral("s3.ap-southeast-1.amazonaws.com")}
        };
    case ObjectStorageProvider::HuaweiObs:
        return {
            {QStringLiteral("cn-north-4"), QStringLiteral("华北-北京四"), QStringLiteral("obs.cn-north-4.myhuaweicloud.com")},
            {QStringLiteral("cn-east-3"), QStringLiteral("华东-上海一"), QStringLiteral("obs.cn-east-3.myhuaweicloud.com")},
            {QStringLiteral("cn-south-1"), QStringLiteral("华南-广州"), QStringLiteral("obs.cn-south-1.myhuaweicloud.com")},
            {QStringLiteral("ap-southeast-1"), QStringLiteral("中国-香港"), QStringLiteral("obs.ap-southeast-1.myhuaweicloud.com")},
            {QStringLiteral("ap-southeast-3"), QStringLiteral("新加坡"), QStringLiteral("obs.ap-southeast-3.myhuaweicloud.com")}
        };
    case ObjectStorageProvider::MinIo:
        return {
            {QStringLiteral("us-east-1"), QStringLiteral("本地默认 (HTTP :9000)"), QStringLiteral("127.0.0.1:9000")}
        };
    case ObjectStorageProvider::RustFs:
        return {
            {QStringLiteral("us-east-1"), QStringLiteral("本地默认 (HTTP :9000)"), QStringLiteral("127.0.0.1:9000")}
        };
    case ObjectStorageProvider::CephRgw:
        return {
            {QStringLiteral("default"), QStringLiteral("默认 ZoneGroup (:7480)"), QStringLiteral("127.0.0.1:7480")}
        };
    case ObjectStorageProvider::CloudflareR2:
        return {
            {QStringLiteral("auto"), QStringLiteral("Global Auto"), QStringLiteral("<account-id>.r2.cloudflarestorage.com")}
        };
    case ObjectStorageProvider::CustomS3:
        return {
            {QStringLiteral("us-east-1"), QStringLiteral("默认区域 (us-east-1)"), QStringLiteral("s3.example.internal")}
        };
    case ObjectStorageProvider::WebDav:
        return {
            {QStringLiteral("default"), QStringLiteral("HTTPS WebDAV (:443)"), QStringLiteral("dav.example.com/dav")},
            {QStringLiteral("default"), QStringLiteral("AList / 本地 WebDAV (:5244)"), QStringLiteral("127.0.0.1:5244/dav")}
        };
    case ObjectStorageProvider::AzureBlob:
        return {
            {QStringLiteral("default"), QStringLiteral("Azure Global"), QStringLiteral("<account>.blob.core.windows.net")},
            {QStringLiteral("default"), QStringLiteral("Azure 中国区 (21Vianet)"), QStringLiteral("<account>.blob.core.chinacloudapi.cn")}
        };
    case ObjectStorageProvider::GoogleCloudStorage:
        return {
            {QStringLiteral("auto"), QStringLiteral("GCS S3 Endpoint"), QStringLiteral("storage.googleapis.com")}
        };
    case ObjectStorageProvider::WebHdfs:
        return {
            {QStringLiteral("default"), QStringLiteral("Hadoop 3 NameNode (:9870)"), QStringLiteral("127.0.0.1:9870")},
            {QStringLiteral("default"), QStringLiteral("Hadoop 2 NameNode (:50070)"), QStringLiteral("127.0.0.1:50070")}
        };
    case ObjectStorageProvider::Ftp:
        return {
            {QStringLiteral("default"), QStringLiteral("FTP (:21)"), QStringLiteral("127.0.0.1:21")}
        };
    case ObjectStorageProvider::Smb:
        return {
            {QStringLiteral("default"), QStringLiteral("NAS SMB (:445)"), QStringLiteral("127.0.0.1:445")}
        };
    case ObjectStorageProvider::Sftp:
        return {
            {QStringLiteral("default"), QStringLiteral("SFTP (:22)"), QStringLiteral("127.0.0.1:22")}
        };
    case ObjectStorageProvider::BackblazeB2:
        return {
            {QStringLiteral("us-west-004"), QStringLiteral("US West (us-west-004)"), QStringLiteral("s3.us-west-004.backblazeb2.com")},
            {QStringLiteral("eu-central-003"), QStringLiteral("EU Central (eu-central-003)"), QStringLiteral("s3.eu-central-003.backblazeb2.com")}
        };
    case ObjectStorageProvider::Wasabi:
        return {
            {QStringLiteral("us-east-1"), QStringLiteral("US East 1 (us-east-1)"), QStringLiteral("s3.wasabisys.com")},
            {QStringLiteral("ap-northeast-1"), QStringLiteral("Tokyo (ap-northeast-1)"), QStringLiteral("s3.ap-northeast-1.wasabisys.com")},
            {QStringLiteral("eu-central-1"), QStringLiteral("Frankfurt (eu-central-1)"), QStringLiteral("s3.eu-central-1.wasabisys.com")}
        };
    case ObjectStorageProvider::BaiduBos:
        return {
            {QStringLiteral("bj"), QStringLiteral("华北-北京 (bj)"), QStringLiteral("s3.bj.bcebos.com")},
            {QStringLiteral("gz"), QStringLiteral("华南-广州 (gz)"), QStringLiteral("s3.gz.bcebos.com")},
            {QStringLiteral("su"), QStringLiteral("华东-苏州 (su)"), QStringLiteral("s3.su.bcebos.com")},
            {QStringLiteral("fwh"), QStringLiteral("华中-武汉 (fwh)"), QStringLiteral("s3.fwh.bcebos.com")},
            {QStringLiteral("hkg"), QStringLiteral("中国香港 (hkg)"), QStringLiteral("s3.hkg.bcebos.com")}
        };
    case ObjectStorageProvider::JdOss:
        return {
            {QStringLiteral("cn-north-1"), QStringLiteral("华北-北京 (cn-north-1)"), QStringLiteral("s3.cn-north-1.jdcloud-oss.com")},
            {QStringLiteral("cn-east-1"), QStringLiteral("华东-宿迁 (cn-east-1)"), QStringLiteral("s3.cn-east-1.jdcloud-oss.com")},
            {QStringLiteral("cn-east-2"), QStringLiteral("华东-上海 (cn-east-2)"), QStringLiteral("s3.cn-east-2.jdcloud-oss.com")},
            {QStringLiteral("cn-south-1"), QStringLiteral("华南-广州 (cn-south-1)"), QStringLiteral("s3.cn-south-1.jdcloud-oss.com")}
        };
    }
    return {};
}

ObjectStorageProviderCapabilities objectStorageProviderCapabilities(ObjectStorageProvider provider) {
    ObjectStorageProviderCapabilities caps;
    switch (provider) {
    case ObjectStorageProvider::QiniuKodo:
        caps.storageClasses = QStringList{QStringLiteral("STANDARD"), QStringLiteral("STANDARD_IA"),
                                          QStringLiteral("GLACIER"), QStringLiteral("DEEP_ARCHIVE")};
        break;
    case ObjectStorageProvider::AliyunOss:
        caps.storageClasses = QStringList{QStringLiteral("Standard"), QStringLiteral("IA"),
                                          QStringLiteral("Archive"), QStringLiteral("ColdArchive")};
        break;
    case ObjectStorageProvider::TencentCos:
        caps.storageClasses = QStringList{QStringLiteral("STANDARD"), QStringLiteral("STANDARD_IA"),
                                          QStringLiteral("ARCHIVE"), QStringLiteral("DEEP_ARCHIVE")};
        break;
    case ObjectStorageProvider::HuaweiObs:
        caps.storageClasses = QStringList{QStringLiteral("STANDARD"), QStringLiteral("WARM"),
                                          QStringLiteral("COLD")};
        break;
    case ObjectStorageProvider::BackblazeB2:
    case ObjectStorageProvider::Wasabi:
        caps.storageClasses = QStringList{QStringLiteral("STANDARD")};
        caps.acl = false;
        break;
    case ObjectStorageProvider::BaiduBos:
        caps.storageClasses = QStringList{QStringLiteral("STANDARD"), QStringLiteral("STANDARD_IA"),
                                          QStringLiteral("COLD"), QStringLiteral("ARCHIVE")};
        break;
    case ObjectStorageProvider::JdOss:
        caps.storageClasses = QStringList{QStringLiteral("STANDARD"), QStringLiteral("STANDARD_IA"),
                                          QStringLiteral("GLACIER")};
        break;
    case ObjectStorageProvider::CloudflareR2:
        caps.acl = false;
        caps.versioning = false;
        caps.storageClass = false;
        caps.storageClasses = QStringList{QStringLiteral("STANDARD")};
        break;
    case ObjectStorageProvider::WebDav:
    case ObjectStorageProvider::WebHdfs:
    case ObjectStorageProvider::Ftp:
    case ObjectStorageProvider::Smb:
    case ObjectStorageProvider::Sftp:
        caps.versioning = false;
        caps.acl = false;
        caps.policy = false;
        caps.cors = false;
        caps.tagging = false;
        caps.multipart = false;
        caps.storageClass = false;
        caps.storageClasses.clear();
        break;
    default:
        caps.storageClasses = QStringList{QStringLiteral("STANDARD"), QStringLiteral("STANDARD_IA"),
                                          QStringLiteral("GLACIER")};
        break;
    }
    return caps;
}

QByteArray guessObjectContentType(const QString &fileNameOrKey) {
    const QString lower = fileNameOrKey.trimmed().toLower();
    const int dot = lower.lastIndexOf(QLatin1Char('.'));
    const QString ext = dot >= 0 ? lower.mid(dot + 1) : QString{};
    if (ext == QLatin1String("json")) return QByteArrayLiteral("application/json; charset=utf-8");
    if (ext == QLatin1String("xml")) return QByteArrayLiteral("application/xml; charset=utf-8");
    if (ext == QLatin1String("html") || ext == QLatin1String("htm")) return QByteArrayLiteral("text/html; charset=utf-8");
    if (ext == QLatin1String("css")) return QByteArrayLiteral("text/css; charset=utf-8");
    if (ext == QLatin1String("js") || ext == QLatin1String("mjs")) return QByteArrayLiteral("application/javascript; charset=utf-8");
    if (ext == QLatin1String("ts") || ext == QLatin1String("tsx") || ext == QLatin1String("sql") ||
        ext == QLatin1String("log") || ext == QLatin1String("txt") || ext == QLatin1String("md") ||
        ext == QLatin1String("yml") || ext == QLatin1String("yaml") || ext == QLatin1String("toml") ||
        ext == QLatin1String("ini") || ext == QLatin1String("conf") || ext == QLatin1String("sh") ||
        ext == QLatin1String("py") || ext == QLatin1String("cpp") || ext == QLatin1String("hpp") ||
        ext == QLatin1String("rs") || ext == QLatin1String("go"))
        return QByteArrayLiteral("text/plain; charset=utf-8");
    if (ext == QLatin1String("csv")) return QByteArrayLiteral("text/csv; charset=utf-8");
    if (ext == QLatin1String("png")) return QByteArrayLiteral("image/png");
    if (ext == QLatin1String("jpg") || ext == QLatin1String("jpeg")) return QByteArrayLiteral("image/jpeg");
    if (ext == QLatin1String("gif")) return QByteArrayLiteral("image/gif");
    if (ext == QLatin1String("webp")) return QByteArrayLiteral("image/webp");
    if (ext == QLatin1String("bmp")) return QByteArrayLiteral("image/bmp");
    if (ext == QLatin1String("svg")) return QByteArrayLiteral("image/svg+xml");
    if (ext == QLatin1String("ico")) return QByteArrayLiteral("image/x-icon");
    if (ext == QLatin1String("pdf")) return QByteArrayLiteral("application/pdf");
    if (ext == QLatin1String("zip")) return QByteArrayLiteral("application/zip");
    if (ext == QLatin1String("gz") || ext == QLatin1String("tgz")) return QByteArrayLiteral("application/gzip");
    if (ext == QLatin1String("tar")) return QByteArrayLiteral("application/x-tar");
    if (ext == QLatin1String("parquet")) return QByteArrayLiteral("application/vnd.apache.parquet");
    if (ext == QLatin1String("mp4")) return QByteArrayLiteral("video/mp4");
    if (ext == QLatin1String("mp3")) return QByteArrayLiteral("audio/mpeg");
    return QByteArrayLiteral("application/octet-stream");
}

QString S3ErrorInfo::friendlySummary() const {
    QString detail;
    if (!code.isEmpty() && !message.isEmpty())
        detail = QStringLiteral("%1: %2").arg(code, message);
    else if (!message.isEmpty())
        detail = message;
    else
        detail = code;

    QString hint;
    if (code == QLatin1String("SignatureDoesNotMatch"))
        hint = quesail::trText(QStringLiteral("请检查 Secret Access Key、Region 及 Path-Style 设置是否与服务端一致"));
    else if (code == QLatin1String("InvalidAccessKeyId"))
        hint = quesail::trText(QStringLiteral("Access Key ID 不存在或已禁用"));
    else if (code == QLatin1String("AuthorizationHeaderMalformed"))
        hint = quesail::trText(QStringLiteral("签名头或 Region 配置有误，请核对区域代码"));
    else if (code == QLatin1String("NoSuchBucket"))
        hint = quesail::trText(QStringLiteral("目标存储桶不存在，请检查名称和 Endpoint"));
    else if (code == QLatin1String("PermanentRedirect") || code == QLatin1String("AuthorizationQueryParametersError"))
        hint = endpoint.isEmpty()
            ? quesail::trText(QStringLiteral("存储桶位于其他区域，请切换对应的 Endpoint / Region"))
            : quesail::trText(QStringLiteral("请将 Endpoint 切换为：%1")).arg(endpoint);
    else if (code == QLatin1String("AccessDenied"))
        hint = quesail::trText(QStringLiteral("当前凭据缺少操作该资源的权限"));
    else if (code == QLatin1String("BucketNotEmpty"))
        hint = quesail::trText(QStringLiteral("存储桶非空，请先删除桶内对象和未完成分片"));

    if (!hint.isEmpty() && !detail.isEmpty())
        return detail + QStringLiteral("（%1）").arg(hint);
    return !detail.isEmpty() ? detail : hint;
}

S3ErrorInfo parseS3ErrorXml(const QByteArray &xml) {
    S3ErrorInfo info;
    QXmlStreamReader reader(xml);
    while (!reader.atEnd()) {
        reader.readNext();
        if (!reader.isStartElement())
            continue;
        const auto name = reader.name();
        if (name == QLatin1String("Code")) info.code = elementText(reader);
        else if (name == QLatin1String("Message")) info.message = elementText(reader);
        else if (name == QLatin1String("RequestId")) info.requestId = elementText(reader);
        else if (name == QLatin1String("Endpoint")) info.endpoint = elementText(reader);
    }
    return info;
}

QVector<ObjectStorageBucket> parseS3BucketsXml(const QByteArray &xml) {
    QVector<ObjectStorageBucket> buckets;
    QXmlStreamReader reader(xml);
    while (!reader.atEnd()) {
        reader.readNext();
        if (reader.isStartElement() && reader.name() == QLatin1String("Bucket")) {
            ObjectStorageBucket b;
            while (!reader.atEnd()) {
                reader.readNext();
                if (reader.isEndElement() && reader.name() == QLatin1String("Bucket"))
                    break;
                if (!reader.isStartElement())
                    continue;
                if (reader.name() == QLatin1String("Name")) b.name = elementText(reader);
                else if (reader.name() == QLatin1String("CreationDate")) b.createdAt = elementText(reader);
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
        if (tag == QLatin1String("IsTruncated")) {
            out.truncated = elementText(reader).compare(QLatin1String("true"), Qt::CaseInsensitive) == 0;
        } else if (tag == QLatin1String("NextContinuationToken")) {
            out.nextContinuationToken = elementText(reader);
        } else if (tag == QLatin1String("CommonPrefixes")) {
            QString folderPrefix;
            while (!reader.atEnd()) {
                reader.readNext();
                if (reader.isEndElement() && reader.name() == QLatin1String("CommonPrefixes"))
                    break;
                if (reader.isStartElement() && reader.name() == QLatin1String("Prefix"))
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
        } else if (tag == QLatin1String("Contents")) {
            ObjectStorageEntry entry;
            while (!reader.atEnd()) {
                reader.readNext();
                if (reader.isEndElement() && reader.name() == QLatin1String("Contents"))
                    break;
                if (!reader.isStartElement())
                    continue;
                const auto field = reader.name();
                if (field == QLatin1String("Key")) entry.key = reader.readElementText();
                else if (field == QLatin1String("Size")) entry.size = reader.readElementText().toLongLong();
                else if (field == QLatin1String("LastModified")) entry.lastModified = elementText(reader);
                else if (field == QLatin1String("StorageClass")) entry.storageClass = elementText(reader);
                else if (field == QLatin1String("ETag")) {
                    entry.etag = elementText(reader);
                    if (entry.etag.startsWith('"') && entry.etag.endsWith('"') && entry.etag.size() >= 2)
                        entry.etag = entry.etag.mid(1, int(entry.etag.size()) - 2);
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

ObjectStorageMetadata parseS3HeadHeaders(const QList<QPair<QByteArray, QByteArray>> &rawHeaders) {
    ObjectStorageMetadata m;
    for (const auto &pair : rawHeaders) {
        const QByteArray key = pair.first.trimmed().toLower();
        const QString val = QString::fromUtf8(pair.second).trimmed();
        if (key == "content-length") m.contentLength = val.toLongLong();
        else if (key == "content-type") m.contentType = val;
        else if (key == "etag") {
            m.etag = val;
            if (m.etag.startsWith('"') && m.etag.endsWith('"') && m.etag.size() >= 2)
                m.etag = m.etag.mid(1, int(m.etag.size()) - 2);
        } else if (key == "last-modified") m.lastModified = val;
        else if (key == "cache-control") m.cacheControl = val;
        else if (key == "content-disposition") m.contentDisposition = val;
        else if (key == "content-encoding") m.contentEncoding = val;
        else if (key == "x-amz-storage-class") m.storageClass = val;
        else if (key == "x-amz-version-id") m.versionId = val;
        else if (key == "x-amz-server-side-encryption") m.encryption = val;
        else if (key.startsWith("x-amz-meta-"))
            m.userMetadata.insert(QString::fromUtf8(key.mid(11)), val);
    }
    return m;
}

QVector<ObjectStorageVersionEntry> parseS3ObjectVersionsXml(const QByteArray &xml) {
    QVector<ObjectStorageVersionEntry> entries;
    QXmlStreamReader reader(xml);
    while (!reader.atEnd()) {
        reader.readNext();
        if (!reader.isStartElement())
            continue;
        const bool isVersion = (reader.name() == QLatin1String("Version"));
        const bool isMarker = (reader.name() == QLatin1String("DeleteMarker"));
        if (!isVersion && !isMarker)
            continue;
        const QString closeTag = isVersion ? QStringLiteral("Version") : QStringLiteral("DeleteMarker");
        ObjectStorageVersionEntry e;
        e.deleteMarker = isMarker;
        while (!reader.atEnd()) {
            reader.readNext();
            if (reader.isEndElement() && reader.name() == closeTag)
                break;
            if (!reader.isStartElement())
                continue;
            const auto f = reader.name();
            if (f == QLatin1String("Key")) e.key = reader.readElementText();
            else if (f == QLatin1String("VersionId")) e.versionId = elementText(reader);
            else if (f == QLatin1String("IsLatest"))
                e.isLatest = elementText(reader).compare(QLatin1String("true"), Qt::CaseInsensitive) == 0;
            else if (f == QLatin1String("LastModified")) e.lastModified = elementText(reader);
            else if (f == QLatin1String("Size")) e.size = reader.readElementText().toLongLong();
            else if (f == QLatin1String("StorageClass")) e.storageClass = elementText(reader);
            else if (f == QLatin1String("ETag")) {
                e.etag = elementText(reader);
                if (e.etag.startsWith('"') && e.etag.endsWith('"') && e.etag.size() >= 2)
                    e.etag = e.etag.mid(1, int(e.etag.size()) - 2);
            }
        }
        if (!e.key.isEmpty())
            entries.append(std::move(e));
    }
    return entries;
}

ObjectStorageAcl parseS3AclXml(const QByteArray &xml) {
    ObjectStorageAcl acl;
    QXmlStreamReader reader(xml);
    while (!reader.atEnd()) {
        reader.readNext();
        if (!reader.isStartElement())
            continue;
        if (reader.name() == QLatin1String("Owner")) {
            while (!reader.atEnd()) {
                reader.readNext();
                if (reader.isEndElement() && reader.name() == QLatin1String("Owner"))
                    break;
                if (reader.isStartElement() && (reader.name() == QLatin1String("DisplayName") ||
                                                (reader.name() == QLatin1String("ID") && acl.owner.isEmpty()))) {
                    const QString txt = elementText(reader);
                    if (!txt.isEmpty()) acl.owner = txt;
                }
            }
        } else if (reader.name() == QLatin1String("Grant")) {
            ObjectStorageAclGrant g;
            while (!reader.atEnd()) {
                reader.readNext();
                if (reader.isEndElement() && reader.name() == QLatin1String("Grant"))
                    break;
                if (!reader.isStartElement())
                    continue;
                if (reader.name() == QLatin1String("Permission")) g.permission = elementText(reader);
                else if (reader.name() == QLatin1String("URI")) g.grantee = elementText(reader);
                else if (reader.name() == QLatin1String("DisplayName")) {
                    const QString dn = elementText(reader);
                    if (!dn.isEmpty()) g.grantee = dn;
                } else if (reader.name() == QLatin1String("ID") && g.grantee.isEmpty()) {
                    g.grantee = elementText(reader);
                }
            }
            if (!g.permission.isEmpty())
                acl.grants.append(std::move(g));
        }
    }
    bool allUsersRead = false;
    bool allUsersWrite = false;
    for (const auto &g : acl.grants) {
        if (g.grantee.contains(QLatin1String("AllUsers"))) {
            if (g.permission == QLatin1String("READ") || g.permission == QLatin1String("FULL_CONTROL"))
                allUsersRead = true;
            if (g.permission == QLatin1String("WRITE") || g.permission == QLatin1String("FULL_CONTROL"))
                allUsersWrite = true;
        }
    }
    if (allUsersRead && allUsersWrite) acl.inferredCannedAcl = QStringLiteral("public-read-write");
    else if (allUsersRead) acl.inferredCannedAcl = QStringLiteral("public-read");
    else acl.inferredCannedAcl = QStringLiteral("private");
    return acl;
}

BucketVersioningState parseS3VersioningXml(const QByteArray &xml) {
    QXmlStreamReader reader(xml);
    while (!reader.atEnd()) {
        reader.readNext();
        if (reader.isStartElement() && reader.name() == QLatin1String("Status")) {
            const QString status = elementText(reader);
            if (status.compare(QLatin1String("Enabled"), Qt::CaseInsensitive) == 0)
                return BucketVersioningState::Enabled;
            if (status.compare(QLatin1String("Suspended"), Qt::CaseInsensitive) == 0)
                return BucketVersioningState::Suspended;
        }
    }
    return BucketVersioningState::Unconfigured;
}

QByteArray buildS3VersioningXml(bool enabled) {
    QByteArray out;
    QXmlStreamWriter w(&out);
    w.writeStartDocument();
    w.writeStartElement(QStringLiteral("VersioningConfiguration"));
    w.writeDefaultNamespace(QStringLiteral("http://s3.amazonaws.com/doc/2006-03-01/"));
    w.writeTextElement(QStringLiteral("Status"), enabled ? QStringLiteral("Enabled") : QStringLiteral("Suspended"));
    w.writeEndElement();
    w.writeEndDocument();
    return out;
}

QByteArray buildS3CreateBucketXml(const QString &region) {
    const QString r = region.trimmed();
    if (r.isEmpty() || r == QLatin1String("us-east-1") || r == QLatin1String("auto") || r == QLatin1String("default"))
        return {};
    QByteArray out;
    QXmlStreamWriter w(&out);
    w.writeStartDocument();
    w.writeStartElement(QStringLiteral("CreateBucketConfiguration"));
    w.writeDefaultNamespace(QStringLiteral("http://s3.amazonaws.com/doc/2006-03-01/"));
    w.writeTextElement(QStringLiteral("LocationConstraint"), r);
    w.writeEndElement();
    w.writeEndDocument();
    return out;
}

QMap<QString, QString> parseS3TaggingXml(const QByteArray &xml) {
    QMap<QString, QString> tags;
    QXmlStreamReader reader(xml);
    while (!reader.atEnd()) {
        reader.readNext();
        if (reader.isStartElement() && reader.name() == QLatin1String("Tag")) {
            QString k, v;
            while (!reader.atEnd()) {
                reader.readNext();
                if (reader.isEndElement() && reader.name() == QLatin1String("Tag"))
                    break;
                if (!reader.isStartElement())
                    continue;
                if (reader.name() == QLatin1String("Key")) k = elementText(reader);
                else if (reader.name() == QLatin1String("Value")) v = reader.readElementText();
            }
            if (!k.isEmpty())
                tags.insert(k, v);
        }
    }
    return tags;
}

QByteArray buildS3TaggingXml(const QMap<QString, QString> &tags) {
    QByteArray out;
    QXmlStreamWriter w(&out);
    w.writeStartDocument();
    w.writeStartElement(QStringLiteral("Tagging"));
    w.writeStartElement(QStringLiteral("TagSet"));
    for (auto it = tags.cbegin(); it != tags.cend(); ++it) {
        if (it.key().trimmed().isEmpty())
            continue;
        w.writeStartElement(QStringLiteral("Tag"));
        w.writeTextElement(QStringLiteral("Key"), it.key().trimmed());
        w.writeTextElement(QStringLiteral("Value"), it.value());
        w.writeEndElement();
    }
    w.writeEndElement();
    w.writeEndElement();
    w.writeEndDocument();
    return out;
}

QByteArray buildS3DeleteObjectsXml(const QStringList &keys, QByteArray *contentMd5Out) {
    QByteArray out;
    QXmlStreamWriter w(&out);
    w.writeStartDocument();
    w.writeStartElement(QStringLiteral("Delete"));
    w.writeTextElement(QStringLiteral("Quiet"), QStringLiteral("false"));
    for (const QString &k : keys) {
        if (k.isEmpty())
            continue;
        w.writeStartElement(QStringLiteral("Object"));
        w.writeTextElement(QStringLiteral("Key"), k);
        w.writeEndElement();
    }
    w.writeEndElement();
    w.writeEndDocument();
    if (contentMd5Out)
        *contentMd5Out = QCryptographicHash::hash(out, QCryptographicHash::Md5).toBase64();
    return out;
}

S3BatchDeleteResult parseS3DeleteObjectsResultXml(const QByteArray &xml) {
    S3BatchDeleteResult res;
    QXmlStreamReader reader(xml);
    while (!reader.atEnd()) {
        reader.readNext();
        if (!reader.isStartElement())
            continue;
        if (reader.name() == QLatin1String("Deleted")) {
            QString key;
            while (!reader.atEnd()) {
                reader.readNext();
                if (reader.isEndElement() && reader.name() == QLatin1String("Deleted"))
                    break;
                if (reader.isStartElement() && reader.name() == QLatin1String("Key"))
                    key = reader.readElementText();
            }
            if (!key.isEmpty())
                res.deleted.append(key);
        } else if (reader.name() == QLatin1String("Error")) {
            QString key, msg;
            while (!reader.atEnd()) {
                reader.readNext();
                if (reader.isEndElement() && reader.name() == QLatin1String("Error"))
                    break;
                if (!reader.isStartElement())
                    continue;
                if (reader.name() == QLatin1String("Key")) key = reader.readElementText();
                else if (reader.name() == QLatin1String("Message")) msg = elementText(reader);
                else if (reader.name() == QLatin1String("Code") && msg.isEmpty()) msg = elementText(reader);
            }
            res.errors.append({key, msg});
        }
    }
    return res;
}

QString parseS3InitiateMultipartXml(const QByteArray &xml) {
    QXmlStreamReader reader(xml);
    while (!reader.atEnd()) {
        reader.readNext();
        if (reader.isStartElement() && reader.name() == QLatin1String("UploadId"))
            return elementText(reader);
    }
    return {};
}

QByteArray buildS3CompleteMultipartXml(const QVector<S3MultipartPart> &parts) {
    QByteArray out;
    QXmlStreamWriter w(&out);
    w.writeStartDocument();
    w.writeStartElement(QStringLiteral("CompleteMultipartUpload"));
    for (const auto &p : parts) {
        QString etag = p.etag.trimmed();
        if (!etag.startsWith('"')) etag.prepend('"');
        if (!etag.endsWith('"')) etag.append('"');
        w.writeStartElement(QStringLiteral("Part"));
        w.writeTextElement(QStringLiteral("PartNumber"), QString::number(p.partNumber));
        w.writeTextElement(QStringLiteral("ETag"), etag);
        w.writeEndElement();
    }
    w.writeEndElement();
    w.writeEndDocument();
    return out;
}

QVector<S3MultipartUploadInfo> parseS3ListMultipartUploadsXml(const QByteArray &xml) {
    QVector<S3MultipartUploadInfo> uploads;
    QXmlStreamReader reader(xml);
    while (!reader.atEnd()) {
        reader.readNext();
        if (reader.isStartElement() && reader.name() == QLatin1String("Upload")) {
            S3MultipartUploadInfo u;
            while (!reader.atEnd()) {
                reader.readNext();
                if (reader.isEndElement() && reader.name() == QLatin1String("Upload"))
                    break;
                if (!reader.isStartElement())
                    continue;
                if (reader.name() == QLatin1String("Key")) u.key = reader.readElementText();
                else if (reader.name() == QLatin1String("UploadId")) u.uploadId = elementText(reader);
                else if (reader.name() == QLatin1String("Initiated")) u.initiated = elementText(reader);
            }
            if (!u.uploadId.isEmpty())
                uploads.append(std::move(u));
        }
    }
    return uploads;
}

QString defaultBucketPolicyTemplate(const QString &bucket, bool publicRead) {
    const QString b = bucket.trimmed().isEmpty() ? QStringLiteral("my-bucket") : bucket.trimmed();
    QJsonObject stmt{
        {QStringLiteral("Sid"), publicRead ? QStringLiteral("AllowPublicRead") : QStringLiteral("DenyPublicAccess")},
        {QStringLiteral("Effect"), publicRead ? QStringLiteral("Allow") : QStringLiteral("Deny")},
        {QStringLiteral("Principal"), QStringLiteral("*")},
        {QStringLiteral("Action"), QJsonArray{QStringLiteral("s3:GetObject")}},
        {QStringLiteral("Resource"), QJsonArray{QStringLiteral("arn:aws:s3:::%1/*").arg(b)}}
    };
    QJsonObject doc{
        {QStringLiteral("Version"), QStringLiteral("2012-10-17")},
        {QStringLiteral("Statement"), QJsonArray{stmt}}
    };
    return QString::fromUtf8(QJsonDocument(doc).toJson(QJsonDocument::Indented));
}

QString defaultBucketCorsXmlTemplate() {
    return QStringLiteral(
        "<CORSConfiguration>\n"
        "  <CORSRule>\n"
        "    <AllowedOrigin>*</AllowedOrigin>\n"
        "    <AllowedMethod>GET</AllowedMethod>\n"
        "    <AllowedMethod>PUT</AllowedMethod>\n"
        "    <AllowedMethod>POST</AllowedMethod>\n"
        "    <AllowedMethod>DELETE</AllowedMethod>\n"
        "    <AllowedMethod>HEAD</AllowedMethod>\n"
        "    <AllowedHeader>*</AllowedHeader>\n"
        "    <ExposeHeader>ETag</ExposeHeader>\n"
        "    <MaxAgeSeconds>3600</MaxAgeSeconds>\n"
        "  </CORSRule>\n"
        "</CORSConfiguration>\n");
}

bool isValidS3BucketName(const QString &name, QString *reasonOut) {
    const QString n = name.trimmed();
    if (n.size() < 3 || n.size() > 63) {
        if (reasonOut) *reasonOut = quesail::trText(QStringLiteral("存储桶名称长度需在 3 到 63 个字符之间"));
        return false;
    }
    static const QRegularExpression pattern(QStringLiteral("^[a-z0-9][a-z0-9.-]*[a-z0-9]$"));
    if (!pattern.match(n).hasMatch() || n.contains(QStringLiteral(".."))) {
        if (reasonOut) *reasonOut = quesail::trText(QStringLiteral("仅支持小写字母、数字、连字符和点，且不能以符号开头或结尾"));
        return false;
    }
    if (reasonOut) reasonOut->clear();
    return true;
}

} // namespace quesail
