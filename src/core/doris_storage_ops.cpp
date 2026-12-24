// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/doris_storage_ops.hpp"

#include "quesail/doris_dba.hpp"
#include "quesail/i18n.hpp"

#include <QStringList>
#include <QVariant>

#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {

constexpr int kMinS3MaxConnections = 1;
constexpr int kMaxS3MaxConnections = 10000;
constexpr int kMinS3RequestTimeoutMs = 100;
constexpr int kMaxS3RequestTimeoutMs = 600000;

bool containsControlChars(const QString &text) {
    for (int i = 0; i < int(text.size()); ++i) {
        const ushort ch = text.at(i).unicode();
        if (ch == 0 || ch < 0x20 || ch == 0x7f)
            return true;
    }
    return false;
}

void ensureSingleLineValue(const QString &value, const QString &label, bool required) {
    if (required && value.trimmed().isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("%1不能为空")).arg(label).toStdString());
    }
    if (containsControlChars(value)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1包含非法控制字符")).arg(label).toStdString());
    }
}

QString quoteDoubleString(const QString &value, const QString &label, bool required = false) {
    ensureSingleLineValue(value, label, required);
    QString escaped = value;
    escaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    escaped.replace(QLatin1Char('"'), QStringLiteral("\\\""));
    return QLatin1Char('"') + escaped + QLatin1Char('"');
}

QString propertyLine(const QString &key, const QString &value, const QString &label, bool required = false) {
    return QStringLiteral("    \"%1\" = %2")
        .arg(key, quoteDoubleString(value, label, required));
}

int findColumnIndex(const QueryResult &result, const QStringList &candidates) {
    for (int c = 0; c < int(candidates.size()); ++c) {
        const QString &candidate = candidates.at(c);
        for (int i = 0; i < int(result.columns.size()); ++i) {
            if (result.columns.at(i).trimmed().compare(candidate, Qt::CaseInsensitive) == 0)
                return i;
        }
    }
    return -1;
}

QVariant cellAt(const QVector<QVariant> &row, int index) {
    if (index < 0 || index >= int(row.size()))
        return {};
    return row.at(index);
}

QString stringCell(const QVector<QVariant> &row, int index) {
    const QVariant v = cellAt(row, index);
    if (!v.isValid() || v.isNull())
        return {};
    return v.toString();
}

bool boolCell(const QVector<QVariant> &row, int index) {
    const QVariant v = cellAt(row, index);
    if (!v.isValid() || v.isNull())
        return false;
    if (v.userType() == QMetaType::Bool)
        return v.toBool();
    bool ok = false;
    const qint64 n = v.toLongLong(&ok);
    if (ok)
        return n != 0;
    const QString s = v.toString().trimmed().toLower();
    return s == QLatin1String("true") || s == QLatin1String("yes") ||
           s == QLatin1String("1") || s == QLatin1String("on");
}

int clampInt(int value, int minVal, int maxVal) {
    return std::max(minVal, std::min(value, maxVal));
}

} // namespace

// ---------------------------------------------------------------------------
// 1. External Resources (S3 / HDFS)
// ---------------------------------------------------------------------------

QString buildDorisShowResourcesSql() {
    return QStringLiteral("SHOW RESOURCES;");
}

QVector<DorisResourceInfo> parseDorisResources(const QueryResult &result) {
    QVector<DorisResourceInfo> out;
    const int iName = findColumnIndex(result, QStringList{QStringLiteral("name")});
    const int iType = findColumnIndex(result, QStringList{
                                                  QStringLiteral("resourcetype"),
                                                  QStringLiteral("type"),
                                              });
    const int iItem = findColumnIndex(result, QStringList{QStringLiteral("item")});
    const int iValue = findColumnIndex(result, QStringList{QStringLiteral("value")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        DorisResourceInfo info;
        info.name = stringCell(row, iName);
        info.type = stringCell(row, iType);
        info.item = stringCell(row, iItem);
        info.value = stringCell(row, iValue);
        out.append(info);
    }
    return out;
}

QString buildDorisCreateS3ResourceSql(const DorisS3ResourceSpec &spec, bool redactSecrets) {
    const QString nameTrimmed = spec.name.trimmed();
    const QString endpointTrimmed = spec.endpoint.trimmed();
    const QString regionTrimmed = spec.region.trimmed();
    const QString bucketTrimmed = spec.bucket.trimmed();
    const QString rootPathTrimmed = spec.rootPath.trimmed();
    const QString accessKeyTrimmed = spec.accessKey.trimmed();

    const QString quotedName = quoteDoubleString(
        nameTrimmed, trText(QStringLiteral("S3 资源名称")), true);
    ensureSingleLineValue(endpointTrimmed, trText(QStringLiteral("S3 Endpoint")), true);
    ensureSingleLineValue(regionTrimmed, trText(QStringLiteral("S3 Region")), true);
    ensureSingleLineValue(bucketTrimmed, trText(QStringLiteral("S3 Bucket")), true);
    ensureSingleLineValue(rootPathTrimmed, trText(QStringLiteral("S3 Root Path")), false);
    ensureSingleLineValue(accessKeyTrimmed, trText(QStringLiteral("S3 Access Key")), false);
    if (!redactSecrets)
        ensureSingleLineValue(spec.secretKey, trText(QStringLiteral("S3 Secret Key")), false);

    const int maxConn = clampInt(spec.maxConnections, kMinS3MaxConnections, kMaxS3MaxConnections);
    const int timeoutMs = clampInt(spec.requestTimeoutMs, kMinS3RequestTimeoutMs, kMaxS3RequestTimeoutMs);

    QStringList props;
    props.append(propertyLine(QStringLiteral("type"), QStringLiteral("s3"),
                              trText(QStringLiteral("资源类型")), true));
    props.append(propertyLine(QStringLiteral("s3.endpoint"), endpointTrimmed,
                              trText(QStringLiteral("S3 Endpoint")), true));
    props.append(propertyLine(QStringLiteral("s3.region"), regionTrimmed,
                              trText(QStringLiteral("S3 Region")), true));
    props.append(propertyLine(QStringLiteral("s3.bucket"), bucketTrimmed,
                              trText(QStringLiteral("S3 Bucket")), true));
    if (!rootPathTrimmed.isEmpty()) {
        props.append(propertyLine(QStringLiteral("s3.root.path"), rootPathTrimmed,
                                  trText(QStringLiteral("S3 Root Path"))));
    }
    if (!accessKeyTrimmed.isEmpty()) {
        props.append(propertyLine(QStringLiteral("s3.access_key"), accessKeyTrimmed,
                                  trText(QStringLiteral("S3 Access Key"))));
    }
    const QString secretValue = redactSecrets ? QStringLiteral("***") : spec.secretKey;
    props.append(propertyLine(QStringLiteral("s3.secret_key"), secretValue,
                              trText(QStringLiteral("S3 Secret Key"))));
    props.append(propertyLine(QStringLiteral("use_path_style"),
                              spec.usePathStyle ? QStringLiteral("true") : QStringLiteral("false"),
                              QStringLiteral("use_path_style")));
    props.append(propertyLine(QStringLiteral("s3.connection.maximum"), QString::number(maxConn),
                              QStringLiteral("s3.connection.maximum")));
    props.append(propertyLine(QStringLiteral("s3.connection.request.timeout"), QString::number(timeoutMs),
                              QStringLiteral("s3.connection.request.timeout")));

    return QStringLiteral("CREATE EXTERNAL RESOURCE %1\nPROPERTIES (\n%2\n);")
        .arg(quotedName, props.join(QStringLiteral(",\n")));
}

QString buildDorisDropResourceSql(const QString &name) {
    const QString quotedName = quoteDoubleString(
        name.trimmed(), trText(QStringLiteral("资源名称")), true);
    return QStringLiteral("DROP RESOURCE %1;").arg(quotedName);
}

// ---------------------------------------------------------------------------
// 2. Cold/Hot Storage Policies
// ---------------------------------------------------------------------------

QString buildDorisShowStoragePoliciesSql() {
    return QStringLiteral("SHOW STORAGE POLICY;");
}

QVector<DorisStoragePolicyInfo> parseDorisStoragePolicies(const QueryResult &result) {
    QVector<DorisStoragePolicyInfo> out;
    const int iName = findColumnIndex(result, QStringList{
                                                  QStringLiteral("policyname"),
                                                  QStringLiteral("name"),
                                              });
    const int iId = findColumnIndex(result, QStringList{QStringLiteral("id")});
    const int iVersion = findColumnIndex(result, QStringList{QStringLiteral("version")});
    const int iType = findColumnIndex(result, QStringList{QStringLiteral("type")});
    const int iResource = findColumnIndex(result, QStringList{
                                                      QStringLiteral("storageresource"),
                                                      QStringLiteral("resource"),
                                                  });
    const int iDatetime = findColumnIndex(result, QStringList{
                                                      QStringLiteral("cooldowndatetime"),
                                                  });
    const int iTtl = findColumnIndex(result, QStringList{QStringLiteral("cooldownttl")});
    const int iProps = findColumnIndex(result, QStringList{QStringLiteral("properties")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        DorisStoragePolicyInfo info;
        info.policyName = stringCell(row, iName);
        info.id = stringCell(row, iId);
        info.version = stringCell(row, iVersion);
        info.type = stringCell(row, iType);
        info.storageResource = stringCell(row, iResource);
        info.cooldownDatetime = stringCell(row, iDatetime);
        info.cooldownTtl = stringCell(row, iTtl);
        info.properties = stringCell(row, iProps);
        out.append(info);
    }
    return out;
}

QString buildDorisCreateStoragePolicySql(const DorisStoragePolicySpec &spec) {
    const QString quotedName = quoteDorisIdentifier(
        spec.name.trimmed(), trText(QStringLiteral("存储策略名称")));
    const QString resourceTrimmed = spec.storageResource.trimmed();
    ensureSingleLineValue(resourceTrimmed, trText(QStringLiteral("存储资源名称")), true);
    const QString datetimeTrimmed = spec.cooldownDatetime.trimmed();
    ensureSingleLineValue(datetimeTrimmed, trText(QStringLiteral("冷却时间")), false);

    if (spec.cooldownTtlSec < 0) {
        throw std::runtime_error(
            trText(QStringLiteral("冷却 TTL 不能为负数")).toStdString());
    }
    if (spec.cooldownTtlSec == 0 && datetimeTrimmed.isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("冷却 TTL 与冷却时间至少需填写一项")).toStdString());
    }

    QStringList props;
    props.append(propertyLine(QStringLiteral("storage_resource"), resourceTrimmed,
                              trText(QStringLiteral("存储资源名称")), true));
    if (spec.cooldownTtlSec > 0) {
        props.append(propertyLine(QStringLiteral("cooldown_ttl"),
                                  QString::number(spec.cooldownTtlSec),
                                  QStringLiteral("cooldown_ttl")));
    }
    if (!datetimeTrimmed.isEmpty()) {
        props.append(propertyLine(QStringLiteral("cooldown_datetime"),
                                  datetimeTrimmed,
                                  trText(QStringLiteral("冷却时间"))));
    }

    return QStringLiteral("CREATE STORAGE POLICY %1\nPROPERTIES (\n%2\n);")
        .arg(quotedName, props.join(QStringLiteral(",\n")));
}

QString buildDorisAlterTableStoragePolicySql(const QString &dbName,
                                             const QString &tableName,
                                             const QString &policyName) {
    const QString qualified = formatDorisQualifiedName(
        dbName, tableName, trText(QStringLiteral("表名")));
    const QString quotedPolicy = quoteDoubleString(
        policyName.trimmed(), trText(QStringLiteral("存储策略名称")), true);
    return QStringLiteral("ALTER TABLE %1 SET (\"storage_policy\" = %2);")
        .arg(qualified, quotedPolicy);
}

QString buildDorisDropStoragePolicySql(const QString &name) {
    const QString quotedName = quoteDorisIdentifier(
        name.trimmed(), trText(QStringLiteral("存储策略名称")));
    return QStringLiteral("DROP STORAGE POLICY %1;").arg(quotedName);
}

// ---------------------------------------------------------------------------
// 3. Doris 3.0 Storage Vaults
// ---------------------------------------------------------------------------

QString buildDorisShowStorageVaultsSql() {
    return QStringLiteral("SHOW STORAGE VAULTS;");
}

QVector<DorisStorageVaultInfo> parseDorisStorageVaults(const QueryResult &result) {
    QVector<DorisStorageVaultInfo> out;
    const int iName = findColumnIndex(result, QStringList{
                                                  QStringLiteral("vaultname"),
                                                  QStringLiteral("name"),
                                              });
    const int iId = findColumnIndex(result, QStringList{
                                                QStringLiteral("vaultid"),
                                                QStringLiteral("id"),
                                            });
    const int iProps = findColumnIndex(result, QStringList{QStringLiteral("properties")});
    const int iDefault = findColumnIndex(result, QStringList{
                                                     QStringLiteral("isdefault"),
                                                     QStringLiteral("is_default"),
                                                 });

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        DorisStorageVaultInfo info;
        info.name = stringCell(row, iName);
        info.id = stringCell(row, iId);
        info.properties = stringCell(row, iProps);
        info.isDefault = boolCell(row, iDefault);
        out.append(info);
    }
    return out;
}

QString buildDorisCreateStorageVaultSql(const DorisStorageVaultSpec &spec, bool redactSecrets) {
    const QString quotedName = quoteDorisIdentifier(
        spec.name.trimmed(), trText(QStringLiteral("Storage Vault 名称")));
    const QString typeUpper = spec.type.trimmed().toUpper();
    QStringList props;

    if (typeUpper == QLatin1String("S3")) {
        const QString endpointTrimmed = spec.endpoint.trimmed();
        const QString regionTrimmed = spec.region.trimmed();
        const QString bucketTrimmed = spec.bucket.trimmed();
        const QString prefixTrimmed = spec.prefix.trimmed();
        const QString accessKeyTrimmed = spec.accessKey.trimmed();

        ensureSingleLineValue(endpointTrimmed, trText(QStringLiteral("S3 Endpoint")), true);
        ensureSingleLineValue(regionTrimmed, trText(QStringLiteral("S3 Region")), true);
        ensureSingleLineValue(bucketTrimmed, trText(QStringLiteral("S3 Bucket")), true);
        ensureSingleLineValue(prefixTrimmed, trText(QStringLiteral("路径前缀")), false);
        ensureSingleLineValue(accessKeyTrimmed, trText(QStringLiteral("S3 Access Key")), false);
        if (!redactSecrets)
            ensureSingleLineValue(spec.secretKey, trText(QStringLiteral("S3 Secret Key")), false);

        props.append(propertyLine(QStringLiteral("type"), QStringLiteral("S3"),
                                  trText(QStringLiteral("Vault 类型")), true));
        props.append(propertyLine(QStringLiteral("s3.endpoint"), endpointTrimmed,
                                  trText(QStringLiteral("S3 Endpoint")), true));
        props.append(propertyLine(QStringLiteral("s3.region"), regionTrimmed,
                                  trText(QStringLiteral("S3 Region")), true));
        props.append(propertyLine(QStringLiteral("s3.bucket"), bucketTrimmed,
                                  trText(QStringLiteral("S3 Bucket")), true));
        if (!prefixTrimmed.isEmpty()) {
            props.append(propertyLine(QStringLiteral("s3.root.path"), prefixTrimmed,
                                      trText(QStringLiteral("路径前缀"))));
        }
        if (!accessKeyTrimmed.isEmpty()) {
            props.append(propertyLine(QStringLiteral("s3.access_key"), accessKeyTrimmed,
                                      trText(QStringLiteral("S3 Access Key"))));
        }
        const QString secretValue = redactSecrets ? QStringLiteral("***") : spec.secretKey;
        props.append(propertyLine(QStringLiteral("s3.secret_key"), secretValue,
                                  trText(QStringLiteral("S3 Secret Key"))));
        props.append(propertyLine(QStringLiteral("use_path_style"),
                                  spec.usePathStyle ? QStringLiteral("true") : QStringLiteral("false"),
                                  QStringLiteral("use_path_style")));
    } else if (typeUpper == QLatin1String("HDFS")) {
        const QString fsNameTrimmed = spec.fsName.trimmed();
        const QString prefixTrimmed = spec.prefix.trimmed();
        const QString hadoopUserTrimmed = spec.hadoopUser.trimmed();

        ensureSingleLineValue(fsNameTrimmed, trText(QStringLiteral("HDFS fs.defaultFS")), true);
        ensureSingleLineValue(prefixTrimmed, trText(QStringLiteral("路径前缀")), false);
        ensureSingleLineValue(hadoopUserTrimmed, trText(QStringLiteral("Hadoop 用户名")), false);

        props.append(propertyLine(QStringLiteral("type"), QStringLiteral("HDFS"),
                                  trText(QStringLiteral("Vault 类型")), true));
        props.append(propertyLine(QStringLiteral("fs.defaultFS"), fsNameTrimmed,
                                  trText(QStringLiteral("HDFS fs.defaultFS")), true));
        if (!prefixTrimmed.isEmpty()) {
            props.append(propertyLine(QStringLiteral("path_prefix"), prefixTrimmed,
                                      trText(QStringLiteral("路径前缀"))));
        }
        if (!hadoopUserTrimmed.isEmpty()) {
            props.append(propertyLine(QStringLiteral("hadoop.username"), hadoopUserTrimmed,
                                      trText(QStringLiteral("Hadoop 用户名"))));
        }
    } else {
        throw std::runtime_error(
            trText(QStringLiteral("不支持的 Storage Vault 类型：%1（仅支持 S3 或 HDFS）"))
                .arg(spec.type.trimmed())
                .toStdString());
    }

    return QStringLiteral("CREATE STORAGE VAULT IF NOT EXISTS %1\nPROPERTIES (\n%2\n);")
        .arg(quotedName, props.join(QStringLiteral(",\n")));
}

QString buildDorisSetDefaultStorageVaultSql(const QString &name) {
    const QString quotedName = quoteDorisIdentifier(
        name.trimmed(), trText(QStringLiteral("Storage Vault 名称")));
    return QStringLiteral("SET %1 AS DEFAULT STORAGE VAULT;").arg(quotedName);
}

// ---------------------------------------------------------------------------
// 4. Compute Groups (Doris 3.0 Decoupled Storage-Compute)
// ---------------------------------------------------------------------------

QString buildDorisShowComputeGroupsSql() {
    return QStringLiteral("SHOW COMPUTE GROUPS;");
}

QVector<DorisComputeGroupInfo> parseDorisComputeGroups(const QueryResult &result) {
    QVector<DorisComputeGroupInfo> out;
    const int iName = findColumnIndex(result, QStringList{
                                                  QStringLiteral("name"),
                                                  QStringLiteral("computegroupname"),
                                              });
    const int iType = findColumnIndex(result, QStringList{QStringLiteral("type")});
    const int iBackends = findColumnIndex(result, QStringList{
                                                      QStringLiteral("backends"),
                                                      QStringLiteral("nodes"),
                                                  });
    const int iState = findColumnIndex(result, QStringList{
                                                   QStringLiteral("state"),
                                                   QStringLiteral("status"),
                                               });
    const int iProps = findColumnIndex(result, QStringList{QStringLiteral("properties")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        DorisComputeGroupInfo info;
        info.name = stringCell(row, iName);
        info.type = stringCell(row, iType);
        info.backends = stringCell(row, iBackends);
        info.state = stringCell(row, iState);
        info.properties = stringCell(row, iProps);
        out.append(info);
    }
    return out;
}

} // namespace quesail
