// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "database_types.hpp"

#include <QByteArray>
#include <QDateTime>
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QPair>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVector>

namespace quesail {

struct ConnectionProfile;
struct DriverInfo;

enum class ObjectStorageProvider {
    AmazonS3,
    AliyunOss,
    TencentCos,
    QiniuKodo,
    MinIo,
    RustFs,
    CephRgw,
    HuaweiObs,
    CloudflareR2,
    CustomS3,
    WebDav,
    AzureBlob,
    GoogleCloudStorage,
    WebHdfs,
    Ftp,
    Smb,
    Sftp,
    BackblazeB2,
    Wasabi,
    BaiduBos,
    JdOss
};

struct ObjectStorageRegionPreset {
    QString region;
    QString label;
    QString endpoint;
};

struct ObjectStorageProviderCapabilities {
    bool versioning = true;
    bool acl = true;
    bool policy = true;
    bool cors = true;
    bool tagging = true;
    bool multipart = true;
    bool storageClass = true;
    QStringList storageClasses;
};

QString objectStorageProviderName(ObjectStorageProvider provider);
QString objectStorageProviderKey(ObjectStorageProvider provider);
ObjectStorageProvider objectStorageProviderFromKey(const QString &key);
QString objectStorageDefaultEndpointHint(ObjectStorageProvider provider);
QString objectStorageDefaultRegion(ObjectStorageProvider provider);
bool objectStorageDefaultPathStyle(ObjectStorageProvider provider);
bool objectStorageDefaultTls(ObjectStorageProvider provider);
int objectStorageDefaultPort(ObjectStorageProvider provider);
QVector<ObjectStorageRegionPreset> objectStorageRegionPresets(ObjectStorageProvider provider);
ObjectStorageProviderCapabilities objectStorageProviderCapabilities(ObjectStorageProvider provider);
ObjectStorageProvider objectStorageProviderForKind(DatabaseKind kind);
QVector<ObjectStorageProvider> allObjectStorageProviders();
QVector<DriverInfo> objectStorageDriverInfos();

struct ObjectStorageProfile {
    QString id;
    QString name;
    ObjectStorageProvider provider = ObjectStorageProvider::MinIo;
    QString endpoint;
    QString region = QStringLiteral("us-east-1");
    QString bucket;
    QString customDomain;
    QString accessKeyId;
    QString secretAccessKey; // Session-only; never written to persistent storage.
    QString sessionToken;    // Session-only STS token; never written to persistent storage.
    bool pathStyle = true;
    bool useTls = true;
    bool ignoreSslErrors = false;
};

ObjectStorageProfile objectStorageProfileFromConnection(const ConnectionProfile &profile);
QJsonObject objectStorageProfileJson(const ObjectStorageProfile &profile);
ObjectStorageProfile readObjectStorageProfile(const QJsonObject &json);

struct SignedS3Request {
    QUrl url;
    QMap<QByteArray, QByteArray> headers;
};

SignedS3Request signS3Request(const ObjectStorageProfile &profile,
                              const QByteArray &method,
                              const QString &bucket,
                              const QString &objectKey,
                              const QMap<QString, QString> &queryParams = {},
                              const QByteArray &payload = {},
                              const QByteArray &contentType = {},
                              const QDateTime &utcTimestamp = {},
                              const QMap<QByteArray, QByteArray> &extraHeaders = {},
                              bool unsignedPayload = false);

QUrl presignS3Url(const ObjectStorageProfile &profile,
                  const QByteArray &method,
                  const QString &bucket,
                  const QString &objectKey,
                  int expiresSeconds = 3600,
                  const QMap<QString, QString> &extraQuery = {},
                  const QDateTime &utcTimestamp = {});

QString buildObjectPublicUrl(const ObjectStorageProfile &profile,
                             const QString &bucket,
                             const QString &objectKey);
QString buildS3Uri(const QString &bucket, const QString &objectKey);
QByteArray buildS3CopySourceHeader(const QString &sourceBucket, const QString &sourceKey);
QByteArray guessObjectContentType(const QString &fileNameOrKey);

struct ObjectStorageBucket {
    QString name;
    QString createdAt;
};

struct ObjectStorageEntry {
    QString key;
    QString displayName;
    bool folder = false;
    qint64 size = 0;
    QString lastModified;
    QString etag;
    QString storageClass;
};

struct ObjectStorageListResult {
    QVector<ObjectStorageEntry> entries;
    bool truncated = false;
    QString nextContinuationToken;
};

struct S3ErrorInfo {
    QString code;
    QString message;
    QString requestId;
    QString endpoint;
    QString friendlySummary() const;
};

struct ObjectStorageMetadata {
    qint64 contentLength = -1;
    QString contentType;
    QString etag;
    QString lastModified;
    QString cacheControl;
    QString contentDisposition;
    QString contentEncoding;
    QString storageClass;
    QString versionId;
    QString encryption;
    QMap<QString, QString> userMetadata;
};

struct ObjectStorageVersionEntry {
    QString key;
    QString versionId;
    bool isLatest = false;
    bool deleteMarker = false;
    qint64 size = 0;
    QString lastModified;
    QString etag;
    QString storageClass;
};

struct ObjectStorageAclGrant {
    QString grantee;
    QString permission;
};

struct ObjectStorageAcl {
    QString owner;
    QVector<ObjectStorageAclGrant> grants;
    QString inferredCannedAcl;
};

enum class BucketVersioningState {
    Unconfigured,
    Enabled,
    Suspended
};

struct S3BatchDeleteResult {
    QStringList deleted;
    QVector<QPair<QString, QString>> errors;
};

struct S3MultipartPart {
    int partNumber = 0;
    QString etag;
};

struct S3MultipartUploadInfo {
    QString key;
    QString uploadId;
    QString initiated;
};

QVector<ObjectStorageBucket> parseS3BucketsXml(const QByteArray &xml);
ObjectStorageListResult parseS3ListObjectsV2Xml(const QByteArray &xml,
                                                const QString &prefix = {});
S3ErrorInfo parseS3ErrorXml(const QByteArray &xml);
ObjectStorageMetadata parseS3HeadHeaders(const QList<QPair<QByteArray, QByteArray>> &rawHeaders);
QVector<ObjectStorageVersionEntry> parseS3ObjectVersionsXml(const QByteArray &xml);
ObjectStorageAcl parseS3AclXml(const QByteArray &xml);
BucketVersioningState parseS3VersioningXml(const QByteArray &xml);
QByteArray buildS3VersioningXml(bool enabled);
QByteArray buildS3CreateBucketXml(const QString &region);
QMap<QString, QString> parseS3TaggingXml(const QByteArray &xml);
QByteArray buildS3TaggingXml(const QMap<QString, QString> &tags);
QByteArray buildS3DeleteObjectsXml(const QStringList &keys, QByteArray *contentMd5Out = nullptr);
S3BatchDeleteResult parseS3DeleteObjectsResultXml(const QByteArray &xml);
QString parseS3InitiateMultipartXml(const QByteArray &xml);
QByteArray buildS3CompleteMultipartXml(const QVector<S3MultipartPart> &parts);
QVector<S3MultipartUploadInfo> parseS3ListMultipartUploadsXml(const QByteArray &xml);
QString defaultBucketPolicyTemplate(const QString &bucket, bool publicRead);
QString defaultBucketCorsXmlTemplate();
bool isValidS3BucketName(const QString &name, QString *reasonOut = nullptr);

QString normalizeObjectStoragePrefix(const QString &prefix);
QString parentObjectStoragePrefix(const QString &prefix);

// ---- Advanced S3 protocol (#4, #6, #7, #8) ----
struct S3LifecycleRule {
    QString id;
    QString prefix;
    bool enabled = true;
    int expirationDays = 0;          // 0 = disabled
    int transitionDays = 0;          // 0 = disabled
    QString transitionStorageClass;  // e.g. STANDARD_IA, GLACIER, IA, Archive
    int abortIncompleteDays = 0;     // 0 = disabled
};

QVector<S3LifecycleRule> parseS3LifecycleXml(const QByteArray &xml);
QByteArray buildS3LifecycleXml(const QVector<S3LifecycleRule> &rules,
                               QByteArray *contentMd5Out = nullptr);

QByteArray buildS3RestoreObjectXml(int days, const QString &tier = QStringLiteral("Standard"));
QString parseS3RestoreStatusHeader(const QString &rawHeader);

struct S3WebsiteConfig {
    QString indexDocument;
    QString errorDocument;
};

S3WebsiteConfig parseS3WebsiteXml(const QByteArray &xml);
QByteArray buildS3WebsiteXml(const S3WebsiteConfig &config);

struct ZipCentralEntry {
    QString name;
    quint64 compressedSize = 0;
    quint64 uncompressedSize = 0;
    bool isDir = false;
};

bool parseZipEndOfCentralDirectory(const QByteArray &tailBytes,
                                   qint64 fileSize,
                                   qint64 *cdOffsetOut,
                                   qint64 *cdSizeOut);
QVector<ZipCentralEntry> parseZipCentralDirectory(const QByteArray &cdBytes);

QString buildImageProcessUrl(const ObjectStorageProfile &profile,
                             const QString &bucket,
                             const QString &objectKey,
                             int width = 0,
                             int quality = 0,
                             const QString &format = {});
QString buildCdnPurgeCommandHint(const ObjectStorageProfile &profile,
                                 const QStringList &urls);

// ---- WebDAV protocol helpers (#8) ----
QUrl buildWebDavUrl(const ObjectStorageProfile &profile, const QString &path = {});
QByteArray webDavAuthHeader(const ObjectStorageProfile &profile);
QVector<ObjectStorageEntry> parseWebDavPropfindXml(const QByteArray &xml,
                                                   const QString &requestPath = {});

} // namespace quesail
