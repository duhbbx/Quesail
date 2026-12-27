// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/object_storage.hpp"

#include "quesail/i18n.hpp"

#include <QCryptographicHash>
#include <QRegularExpression>
#include <QUrlQuery>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>
#include <algorithm>
#include <cstring>

namespace quesail {
namespace {

quint16 readLe16(const char *p) {
    return static_cast<quint16>(static_cast<unsigned char>(p[0])) |
           (static_cast<quint16>(static_cast<unsigned char>(p[1])) << 8);
}

quint32 readLe32(const char *p) {
    return static_cast<quint32>(static_cast<unsigned char>(p[0])) |
           (static_cast<quint32>(static_cast<unsigned char>(p[1])) << 8) |
           (static_cast<quint32>(static_cast<unsigned char>(p[2])) << 16) |
           (static_cast<quint32>(static_cast<unsigned char>(p[3])) << 24);
}

QString readLocalElemText(QXmlStreamReader &reader) {
    return reader.readElementText(QXmlStreamReader::IncludeChildElements).trimmed();
}

} // namespace

// ============================================================================
// Lifecycle XML (#4)
// ============================================================================

QVector<S3LifecycleRule> parseS3LifecycleXml(const QByteArray &xml) {
    QVector<S3LifecycleRule> rules;
    QXmlStreamReader reader(xml);
    S3LifecycleRule current;
    bool inRule = false;
    bool inFilter = false;
    bool inExpiration = false;
    bool inTransition = false;
    bool inAbort = false;

    while (!reader.atEnd()) {
        const auto token = reader.readNext();
        if (token == QXmlStreamReader::StartElement) {
            const QString tag = reader.name().toString();
            if (tag == QLatin1String("Rule")) {
                inRule = true;
                current = S3LifecycleRule{};
            } else if (!inRule) {
                continue;
            } else if (tag == QLatin1String("ID")) {
                current.id = readLocalElemText(reader);
            } else if (tag == QLatin1String("Filter")) {
                inFilter = true;
            } else if (tag == QLatin1String("Prefix") && (inFilter || !inExpiration)) {
                current.prefix = readLocalElemText(reader);
            } else if (tag == QLatin1String("Status")) {
                current.enabled = readLocalElemText(reader).compare(QLatin1String("Enabled"), Qt::CaseInsensitive) == 0;
            } else if (tag == QLatin1String("Expiration")) {
                inExpiration = true;
            } else if (tag == QLatin1String("Transition")) {
                inTransition = true;
            } else if (tag == QLatin1String("AbortIncompleteMultipartUpload")) {
                inAbort = true;
            } else if (tag == QLatin1String("Days")) {
                const int days = readLocalElemText(reader).toInt();
                if (inExpiration) current.expirationDays = days;
                else if (inTransition) current.transitionDays = days;
            } else if (tag == QLatin1String("StorageClass") && inTransition) {
                current.transitionStorageClass = readLocalElemText(reader);
            } else if (tag == QLatin1String("DaysAfterInitiation") && inAbort) {
                current.abortIncompleteDays = readLocalElemText(reader).toInt();
            }
        } else if (token == QXmlStreamReader::EndElement) {
            const QString tag = reader.name().toString();
            if (tag == QLatin1String("Rule") && inRule) {
                rules.append(current);
                inRule = false;
            } else if (tag == QLatin1String("Filter")) {
                inFilter = false;
            } else if (tag == QLatin1String("Expiration")) {
                inExpiration = false;
            } else if (tag == QLatin1String("Transition")) {
                inTransition = false;
            } else if (tag == QLatin1String("AbortIncompleteMultipartUpload")) {
                inAbort = false;
            }
        }
    }
    return rules;
}

QByteArray buildS3LifecycleXml(const QVector<S3LifecycleRule> &rules, QByteArray *contentMd5Out) {
    QByteArray out;
    QXmlStreamWriter w(&out);
    w.setAutoFormatting(false);
    w.writeStartElement(QStringLiteral("LifecycleConfiguration"));
    for (int i = 0; i < int(rules.size()); ++i) {
        const auto &r = rules.at(i);
        w.writeStartElement(QStringLiteral("Rule"));
        const QString id = r.id.trimmed().isEmpty() ? QStringLiteral("rule-%1").arg(i + 1) : r.id.trimmed();
        w.writeTextElement(QStringLiteral("ID"), id);
        w.writeStartElement(QStringLiteral("Filter"));
        w.writeTextElement(QStringLiteral("Prefix"), r.prefix.trimmed());
        w.writeEndElement(); // Filter
        w.writeTextElement(QStringLiteral("Status"), r.enabled ? QStringLiteral("Enabled") : QStringLiteral("Disabled"));
        if (r.transitionDays > 0 && !r.transitionStorageClass.trimmed().isEmpty()) {
            w.writeStartElement(QStringLiteral("Transition"));
            w.writeTextElement(QStringLiteral("Days"), QString::number(r.transitionDays));
            w.writeTextElement(QStringLiteral("StorageClass"), r.transitionStorageClass.trimmed());
            w.writeEndElement();
        }
        if (r.expirationDays > 0) {
            w.writeStartElement(QStringLiteral("Expiration"));
            w.writeTextElement(QStringLiteral("Days"), QString::number(r.expirationDays));
            w.writeEndElement();
        }
        if (r.abortIncompleteDays > 0) {
            w.writeStartElement(QStringLiteral("AbortIncompleteMultipartUpload"));
            w.writeTextElement(QStringLiteral("DaysAfterInitiation"), QString::number(r.abortIncompleteDays));
            w.writeEndElement();
        }
        w.writeEndElement(); // Rule
    }
    w.writeEndElement(); // LifecycleConfiguration
    if (contentMd5Out)
        *contentMd5Out = QCryptographicHash::hash(out, QCryptographicHash::Md5).toBase64();
    return out;
}

// ============================================================================
// Restore Archive Object (#6)
// ============================================================================

QByteArray buildS3RestoreObjectXml(int days, const QString &tier) {
    const int clampedDays = std::max(1, std::min(365, days));
    const QString effTier = tier.trimmed().isEmpty() ? QStringLiteral("Standard") : tier.trimmed();
    QByteArray out;
    QXmlStreamWriter w(&out);
    w.setAutoFormatting(false);
    w.writeStartElement(QStringLiteral("RestoreRequest"));
    w.writeDefaultNamespace(QStringLiteral("http://s3.amazonaws.com/doc/2006-03-01/"));
    w.writeTextElement(QStringLiteral("Days"), QString::number(clampedDays));
    w.writeStartElement(QStringLiteral("GlacierJobParameters"));
    w.writeTextElement(QStringLiteral("Tier"), effTier);
    w.writeEndElement();
    w.writeEndElement();
    return out;
}

QString parseS3RestoreStatusHeader(const QString &rawHeader) {
    const QString s = rawHeader.trimmed();
    if (s.isEmpty()) return {};
    if (s.contains(QLatin1String("ongoing-request=\"true\""), Qt::CaseInsensitive))
        return quesail::trText(QStringLiteral("解冻中"));
    const QRegularExpression expiryRx(QStringLiteral("expiry-date=\"([^\"]+)\""),
                                      QRegularExpression::CaseInsensitiveOption);
    const auto m = expiryRx.match(s);
    if (m.hasMatch())
        return quesail::trText(QStringLiteral("已解冻（有效期至 %1）")).arg(m.captured(1));
    return s;
}

// ============================================================================
// Static Website Hosting (#8)
// ============================================================================

S3WebsiteConfig parseS3WebsiteXml(const QByteArray &xml) {
    S3WebsiteConfig cfg;
    QXmlStreamReader reader(xml);
    bool inIndex = false;
    bool inError = false;
    while (!reader.atEnd()) {
        const auto token = reader.readNext();
        if (token == QXmlStreamReader::StartElement) {
            const QString tag = reader.name().toString();
            if (tag == QLatin1String("IndexDocument")) inIndex = true;
            else if (tag == QLatin1String("ErrorDocument")) inError = true;
            else if (tag == QLatin1String("Suffix") && inIndex) cfg.indexDocument = readLocalElemText(reader);
            else if (tag == QLatin1String("Key") && inError) cfg.errorDocument = readLocalElemText(reader);
        } else if (token == QXmlStreamReader::EndElement) {
            const QString tag = reader.name().toString();
            if (tag == QLatin1String("IndexDocument")) inIndex = false;
            else if (tag == QLatin1String("ErrorDocument")) inError = false;
        }
    }
    return cfg;
}

QByteArray buildS3WebsiteXml(const S3WebsiteConfig &config) {
    QByteArray out;
    QXmlStreamWriter w(&out);
    w.setAutoFormatting(false);
    w.writeStartElement(QStringLiteral("WebsiteConfiguration"));
    w.writeDefaultNamespace(QStringLiteral("http://s3.amazonaws.com/doc/2006-03-01/"));
    if (!config.indexDocument.trimmed().isEmpty()) {
        w.writeStartElement(QStringLiteral("IndexDocument"));
        w.writeTextElement(QStringLiteral("Suffix"), config.indexDocument.trimmed());
        w.writeEndElement();
    }
    if (!config.errorDocument.trimmed().isEmpty()) {
        w.writeStartElement(QStringLiteral("ErrorDocument"));
        w.writeTextElement(QStringLiteral("Key"), config.errorDocument.trimmed());
        w.writeEndElement();
    }
    w.writeEndElement();
    return out;
}

// ============================================================================
// Remote ZIP EOCD & Central Directory Parser (#7)
// ============================================================================

bool parseZipEndOfCentralDirectory(const QByteArray &tailBytes,
                                   qint64 fileSize,
                                   qint64 *cdOffsetOut,
                                   qint64 *cdSizeOut) {
    Q_UNUSED(fileSize);
    const int n = int(tailBytes.size());
    if (n < 22) return false;
    const char *raw = tailBytes.constData();
    const int minPos = std::max(0, n - 65557);
    for (int i = n - 22; i >= minPos; --i) {
        if (static_cast<unsigned char>(raw[i]) == 0x50 &&
            static_cast<unsigned char>(raw[i + 1]) == 0x4b &&
            static_cast<unsigned char>(raw[i + 2]) == 0x05 &&
            static_cast<unsigned char>(raw[i + 3]) == 0x06) {
            const quint16 commentLen = readLe16(raw + i + 20);
            if (i + 22 + int(commentLen) > n) continue;
            const quint32 cdSize = readLe32(raw + i + 12);
            const quint32 cdOffset = readLe32(raw + i + 16);
            if (cdSize == 0xFFFFFFFFu || cdOffset == 0xFFFFFFFFu)
                return false; // ZIP64 unsupported in compact range inspector
            if (cdOffsetOut) *cdOffsetOut = static_cast<qint64>(cdOffset);
            if (cdSizeOut) *cdSizeOut = static_cast<qint64>(cdSize);
            return true;
        }
    }
    return false;
}

QVector<ZipCentralEntry> parseZipCentralDirectory(const QByteArray &cdBytes) {
    QVector<ZipCentralEntry> entries;
    const int n = int(cdBytes.size());
    const char *raw = cdBytes.constData();
    int pos = 0;
    while (pos + 46 <= n) {
        if (static_cast<unsigned char>(raw[pos]) != 0x50 ||
            static_cast<unsigned char>(raw[pos + 1]) != 0x4b ||
            static_cast<unsigned char>(raw[pos + 2]) != 0x01 ||
            static_cast<unsigned char>(raw[pos + 3]) != 0x02) {
            break;
        }
        const quint32 compSize = readLe32(raw + pos + 20);
        const quint32 uncompSize = readLe32(raw + pos + 24);
        const quint16 nameLen = readLe16(raw + pos + 28);
        const quint16 extraLen = readLe16(raw + pos + 30);
        const quint16 commentLen = readLe16(raw + pos + 32);
        const int nextPos = pos + 46 + int(nameLen) + int(extraLen) + int(commentLen);
        if (nextPos > n) break;

        ZipCentralEntry entry;
        entry.name = QString::fromUtf8(raw + pos + 46, int(nameLen));
        entry.compressedSize = compSize;
        entry.uncompressedSize = uncompSize;
        entry.isDir = entry.name.endsWith(QLatin1Char('/'));
        entries.append(entry);
        pos = nextPos;
    }
    return entries;
}

// ============================================================================
// Cloud Image Processing & CDN Purge Hints (#8)
// ============================================================================

QString buildImageProcessUrl(const ObjectStorageProfile &profile,
                             const QString &bucket,
                             const QString &objectKey,
                             int width,
                             int quality,
                             const QString &format) {
    const QString base = buildObjectPublicUrl(profile, bucket, objectKey);
    if (base.isEmpty()) return {};
    const QString fmt = format.trimmed().toLower();
    if (width <= 0 && quality <= 0 && fmt.isEmpty()) return base;

    QString spec;
    switch (profile.provider) {
    case ObjectStorageProvider::AliyunOss:
    case ObjectStorageProvider::HuaweiObs: {
        QStringList ops;
        if (width > 0) ops.append(QStringLiteral("resize,w_%1").arg(width));
        if (quality > 0) ops.append(QStringLiteral("quality,q_%1").arg(std::clamp(quality, 1, 100)));
        if (!fmt.isEmpty()) ops.append(QStringLiteral("format,%1").arg(fmt));
        spec = QStringLiteral("x-oss-process=image/") + ops.join(QLatin1Char('/'));
        break;
    }
    case ObjectStorageProvider::QiniuKodo: {
        QStringList ops;
        ops.append(QStringLiteral("imageView2/2"));
        if (width > 0) ops.append(QStringLiteral("w/%1").arg(width));
        if (quality > 0) ops.append(QStringLiteral("q/%1").arg(std::clamp(quality, 1, 100)));
        if (!fmt.isEmpty()) ops.append(QStringLiteral("format/%1").arg(fmt));
        spec = ops.join(QLatin1Char('/'));
        break;
    }
    case ObjectStorageProvider::TencentCos: {
        QStringList ops;
        ops.append(QStringLiteral("imageMogr2"));
        if (width > 0) ops.append(QStringLiteral("thumbnail/%1x").arg(width));
        if (quality > 0) ops.append(QStringLiteral("quality/%1").arg(std::clamp(quality, 1, 100)));
        if (!fmt.isEmpty()) ops.append(QStringLiteral("format/%1").arg(fmt));
        spec = ops.join(QLatin1Char('/'));
        break;
    }
    default:
        return base;
    }
    return base + (base.contains(QLatin1Char('?')) ? QLatin1Char('&') : QLatin1Char('?')) + spec;
}

QString buildCdnPurgeCommandHint(const ObjectStorageProfile &profile, const QStringList &urls) {
    QStringList clean;
    for (const QString &u : urls) {
        const QString t = u.trimmed();
        if (!t.isEmpty()) clean.append(t);
    }
    if (clean.isEmpty()) return {};
    const QString joined = clean.join(QLatin1Char(','));
    switch (profile.provider) {
    case ObjectStorageProvider::QiniuKodo:
        return QStringLiteral("qshell cdnrefresh -i <<'EOF'\n%1\nEOF").arg(clean.join(QLatin1Char('\n')));
    case ObjectStorageProvider::AliyunOss:
        return QStringLiteral("aliyun cdn RefreshObjectCaches --ObjectPath '%1' --ObjectType File").arg(clean.join(QLatin1Char('\n')));
    case ObjectStorageProvider::TencentCos:
        return QStringLiteral("tccli cdn PurgeUrlsCache --Urls '[\"%1\"]'").arg(clean.join(QStringLiteral("\",\"")));
    case ObjectStorageProvider::HuaweiObs:
        return QStringLiteral("hcloud CDN CreateRefreshTasks --refresh_task.urls '[\"%1\"]'").arg(clean.join(QStringLiteral("\",\"")));
    case ObjectStorageProvider::CloudflareR2:
        return QStringLiteral("curl -X POST 'https://api.cloudflare.com/client/v4/zones/<ZONE_ID>/purge_cache' -H 'Authorization: Bearer <TOKEN>' -H 'Content-Type: application/json' -d '{\"files\":[\"%1\"]}'")
            .arg(clean.join(QStringLiteral("\",\"")));
    default:
        return QStringLiteral("# %1\n%2").arg(joined, clean.join(QLatin1Char('\n')));
    }
}

// ============================================================================
// WebDAV Protocol Helpers (#8)
// ============================================================================

QUrl buildWebDavUrl(const ObjectStorageProfile &profile, const QString &path) {
    QString ep = profile.endpoint.trimmed();
    if (ep.isEmpty()) ep = QStringLiteral("127.0.0.1");
    if (!ep.startsWith(QLatin1String("http://"), Qt::CaseInsensitive) &&
        !ep.startsWith(QLatin1String("https://"), Qt::CaseInsensitive)) {
        ep = (profile.useTls ? QStringLiteral("https://") : QStringLiteral("http://")) + ep;
    }
    QUrl url(ep);
    QString basePath = url.path();
    while (basePath.endsWith(QLatin1Char('/'))) basePath.chop(1);

    QString rel = path.trimmed();
    while (rel.startsWith(QLatin1Char('/'))) rel = rel.mid(1);

    QString fullPath = basePath;
    if (!rel.isEmpty() && rel != QLatin1String("/")) {
        const QStringList segs = rel.split(QLatin1Char('/'), Qt::SkipEmptyParts);
        for (const QString &seg : segs)
            fullPath += QLatin1Char('/') + QString::fromLatin1(QUrl::toPercentEncoding(seg));
        if (path.endsWith(QLatin1Char('/')) && !fullPath.endsWith(QLatin1Char('/')))
            fullPath += QLatin1Char('/');
    } else if (fullPath.isEmpty()) {
        fullPath = QStringLiteral("/");
    }
    url.setPath(fullPath, QUrl::TolerantMode);
    return url;
}

QByteArray webDavAuthHeader(const ObjectStorageProfile &profile) {
    if (profile.accessKeyId.trimmed().isEmpty() && profile.secretAccessKey.isEmpty())
        return {};
    const QByteArray creds = profile.accessKeyId.trimmed().toUtf8() + ':' + profile.secretAccessKey.toUtf8();
    return QByteArrayLiteral("Basic ") + creds.toBase64();
}

QVector<ObjectStorageEntry> parseWebDavPropfindXml(const QByteArray &xml, const QString &requestPath) {
    QVector<ObjectStorageEntry> out;
    QString normReq = QUrl::fromPercentEncoding(requestPath.toUtf8());
    while (normReq.endsWith(QLatin1Char('/')) && normReq.size() > 1) normReq.chop(1);

    QXmlStreamReader reader(xml);
    bool inResponse = false;
    bool inResourceType = false;
    QString href;
    bool isCol = false;
    qint64 contentLen = 0;
    QString lastMod;
    QString etag;

    while (!reader.atEnd()) {
        const auto token = reader.readNext();
        if (token == QXmlStreamReader::StartElement) {
            const QString tag = reader.name().toString().toLower();
            if (tag == QLatin1String("response")) {
                inResponse = true;
                inResourceType = false;
                href.clear();
                isCol = false;
                contentLen = 0;
                lastMod.clear();
                etag.clear();
            } else if (!inResponse) {
                continue;
            } else if (tag == QLatin1String("href")) {
                href = QUrl::fromPercentEncoding(readLocalElemText(reader).toUtf8());
            } else if (tag == QLatin1String("resourcetype")) {
                inResourceType = true;
            } else if (tag == QLatin1String("collection") && inResourceType) {
                isCol = true;
            } else if (tag == QLatin1String("getcontentlength")) {
                contentLen = readLocalElemText(reader).toLongLong();
            } else if (tag == QLatin1String("getlastmodified")) {
                lastMod = readLocalElemText(reader);
            } else if (tag == QLatin1String("getetag")) {
                etag = readLocalElemText(reader);
            }
        } else if (token == QXmlStreamReader::EndElement) {
            const QString tag = reader.name().toString().toLower();
            if (tag == QLatin1String("resourcetype")) {
                inResourceType = false;
            } else if (tag == QLatin1String("response") && inResponse) {
                inResponse = false;
                QString itemPath = QUrl(href).path();
                if (itemPath.isEmpty()) itemPath = href;
                QString trimmedItem = itemPath;
                while (trimmedItem.endsWith(QLatin1Char('/')) && trimmedItem.size() > 1) trimmedItem.chop(1);
                if (trimmedItem == normReq || trimmedItem.isEmpty())
                    continue;
                const int slash = trimmedItem.lastIndexOf(QLatin1Char('/'));
                const QString name = slash >= 0 ? trimmedItem.mid(slash + 1) : trimmedItem;
                if (name.isEmpty()) continue;

                ObjectStorageEntry e;
                e.folder = isCol || itemPath.endsWith(QLatin1Char('/'));
                e.displayName = name;
                QString key = trimmedItem;
                while (key.startsWith(QLatin1Char('/'))) key = key.mid(1);
                if (e.folder && !key.endsWith(QLatin1Char('/'))) key += QLatin1Char('/');
                e.key = key;
                e.size = e.folder ? 0 : contentLen;
                e.lastModified = lastMod;
                e.etag = etag;
                out.append(e);
            }
        }
    }
    return out;
}

} // namespace quesail
