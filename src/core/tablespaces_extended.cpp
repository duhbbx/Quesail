// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "tablespaces_internal.hpp"

#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"

#include <QHash>
#include <QSet>
#include <QVariantList>
#include <QVariantMap>
#include <stdexcept>

namespace quesail {
namespace {
using Action = TablespaceAction;
using Family = TablespaceFamily;

[[noreturn]] void failExt(const QString &message) {
    throw std::runtime_error(message.toStdString());
}

QueryResult execBounded(Database &db, const QString &sql, const Cancellation &cancel, int maxRows = 1000) {
    if (cancel && cancel->load())
        failExt(quesail::trText(QStringLiteral("操作已停止")));
    QueryLimits limits{maxRows, 4 * 1024 * 1024, 32768};
    const auto result = db.execute(sql, limits, cancel);
    if (result.cancelled || (cancel && cancel->load()))
        failExt(quesail::trText(QStringLiteral("操作已停止")));
    if (!result.error.isEmpty())
        failExt(result.error);
    return result;
}

QString sqLiteral(QString value, bool unicodePrefix = false) {
    if (value.contains(QChar(0)))
        failExt(quesail::trText(QStringLiteral("值不能包含空字符")));
    value.replace(QLatin1Char('\''), QStringLiteral("''"));
    return (unicodePrefix ? QStringLiteral("N'") : QStringLiteral("'")) + value + QLatin1Char('\'');
}

QString requireNonEmpty(const QString &value, const QString &label) {
    const QString trimmed = value.trimmed();
    if (trimmed.isEmpty() || trimmed.contains(QChar(0)))
        failExt(quesail::trText(QStringLiteral("请填写%1。")).arg(label));
    return trimmed;
}

QString requireIdent(const QString &value, DatabaseKind driver, int maxBytes = 128) {
    const QString trimmed = value.trimmed();
    if (trimmed.isEmpty() || trimmed.contains(QChar(0)) || trimmed.toUtf8().size() > maxBytes)
        failExt(quesail::trText(QStringLiteral("名称不能为空，且长度不能超过 %1 字节")).arg(maxBytes));
    return quoteIdentifier(trimmed, driver);
}

int requireIntKey(const QString &key, const QString &label) {
    bool ok = false;
    const int value = key.trimmed().toInt(&ok);
    if (!ok || value < 0)
        failExt(quesail::trText(QStringLiteral("无法识别%1编号，请刷新目录后重试。")).arg(label));
    return value;
}

QString formatBytesReadable(qint64 bytes) {
    if (bytes <= 0)
        return QStringLiteral("0 B");
    const double kb = double(bytes) / 1024.0;
    if (kb < 1024.0)
        return QString::number(kb, 'f', kb < 10.0 ? 1 : 0) + QStringLiteral(" KiB");
    const double mb = kb / 1024.0;
    if (mb < 1024.0)
        return QString::number(mb, 'f', mb < 10.0 ? 1 : 0) + QStringLiteral(" MiB");
    const double gb = mb / 1024.0;
    if (gb < 1024.0)
        return QString::number(gb, 'f', 1) + QStringLiteral(" GiB");
    return QString::number(gb / 1024.0, 'f', 2) + QStringLiteral(" TiB");
}

QStringList parseClickHouseArray(const QVariant &cell) {
    if (cell.userType() == QMetaType::QStringList)
        return cell.toStringList();
    if (cell.userType() == QMetaType::QVariantList) {
        QStringList out;
        const auto list = cell.toList();
        for (int i = 0; i < int(list.size()); ++i) {
            const QString s = list.at(i).toString().trimmed();
            if (!s.isEmpty())
                out << s;
        }
        return out;
    }
    QString raw = cell.toString().trimmed();
    if (raw.startsWith(QLatin1Char('[')) && raw.endsWith(QLatin1Char(']')))
        raw = raw.mid(1, int(raw.size()) - 2);
    QStringList out;
    const auto parts = raw.split(QLatin1Char(','), Qt::SkipEmptyParts);
    for (int i = 0; i < int(parts.size()); ++i) {
        QString item = parts.at(i).trimmed();
        if (item.size() >= 2 &&
            ((item.front() == QLatin1Char('\'') && item.back() == QLatin1Char('\'')) ||
             (item.front() == QLatin1Char('"') && item.back() == QLatin1Char('"')))) {
            item = item.mid(1, int(item.size()) - 2);
        }
        if (!item.isEmpty())
            out << item;
    }
    return out;
}

bool isReservedExt(const CatalogNode &node, Family family) {
    if (node.tableProperties.value(QStringLiteral("system")).toBool())
        return true;
    const QString lower = node.object.toLower();
    if (family == Family::SqlServer)
        return lower == QLatin1String("primary");
    if (family == Family::Informix)
        return lower == QLatin1String("rootdbs") || lower == QLatin1String("plogdbs") ||
               lower == QLatin1String("llogdbs");
    if (family == Family::Oscar)
        return lower == QLatin1String("system") || lower == QLatin1String("sysaux") ||
               lower == QLatin1String("temp") || lower == QLatin1String("undo") ||
               lower == QLatin1String("roll") || lower == QLatin1String("sysaudit");
    if (family == Family::XuguDb)
        return lower == QLatin1String("system") || lower == QLatin1String("sysaux") ||
               lower == QLatin1String("temp") || lower == QLatin1String("undo") ||
               lower == QLatin1String("default");
    return false;
}

QString resolveSqlServerDatabase(Database &db, const ConnectionProfile &profile,
                                 const CatalogNode &node, const Cancellation &cancel) {
    if (!node.database.trimmed().isEmpty())
        return node.database.trimmed();
    if (!profile.database.trimmed().isEmpty())
        return profile.database.trimmed();
    const auto res = execBounded(db, QStringLiteral("SELECT DB_NAME()"), cancel, 2);
    const QString name = res.rows.value(0).value(0).toString().trimmed();
    if (name.isEmpty())
        failExt(quesail::trText(QStringLiteral("请先选择具体的 SQL Server 数据库。")));
    return name;
}

CatalogNode makeExtItem(const QString &kind, const QString &name, const QString &key,
                        const QString &detail, QVariantMap props, const QString &database = {}) {
    CatalogNode node;
    node.kind = kind;
    node.database = database;
    node.name = node.object = name;
    node.key = key;
    node.detail = detail;
    node.expandable = false;
    node.tableProperties = std::move(props);
    return node;
}

void addProp(QVector<QPair<QString, QString>> &props, const QString &label, const QVariant &value) {
    const QString text = value.toString();
    if (!text.isEmpty())
        props.append(qMakePair(label, text));
}

// ---------- SQL Server ----------

CatalogResult loadSqlServerFilegroups(Database &db, const ConnectionProfile &profile, const Cancellation &cancel) {
    CatalogResult out;
    const QString dbName = resolveSqlServerDatabase(db, profile, CatalogNode{}, cancel);
    const auto res = execBounded(
        db,
        QStringLiteral("SELECT fg.name, CAST(fg.data_space_id AS NVARCHAR(32)), fg.type_desc, "
                       "fg.is_default, fg.is_read_only "
                       "FROM sys.filegroups fg ORDER BY fg.data_space_id"),
        cancel, 1000);
    for (int i = 0; i < int(res.rows.size()); ++i) {
        const auto &row = res.rows.at(i);
        const QString name = row.value(0).toString();
        if (name.isEmpty())
            continue;
        const bool isDefault = row.value(3).toBool() || row.value(3).toInt() != 0;
        const bool isReadOnly = row.value(4).toBool() || row.value(4).toInt() != 0;
        const bool isPrimary = name.compare(QLatin1String("PRIMARY"), Qt::CaseInsensitive) == 0;
        QVariantMap props;
        props.insert(QStringLiteral("default"), isDefault);
        props.insert(QStringLiteral("readOnly"), isReadOnly);
        props.insert(QStringLiteral("system"), isPrimary);
        out.nodes.append(makeExtItem(QStringLiteral("filegroup"), name, row.value(1).toString(),
                                     row.value(2).toString(), std::move(props), dbName));
    }
    out.truncated = res.truncated || res.cellTruncated;
    return out;
}

CatalogObjectDetails readSqlServerFilegroupDetails(Database &db, const ConnectionProfile &profile,
                                                   const CatalogNode &baseline, const Cancellation &cancel) {
    CatalogObjectDetails details;
    const auto loaded = loadSqlServerFilegroups(db, profile, cancel);
    CatalogNode node = baseline;
    for (int i = 0; i < int(loaded.nodes.size()); ++i) {
        if (loaded.nodes.at(i).object == baseline.object) {
            node = loaded.nodes.at(i);
            break;
        }
    }
    const auto &fields = node.tableProperties;
    addProp(details.properties, quesail::trText(QStringLiteral("名称")), node.object);
    addProp(details.properties, quesail::trText(QStringLiteral("对象类型")), quesail::trText(QStringLiteral("文件组")));
    addProp(details.properties, quesail::trText(QStringLiteral("数据库")), node.database);
    addProp(details.properties, quesail::trText(QStringLiteral("连接")), profile.name);
    addProp(details.properties, quesail::trText(QStringLiteral("类型")), node.detail);
    addProp(details.properties, quesail::trText(QStringLiteral("默认文件组")),
            fields.value(QStringLiteral("default")).toBool() ? quesail::trText(QStringLiteral("是"))
                                                             : quesail::trText(QStringLiteral("否")));
    addProp(details.properties, quesail::trText(QStringLiteral("只读")),
            fields.value(QStringLiteral("readOnly")).toBool() ? quesail::trText(QStringLiteral("是"))
                                                              : quesail::trText(QStringLiteral("否")));
    if (fields.value(QStringLiteral("system")).toBool())
        addProp(details.properties, quesail::trText(QStringLiteral("系统文件组")), quesail::trText(QStringLiteral("是")));

    if (!node.key.trimmed().isEmpty()) {
        const int dsId = requireIntKey(node.key, quesail::trText(QStringLiteral("文件组")));
        const QString sql = QStringLiteral(
            "SELECT df.physical_name, CAST(df.size AS BIGINT) * 8192, "
            "CASE WHEN df.growth > 0 THEN 'YES' ELSE 'NO' END, "
            "df.name, "
            "CASE WHEN df.is_percent_growth = 1 THEN -df.growth ELSE CAST(df.growth AS BIGINT) * 8 END, "
            "CASE WHEN df.max_size < 0 THEN -1 ELSE CAST(df.max_size AS BIGINT) * 8192 END, "
            "df.state_desc "
            "FROM sys.database_files df WHERE df.data_space_id = %1 ORDER BY df.file_id")
            .arg(dsId);
        try {
            const auto files = execBounded(db, sql, cancel, 250);
            QVariantList selectable;
            for (int i = 0; i < int(files.rows.size()); ++i) {
                const auto &row = files.rows.at(i);
                const QString path = row.value(0).toString();
                const qint64 sizeBytes = row.value(1).toLongLong();
                const bool autoExt = row.value(2).toString().compare(QLatin1String("YES"), Qt::CaseInsensitive) == 0;
                const QString logical = row.value(3).toString();
                const qint64 growthVal = row.value(4).toLongLong();
                const qint64 maxBytes = row.value(5).toLongLong();
                const QString stateDesc = row.value(6).toString();
                const QString suffix = QString::number(i + 1);
                addProp(details.properties,
                        quesail::trText(QStringLiteral("数据库文件 %1")).arg(suffix),
                        logical.isEmpty() ? path : logical + QStringLiteral(" — ") + path);
                addProp(details.properties,
                        quesail::trText(QStringLiteral("文件大小（字节） %1")).arg(suffix),
                        QString::number(sizeBytes));
                const QString growthLabel = !autoExt ? quesail::trText(QStringLiteral("否"))
                    : growthVal < 0 ? quesail::trText(QStringLiteral("是 (%1%)")).arg(-growthVal)
                    : quesail::trText(QStringLiteral("是 (%1 KiB)")).arg(growthVal);
                QString statusText = stateDesc.isEmpty() ? growthLabel : stateDesc + QStringLiteral(" · ") + growthLabel;
                QVariantMap entry;
                entry.insert(QStringLiteral("path"), path);
                entry.insert(QStringLiteral("logicalName"), logical);
                entry.insert(QStringLiteral("sizeBytes"), sizeBytes);
                entry.insert(QStringLiteral("autoExtend"), autoExt);
                entry.insert(QStringLiteral("identity"), logical);
                entry.insert(QStringLiteral("stepKiB"), growthVal > 0 ? int(growthVal) : 0);
                entry.insert(QStringLiteral("limitBytes"), maxBytes);
                entry.insert(QStringLiteral("statusText"), statusText);
                selectable.append(entry);
            }
            details.settings.insert(QStringLiteral("files"), selectable);
            if (files.truncated || files.cellTruncated)
                details.warning = quesail::trText(QStringLiteral("数据库文件信息过多，已截断部分结果。"));
        } catch (const std::exception &ex) {
            if (cancel && cancel->load())
                throw;
            details.warning = quesail::trText(QStringLiteral("无法读取数据库文件信息。\n%1"))
                                  .arg(QString::fromUtf8(ex.what()));
        }
    }
    return details;
}

QString sqlServerFilegroupSql(const ConnectionProfile &profile, const CatalogNode &node,
                              const TablespaceRequest &req) {
    const QString dbName = !node.database.trimmed().isEmpty() ? node.database.trimmed() : profile.database.trimmed();
    if (dbName.isEmpty())
        failExt(quesail::trText(QStringLiteral("请先选择具体的 SQL Server 数据库。")));
    const QString dbId = quoteIdentifier(dbName, DatabaseKind::SQLServer);
    const Action a = req.action;
    if (a == Action::Create) {
        return QStringLiteral("ALTER DATABASE %1 ADD FILEGROUP %2")
            .arg(dbId, requireIdent(req.name, DatabaseKind::SQLServer));
    }
    const QString fgId = requireIdent(node.object, DatabaseKind::SQLServer);
    if (a == Action::Rename) {
        const QString target = requireNonEmpty(req.name, quesail::trText(QStringLiteral("新文件组名称")));
        if (target == node.object)
            failExt(quesail::trText(QStringLiteral("请输入不同的文件组名称。")));
        return QStringLiteral("ALTER DATABASE %1 MODIFY FILEGROUP %2 NAME = %3")
            .arg(dbId, fgId, requireIdent(target, DatabaseKind::SQLServer));
    }
    if (a == Action::SetDatabaseDefault) {
        return QStringLiteral("ALTER DATABASE %1 MODIFY FILEGROUP %2 DEFAULT").arg(dbId, fgId);
    }
    if (a == Action::ReadOnly) {
        return QStringLiteral("ALTER DATABASE %1 MODIFY FILEGROUP %2 READ_ONLY").arg(dbId, fgId);
    }
    if (a == Action::ReadWrite) {
        return QStringLiteral("ALTER DATABASE %1 MODIFY FILEGROUP %2 READ_WRITE").arg(dbId, fgId);
    }
    if (a == Action::AddFile) {
        const QString logical = requireNonEmpty(req.logicalFileName, quesail::trText(QStringLiteral("逻辑文件名")));
        const QString path = requireNonEmpty(req.location, quesail::trText(QStringLiteral("服务器文件路径")));
        if (req.sizeMiB < 1)
            failExt(quesail::trText(QStringLiteral("文件大小至少为 1 MiB。")));
        return QStringLiteral("ALTER DATABASE %1 ADD FILE (NAME = %2, FILENAME = %3, SIZE = %4MB) TO FILEGROUP %5")
            .arg(dbId, sqLiteral(logical, true), sqLiteral(path, true), QString::number(req.sizeMiB), fgId);
    }
    if (a == Action::ResizeFile) {
        const QString logical = requireNonEmpty(req.fileIdentity, quesail::trText(QStringLiteral("目标数据库文件")));
        if (req.sizeMiB < 1)
            failExt(quesail::trText(QStringLiteral("文件大小至少为 1 MiB。")));
        return QStringLiteral("ALTER DATABASE %1 MODIFY FILE (NAME = %2, SIZE = %3MB)")
            .arg(dbId, sqLiteral(logical, true), QString::number(req.sizeMiB));
    }
    if (a == Action::ConfigureFileGrowth) {
        const QString logical = requireNonEmpty(req.fileIdentity, quesail::trText(QStringLiteral("目标数据库文件")));
        if (!req.autoExtend) {
            return QStringLiteral("ALTER DATABASE %1 MODIFY FILE (NAME = %2, FILEGROWTH = 0)")
                .arg(dbId, sqLiteral(logical, true));
        }
        if (req.growthStepKiB < 64)
            failExt(quesail::trText(QStringLiteral("自动增长步长至少为 64 KiB。")));
        if (!req.growthUnlimited && req.growthLimitMiB < 1)
            failExt(quesail::trText(QStringLiteral("最大文件大小至少为 1 MiB。")));
        const QString maxClause = req.growthUnlimited
            ? QStringLiteral("UNLIMITED")
            : QStringLiteral("%1MB").arg(req.growthLimitMiB);
        return QStringLiteral("ALTER DATABASE %1 MODIFY FILE (NAME = %2, FILEGROWTH = %3KB, MAXSIZE = %4)")
            .arg(dbId, sqLiteral(logical, true), QString::number(req.growthStepKiB), maxClause);
    }
    if (a == Action::DropFile) {
        const QString logical = requireNonEmpty(req.fileIdentity, quesail::trText(QStringLiteral("目标数据库文件")));
        if (req.confirmation != logical)
            failExt(quesail::trText(QStringLiteral("请输入完整逻辑文件名确认删除。")));
        return QStringLiteral("ALTER DATABASE %1 REMOVE FILE %2")
            .arg(dbId, requireIdent(logical, DatabaseKind::SQLServer));
    }
    if (a == Action::Drop) {
        if (req.confirmation != node.object)
            failExt(quesail::trText(QStringLiteral("请输入完整文件组名称确认删除。")));
        return QStringLiteral("ALTER DATABASE %1 REMOVE FILEGROUP %2").arg(dbId, fgId);
    }
    failExt(quesail::trText(QStringLiteral("当前文件组或连接不支持此操作")));
}

// ---------- Informix / GBase 8s ----------

CatalogResult loadInformixDbspaces(Database &db, const Cancellation &cancel) {
    CatalogResult out;
    const auto res = execBounded(
        db,
        QStringLiteral("SELECT TRIM(name), CAST(dbsnum AS VARCHAR(32)), "
                       "CASE WHEN is_temp = 1 THEN 'TEMPORARY' "
                       "WHEN is_sbspace = 1 THEN 'SBSPACE' "
                       "WHEN is_blobspace = 1 THEN 'BLOBSPACE' "
                       "ELSE 'DBSPACE' END, pagesize, nchunks "
                       "FROM sysmaster:sysdbspaces ORDER BY dbsnum"),
        cancel, 1000);
    for (int i = 0; i < int(res.rows.size()); ++i) {
        const auto &row = res.rows.at(i);
        const QString name = row.value(0).toString().trimmed();
        if (name.isEmpty())
            continue;
        const QString lower = name.toLower();
        QVariantMap props;
        props.insert(QStringLiteral("pageSize"), row.value(3).toLongLong());
        props.insert(QStringLiteral("nchunks"), row.value(4).toInt());
        props.insert(QStringLiteral("system"),
                     lower == QLatin1String("rootdbs") || lower == QLatin1String("plogdbs") ||
                     lower == QLatin1String("llogdbs"));
        out.nodes.append(makeExtItem(QStringLiteral("tablespace"), name, row.value(1).toString().trimmed(),
                                     row.value(2).toString().trimmed(), std::move(props)));
    }
    out.truncated = res.truncated || res.cellTruncated;
    return out;
}

CatalogObjectDetails readInformixDbspaceDetails(Database &db, const ConnectionProfile &profile,
                                                  const CatalogNode &baseline, const Cancellation &cancel) {
    CatalogObjectDetails details;
    const auto loaded = loadInformixDbspaces(db, cancel);
    CatalogNode node = baseline;
    for (int i = 0; i < int(loaded.nodes.size()); ++i) {
        if (loaded.nodes.at(i).object == baseline.object) {
            node = loaded.nodes.at(i);
            break;
        }
    }
    const auto &fields = node.tableProperties;
    addProp(details.properties, quesail::trText(QStringLiteral("名称")), node.object);
    addProp(details.properties, quesail::trText(QStringLiteral("对象类型")), QStringLiteral("Dbspace"));
    addProp(details.properties, quesail::trText(QStringLiteral("连接")), profile.name);
    addProp(details.properties, quesail::trText(QStringLiteral("用途")), node.detail);
    addProp(details.properties, quesail::trText(QStringLiteral("Dbspace 编号")), node.key);
    addProp(details.properties, quesail::trText(QStringLiteral("页大小（字节）")), fields.value(QStringLiteral("pageSize")));
    addProp(details.properties, quesail::trText(QStringLiteral("Chunk 数量")), fields.value(QStringLiteral("nchunks")));
    if (isReservedExt(node, Family::Informix))
        addProp(details.properties, quesail::trText(QStringLiteral("系统 Dbspace")), quesail::trText(QStringLiteral("是")));

    if (!node.key.trimmed().isEmpty()) {
        const int dbsnum = requireIntKey(node.key, QStringLiteral("Dbspace"));
        const QString sql = QStringLiteral(
            "SELECT TRIM(fname), CAST(chksize AS BIGINT) * pagesize, "
            "CASE WHEN is_extendable = 1 THEN 'YES' ELSE 'NO' END, "
            "CAST(chknum AS VARCHAR(32)), CAST(nfree AS BIGINT) * pagesize "
            "FROM sysmaster:syschunks WHERE dbsnum = %1 ORDER BY chknum")
            .arg(dbsnum);
        try {
            const auto files = execBounded(db, sql, cancel, 250);
            QVariantList selectable;
            for (int i = 0; i < int(files.rows.size()); ++i) {
                const auto &row = files.rows.at(i);
                const QString path = row.value(0).toString().trimmed();
                const qint64 sizeBytes = row.value(1).toLongLong();
                const bool extendable = row.value(2).toString().compare(QLatin1String("YES"), Qt::CaseInsensitive) == 0;
                const QString chknum = row.value(3).toString().trimmed();
                const qint64 freeBytes = row.value(4).toLongLong();
                const QString suffix = QString::number(i + 1);
                addProp(details.properties, QStringLiteral("Chunk %1").arg(suffix), path);
                addProp(details.properties,
                        quesail::trText(QStringLiteral("Chunk 大小（字节） %1")).arg(suffix),
                        QString::number(sizeBytes));
                const QString statusText = quesail::trText(QStringLiteral("可用 %1 · %2"))
                    .arg(formatBytesReadable(freeBytes),
                         extendable ? quesail::trText(QStringLiteral("可扩展"))
                                    : quesail::trText(QStringLiteral("固定")));
                QVariantMap entry;
                entry.insert(QStringLiteral("path"), path);
                entry.insert(QStringLiteral("sizeBytes"), sizeBytes);
                entry.insert(QStringLiteral("autoExtend"), extendable);
                entry.insert(QStringLiteral("identity"), chknum.isEmpty() ? path : chknum);
                entry.insert(QStringLiteral("statusText"), statusText);
                selectable.append(entry);
            }
            details.settings.insert(QStringLiteral("files"), selectable);
            if (files.truncated || files.cellTruncated)
                details.warning = quesail::trText(QStringLiteral("Chunk 信息过多，已截断部分结果。"));
        } catch (const std::exception &ex) {
            if (cancel && cancel->load())
                throw;
            details.warning = quesail::trText(QStringLiteral("无法读取 Chunk 信息。\n%1"))
                                  .arg(QString::fromUtf8(ex.what()));
        }
    }
    return details;
}

QString informixDbspaceSql(const CatalogNode &node, const TablespaceRequest &req) {
    const Action a = req.action;
    if (a == Action::Create) {
        const QString name = requireNonEmpty(req.name, quesail::trText(QStringLiteral("Dbspace 名称")));
        const QString path = requireNonEmpty(req.location, quesail::trText(QStringLiteral("Chunk 路径")));
        if (req.sizeMiB < 1)
            failExt(quesail::trText(QStringLiteral("初始大小至少为 1 MiB。")));
        const QString taskName = req.temporary ? QStringLiteral("create tempdbspace")
                                               : QStringLiteral("create dbspace");
        return QStringLiteral("EXECUTE FUNCTION sysadmin:task(%1, %2, %3, %4, '0')")
            .arg(sqLiteral(taskName), sqLiteral(name), sqLiteral(path),
                 sqLiteral(QStringLiteral("%1M").arg(req.sizeMiB)));
    }
    if (a == Action::AddFile) {
        const QString path = requireNonEmpty(req.location, quesail::trText(QStringLiteral("Chunk 路径")));
        if (req.sizeMiB < 1)
            failExt(quesail::trText(QStringLiteral("Chunk 大小至少为 1 MiB。")));
        return QStringLiteral("EXECUTE FUNCTION sysadmin:task('add chunk', %1, %2, %3, '0')")
            .arg(sqLiteral(node.object), sqLiteral(path),
                 sqLiteral(QStringLiteral("%1M").arg(req.sizeMiB)));
    }
    if (a == Action::Drop) {
        if (req.confirmation != node.object)
            failExt(quesail::trText(QStringLiteral("请输入完整 Dbspace 名称确认删除。")));
        return QStringLiteral("EXECUTE FUNCTION sysadmin:task('drop dbspace', %1)").arg(sqLiteral(node.object));
    }
    failExt(quesail::trText(QStringLiteral("当前 Dbspace 或连接不支持此操作")));
}

// ---------- 神通 Oscar ----------

CatalogResult loadOscarTablespaces(Database &db, const Cancellation &cancel) {
    CatalogResult out;
    QueryResult res;
    try {
        res = execBounded(
            db,
            QStringLiteral("SELECT TABLESPACE_NAME, CONTENTS, STATUS, BLOCK_SIZE "
                           "FROM DBA_TABLESPACES ORDER BY TABLESPACE_NAME"),
            cancel, 1000);
    } catch (const std::exception &) {
        if (cancel && cancel->load())
            throw;
        res = execBounded(
            db,
            QStringLiteral("SELECT TABLESPACE_NAME, CONTENTS, STATUS, BLOCK_SIZE "
                           "FROM USER_TABLESPACES ORDER BY TABLESPACE_NAME"),
            cancel, 1000);
    }
    for (int i = 0; i < int(res.rows.size()); ++i) {
        const auto &row = res.rows.at(i);
        const QString name = row.value(0).toString().trimmed();
        if (name.isEmpty())
            continue;
        QVariantMap props;
        props.insert(QStringLiteral("status"), row.value(2).toString().trimmed());
        props.insert(QStringLiteral("blockSize"), row.value(3).toInt());
        out.nodes.append(makeExtItem(QStringLiteral("tablespace"), name, name,
                                     row.value(1).toString().trimmed(), std::move(props)));
    }
    out.truncated = res.truncated || res.cellTruncated;
    return out;
}

CatalogObjectDetails readOscarTablespaceDetails(Database &db, const ConnectionProfile &profile,
                                                  const CatalogNode &baseline, const Cancellation &cancel) {
    CatalogObjectDetails details;
    const auto loaded = loadOscarTablespaces(db, cancel);
    CatalogNode node = baseline;
    for (int i = 0; i < int(loaded.nodes.size()); ++i) {
        if (loaded.nodes.at(i).object == baseline.object) {
            node = loaded.nodes.at(i);
            break;
        }
    }
    const auto &fields = node.tableProperties;
    addProp(details.properties, quesail::trText(QStringLiteral("名称")), node.object);
    addProp(details.properties, quesail::trText(QStringLiteral("对象类型")), quesail::trText(QStringLiteral("表空间")));
    addProp(details.properties, quesail::trText(QStringLiteral("连接")), profile.name);
    addProp(details.properties, quesail::trText(QStringLiteral("用途")), node.detail);
    addProp(details.properties, quesail::trText(QStringLiteral("状态")), fields.value(QStringLiteral("status")));
    addProp(details.properties, quesail::trText(QStringLiteral("块大小（字节）")), fields.value(QStringLiteral("blockSize")));
    if (isReservedExt(node, Family::Oscar))
        addProp(details.properties, quesail::trText(QStringLiteral("系统表空间")), quesail::trText(QStringLiteral("是")));

    const bool temp = node.detail.compare(QLatin1String("TEMPORARY"), Qt::CaseInsensitive) == 0;
    const QString view = temp ? QStringLiteral("DBA_TEMP_FILES") : QStringLiteral("DBA_DATA_FILES");
    const int blockSize = fields.value(QStringLiteral("blockSize")).toInt();
    const QString sql = QStringLiteral(
        "SELECT FILE_NAME, BYTES, AUTOEXTENSIBLE, FILE_ID, INCREMENT_BY, MAXBYTES "
        "FROM %1 WHERE TABLESPACE_NAME = %2 ORDER BY FILE_ID")
        .arg(view, sqLiteral(node.object));
    try {
        const auto files = execBounded(db, sql, cancel, 250);
        QVariantList selectable;
        for (int i = 0; i < int(files.rows.size()); ++i) {
            const auto &row = files.rows.at(i);
            const QString path = row.value(0).toString();
            const qint64 sizeBytes = row.value(1).toLongLong();
            const bool ae = row.value(2).toString().compare(QLatin1String("YES"), Qt::CaseInsensitive) == 0;
            const qint64 incRaw = row.value(4).toLongLong();
            const int stepKiB = blockSize > 0 ? int((incRaw * blockSize) / 1024) : 0;
            const qint64 maxBytes = row.value(5).toLongLong();
            const QString suffix = QString::number(i + 1);
            addProp(details.properties, quesail::trText(QStringLiteral("数据文件 %1")).arg(suffix), path);
            addProp(details.properties, quesail::trText(QStringLiteral("文件大小（字节） %1")).arg(suffix), QString::number(sizeBytes));
            QVariantMap entry;
            entry.insert(QStringLiteral("path"), path);
            entry.insert(QStringLiteral("sizeBytes"), sizeBytes);
            entry.insert(QStringLiteral("autoExtend"), ae);
            entry.insert(QStringLiteral("identity"), path);
            entry.insert(QStringLiteral("stepKiB"), stepKiB);
            entry.insert(QStringLiteral("limitBytes"), maxBytes);
            selectable.append(entry);
        }
        details.settings.insert(QStringLiteral("files"), selectable);
        if (files.truncated || files.cellTruncated)
            details.warning = quesail::trText(QStringLiteral("数据文件信息过多，已截断部分结果。"));
    } catch (const std::exception &ex) {
        if (cancel && cancel->load())
            throw;
        details.warning = quesail::trText(QStringLiteral("无法读取数据文件信息。\n%1"))
                              .arg(QString::fromUtf8(ex.what()));
    }
    return details;
}

QString oscarTablespaceSql(const ConnectionProfile &profile, const CatalogNode &node,
                           const TablespaceRequest &req) {
    const Action a = req.action;
    const bool temp = (a == Action::Create)
        ? req.temporary
        : (node.detail.compare(QLatin1String("TEMPORARY"), Qt::CaseInsensitive) == 0);
    const QString fileKw = temp ? QStringLiteral("TEMPFILE") : QStringLiteral("DATAFILE");
    if (a == Action::Create) {
        const QString name = requireIdent(req.name, profile.driver);
        const QString path = requireNonEmpty(req.location, quesail::trText(QStringLiteral("数据文件路径")));
        if (req.sizeMiB < 1)
            failExt(quesail::trText(QStringLiteral("初始大小至少为 1 MiB。")));
        QString sql = QStringLiteral("CREATE %1TABLESPACE %2 %3 %4 SIZE %5M")
            .arg(temp ? QStringLiteral("TEMPORARY ") : QString{}, name, fileKw,
                 sqLiteral(path), QString::number(req.sizeMiB));
        if (req.growthExplicit && req.autoExtend) {
            if (req.growthStepKiB < 1)
                failExt(quesail::trText(QStringLiteral("扩展步长至少为 1 KiB。")));
            const QString maxClause = req.growthUnlimited
                ? QStringLiteral("UNLIMITED")
                : QStringLiteral("%1M").arg(req.growthLimitMiB);
            sql += QStringLiteral(" AUTOEXTEND ON NEXT %1K MAXSIZE %2")
                       .arg(QString::number(req.growthStepKiB), maxClause);
        }
        return sql;
    }
    const QString tsId = requireIdent(node.object, profile.driver);
    if (a == Action::AddFile) {
        const QString path = requireNonEmpty(req.location, quesail::trText(QStringLiteral("数据文件路径")));
        if (req.sizeMiB < 1)
            failExt(quesail::trText(QStringLiteral("文件大小至少为 1 MiB。")));
        return QStringLiteral("ALTER TABLESPACE %1 ADD %2 %3 SIZE %4M")
            .arg(tsId, fileKw, sqLiteral(path), QString::number(req.sizeMiB));
    }
    if (a == Action::ResizeFile) {
        const QString path = requireNonEmpty(req.location, quesail::trText(QStringLiteral("目标数据文件")));
        if (req.sizeMiB < 1)
            failExt(quesail::trText(QStringLiteral("文件大小至少为 1 MiB。")));
        return QStringLiteral("ALTER DATABASE %1 %2 RESIZE %3M")
            .arg(fileKw, sqLiteral(path), QString::number(req.sizeMiB));
    }
    if (a == Action::ConfigureFileGrowth) {
        const QString path = requireNonEmpty(req.location, quesail::trText(QStringLiteral("目标数据文件")));
        if (!req.autoExtend)
            return QStringLiteral("ALTER DATABASE %1 %2 AUTOEXTEND OFF").arg(fileKw, sqLiteral(path));
        if (req.growthStepKiB < 1)
            failExt(quesail::trText(QStringLiteral("扩展步长至少为 1 KiB。")));
        const QString maxClause = req.growthUnlimited
            ? QStringLiteral("UNLIMITED")
            : QStringLiteral("%1M").arg(req.growthLimitMiB);
        return QStringLiteral("ALTER DATABASE %1 %2 AUTOEXTEND ON NEXT %3K MAXSIZE %4")
            .arg(fileKw, sqLiteral(path), QString::number(req.growthStepKiB), maxClause);
    }
    if (a == Action::Online)
        return QStringLiteral("ALTER TABLESPACE %1 ONLINE").arg(tsId);
    if (a == Action::Offline)
        return QStringLiteral("ALTER TABLESPACE %1 OFFLINE").arg(tsId);
    if (a == Action::Drop) {
        if (req.confirmation != node.object)
            failExt(quesail::trText(QStringLiteral("请输入完整表空间名称确认删除。")));
        return QStringLiteral("DROP TABLESPACE %1 INCLUDING CONTENTS AND DATAFILES").arg(tsId);
    }
    failExt(quesail::trText(QStringLiteral("当前表空间或连接不支持此操作")));
}

// ---------- 虚谷 XuguDB ----------

CatalogResult loadXuguTablespaces(Database &db, const Cancellation &cancel) {
    CatalogResult out;
    QueryResult res;
    try {
        res = execBounded(
            db,
            QStringLiteral("SELECT SPACE_NAME, CAST(SPACE_ID AS VARCHAR(32)), MEDIA_TYPE, SPACE_PATH "
                           "FROM SYS_TABLESPACES ORDER BY SPACE_NAME"),
            cancel, 1000);
    } catch (const std::exception &) {
        if (cancel && cancel->load())
            throw;
        res = execBounded(
            db,
            QStringLiteral("SELECT SPACE_NAME, CAST(SPACE_ID AS VARCHAR(32)), MEDIA_TYPE, SPACE_PATH "
                           "FROM USER_TABLESPACES ORDER BY SPACE_NAME"),
            cancel, 1000);
    }
    for (int i = 0; i < int(res.rows.size()); ++i) {
        const auto &row = res.rows.at(i);
        const QString name = row.value(0).toString().trimmed();
        if (name.isEmpty())
            continue;
        QVariantMap props;
        props.insert(QStringLiteral("mediaType"), row.value(2).toString().trimmed());
        props.insert(QStringLiteral("spacePath"), row.value(3).toString().trimmed());
        out.nodes.append(makeExtItem(QStringLiteral("tablespace"), name, row.value(1).toString().trimmed(),
                                     row.value(2).toString().trimmed(), std::move(props)));
    }
    out.truncated = res.truncated || res.cellTruncated;
    return out;
}

CatalogObjectDetails readXuguTablespaceDetails(Database &db, const ConnectionProfile &profile,
                                                 const CatalogNode &baseline, const Cancellation &cancel) {
    CatalogObjectDetails details;
    const auto loaded = loadXuguTablespaces(db, cancel);
    CatalogNode node = baseline;
    for (int i = 0; i < int(loaded.nodes.size()); ++i) {
        if (loaded.nodes.at(i).object == baseline.object) {
            node = loaded.nodes.at(i);
            break;
        }
    }
    const auto &fields = node.tableProperties;
    addProp(details.properties, quesail::trText(QStringLiteral("名称")), node.object);
    addProp(details.properties, quesail::trText(QStringLiteral("对象类型")), quesail::trText(QStringLiteral("表空间")));
    addProp(details.properties, quesail::trText(QStringLiteral("连接")), profile.name);
    addProp(details.properties, quesail::trText(QStringLiteral("表空间 ID")), node.key);
    addProp(details.properties, quesail::trText(QStringLiteral("介质类型")), fields.value(QStringLiteral("mediaType")));
    addProp(details.properties, quesail::trText(QStringLiteral("存储路径")), fields.value(QStringLiteral("spacePath")));
    if (isReservedExt(node, Family::XuguDb))
        addProp(details.properties, quesail::trText(QStringLiteral("系统表空间")), quesail::trText(QStringLiteral("是")));

    if (!node.key.trimmed().isEmpty()) {
        try {
            const int spaceId = requireIntKey(node.key, quesail::trText(QStringLiteral("表空间")));
            const QString sql = QStringLiteral(
                "SELECT FILE_PATH, FILE_SIZE, AUTO_EXTEND, FILE_ID "
                "FROM SYS_DATAFILES WHERE SPACE_ID = %1 ORDER BY FILE_ID")
                .arg(spaceId);
            const auto files = execBounded(db, sql, cancel, 250);
            QVariantList selectable;
            for (int i = 0; i < int(files.rows.size()); ++i) {
                const auto &row = files.rows.at(i);
                const QString path = row.value(0).toString();
                const qint64 sizeBytes = row.value(1).toLongLong();
                const bool ae = row.value(2).toBool() || row.value(2).toInt() != 0;
                const QString suffix = QString::number(i + 1);
                addProp(details.properties, quesail::trText(QStringLiteral("数据文件 %1")).arg(suffix), path);
                addProp(details.properties, quesail::trText(QStringLiteral("文件大小（字节） %1")).arg(suffix), QString::number(sizeBytes));
                QVariantMap entry;
                entry.insert(QStringLiteral("path"), path);
                entry.insert(QStringLiteral("sizeBytes"), sizeBytes);
                entry.insert(QStringLiteral("autoExtend"), ae);
                entry.insert(QStringLiteral("identity"), row.value(3).toString().isEmpty() ? path : row.value(3).toString());
                selectable.append(entry);
            }
            details.settings.insert(QStringLiteral("files"), selectable);
        } catch (const std::exception &ex) {
            if (cancel && cancel->load())
                throw;
            details.warning = quesail::trText(QStringLiteral("无法读取数据文件信息。\n%1"))
                                  .arg(QString::fromUtf8(ex.what()));
        }
    }
    return details;
}

QString xuguTablespaceSql(const ConnectionProfile &profile, const CatalogNode &node,
                          const TablespaceRequest &req) {
    const Action a = req.action;
    if (a == Action::Create) {
        const QString name = requireIdent(req.name, profile.driver);
        const QString path = requireNonEmpty(req.location, quesail::trText(QStringLiteral("数据文件路径")));
        if (req.sizeMiB < 1)
            failExt(quesail::trText(QStringLiteral("初始大小至少为 1 MiB。")));
        QString sql = QStringLiteral("CREATE TABLESPACE %1 DATAFILE %2 SIZE %3M")
            .arg(name, sqLiteral(path), QString::number(req.sizeMiB));
        if (req.growthExplicit && req.autoExtend) {
            if (req.growthStepKiB < 1)
                failExt(quesail::trText(QStringLiteral("扩展步长至少为 1 KiB。")));
            const QString maxClause = req.growthUnlimited
                ? QStringLiteral("UNLIMITED")
                : QStringLiteral("%1M").arg(req.growthLimitMiB);
            sql += QStringLiteral(" AUTOEXTEND ON NEXT %1K MAXSIZE %2")
                       .arg(QString::number(req.growthStepKiB), maxClause);
        }
        return sql;
    }
    const QString tsId = requireIdent(node.object, profile.driver);
    if (a == Action::Rename) {
        const QString target = requireNonEmpty(req.name, quesail::trText(QStringLiteral("新表空间名称")));
        if (target == node.object)
            failExt(quesail::trText(QStringLiteral("请输入不同的表空间名称。")));
        return QStringLiteral("ALTER TABLESPACE %1 RENAME TO %2").arg(tsId, requireIdent(target, profile.driver));
    }
    if (a == Action::AddFile) {
        const QString path = requireNonEmpty(req.location, quesail::trText(QStringLiteral("数据文件路径")));
        if (req.sizeMiB < 1)
            failExt(quesail::trText(QStringLiteral("文件大小至少为 1 MiB。")));
        return QStringLiteral("ALTER TABLESPACE %1 ADD DATAFILE %2 SIZE %3M")
            .arg(tsId, sqLiteral(path), QString::number(req.sizeMiB));
    }
    if (a == Action::Drop) {
        if (req.confirmation != node.object)
            failExt(quesail::trText(QStringLiteral("请输入完整表空间名称确认删除。")));
        return QStringLiteral("DROP TABLESPACE %1").arg(tsId);
    }
    failExt(quesail::trText(QStringLiteral("当前表空间或连接不支持此操作")));
}

// ---------- ClickHouse (read-only storage policies & disks) ----------

CatalogResult loadClickHousePolicies(Database &db, const Cancellation &cancel) {
    CatalogResult out;
    const auto res = execBounded(
        db,
        QStringLiteral("SELECT policy_name, volume_name, volume_priority, disks, volume_type, "
                       "max_data_part_size, move_factor "
                       "FROM system.storage_policies ORDER BY policy_name, volume_priority"),
        cancel, 1000);
    QStringList order;
    QHash<QString, QVariantList> volMap;
    QHash<QString, QStringList> diskMap;
    QHash<QString, QString> moveMap;
    for (int i = 0; i < int(res.rows.size()); ++i) {
        const auto &row = res.rows.at(i);
        const QString policy = row.value(0).toString().trimmed();
        if (policy.isEmpty())
            continue;
        if (!volMap.contains(policy))
            order.append(policy);
        const QStringList disks = parseClickHouseArray(row.value(3));
        QVariantMap vol;
        vol.insert(QStringLiteral("volumeName"), row.value(1).toString());
        vol.insert(QStringLiteral("priority"), row.value(2).toInt());
        vol.insert(QStringLiteral("disks"), disks);
        vol.insert(QStringLiteral("volumeType"), row.value(4).toString());
        vol.insert(QStringLiteral("maxPartSize"), row.value(5).toLongLong());
        volMap[policy].append(vol);
        for (int d = 0; d < int(disks.size()); ++d) {
            if (!diskMap[policy].contains(disks.at(d)))
                diskMap[policy].append(disks.at(d));
        }
        if (!moveMap.contains(policy) && !row.value(6).isNull())
            moveMap[policy] = row.value(6).toString();
    }
    for (int i = 0; i < int(order.size()); ++i) {
        const QString &policy = order.at(i);
        const auto &vols = volMap.value(policy);
        QVariantMap props;
        props.insert(QStringLiteral("volumes"), vols);
        props.insert(QStringLiteral("disks"), diskMap.value(policy));
        props.insert(QStringLiteral("moveFactor"), moveMap.value(policy));
        props.insert(QStringLiteral("system"), true);
        out.nodes.append(makeExtItem(QStringLiteral("tablespace"), policy, policy,
                                     quesail::trText(QStringLiteral("%1 个卷")).arg(int(vols.size())),
                                     std::move(props)));
    }
    out.truncated = res.truncated || res.cellTruncated;
    return out;
}

CatalogObjectDetails readClickHousePolicyDetails(Database &db, const ConnectionProfile &profile,
                                                   const CatalogNode &baseline, const Cancellation &cancel) {
    CatalogObjectDetails details;
    const auto loaded = loadClickHousePolicies(db, cancel);
    CatalogNode node = baseline;
    for (int i = 0; i < int(loaded.nodes.size()); ++i) {
        if (loaded.nodes.at(i).object == baseline.object) {
            node = loaded.nodes.at(i);
            break;
        }
    }
    const auto &fields = node.tableProperties;
    const QVariantList vols = fields.value(QStringLiteral("volumes")).toList();
    const QStringList policyDisks = fields.value(QStringLiteral("disks")).toStringList();
    addProp(details.properties, quesail::trText(QStringLiteral("名称")), node.object);
    addProp(details.properties, quesail::trText(QStringLiteral("对象类型")), quesail::trText(QStringLiteral("存储策略")));
    addProp(details.properties, quesail::trText(QStringLiteral("连接")), profile.name);
    addProp(details.properties, quesail::trText(QStringLiteral("卷数量")), QString::number(int(vols.size())));
    addProp(details.properties, quesail::trText(QStringLiteral("迁移因子")), fields.value(QStringLiteral("moveFactor")));
    for (int i = 0; i < int(vols.size()); ++i) {
        const auto vol = vols.at(i).toMap();
        const QString vName = vol.value(QStringLiteral("volumeName")).toString();
        const QString vType = vol.value(QStringLiteral("volumeType")).toString();
        const QString vDisks = vol.value(QStringLiteral("disks")).toStringList().join(QStringLiteral(", "));
        const qint64 maxPart = vol.value(QStringLiteral("maxPartSize")).toLongLong();
        const QString summary = maxPart > 0
            ? quesail::trText(QStringLiteral("%1 · 磁盘 %2 · 单块上限 %3"))
                  .arg(vType, vDisks, formatBytesReadable(maxPart))
            : quesail::trText(QStringLiteral("%1 · 磁盘 %2")).arg(vType, vDisks);
        addProp(details.properties,
                quesail::trText(QStringLiteral("卷 %1 · %2")).arg(QString::number(i + 1), vName),
                summary);
    }

    details.sql = QStringLiteral(
        "SELECT policy_name, volume_name, volume_priority, disks, volume_type, max_data_part_size, move_factor "
        "FROM system.storage_policies WHERE policy_name = %1 ORDER BY volume_priority")
        .arg(sqLiteral(node.object));

    try {
        const auto disksRes = execBounded(
            db,
            QStringLiteral("SELECT name, path, total_space, free_space, unreserved_space, type, is_read_only "
                           "FROM system.disks ORDER BY name"),
            cancel, 250);
        const QSet<QString> filterSet(policyDisks.cbegin(), policyDisks.cend());
        QVariantList selectable;
        for (int i = 0; i < int(disksRes.rows.size()); ++i) {
            const auto &row = disksRes.rows.at(i);
            const QString name = row.value(0).toString();
            if (!filterSet.isEmpty() && !filterSet.contains(name))
                continue;
            const QString path = row.value(1).toString();
            const qint64 totalBytes = row.value(2).toLongLong();
            const qint64 freeBytes = row.value(3).toLongLong();
            const QString diskType = row.value(5).toString();
            const bool isReadOnly = row.value(6).toBool() || row.value(6).toInt() != 0;
            const QString statusText = quesail::trText(QStringLiteral("可用 %1 · %2 · %3"))
                .arg(formatBytesReadable(freeBytes),
                     diskType.isEmpty() ? QStringLiteral("local") : diskType,
                     isReadOnly ? quesail::trText(QStringLiteral("只读"))
                                : quesail::trText(QStringLiteral("读写")));
            QVariantMap entry;
            entry.insert(QStringLiteral("path"), name + QStringLiteral(" (") + path + QLatin1Char(')'));
            entry.insert(QStringLiteral("sizeBytes"), totalBytes);
            entry.insert(QStringLiteral("autoExtend"), !isReadOnly);
            entry.insert(QStringLiteral("identity"), name);
            entry.insert(QStringLiteral("statusText"), statusText);
            selectable.append(entry);
        }
        details.settings.insert(QStringLiteral("files"), selectable);
    } catch (const std::exception &ex) {
        if (cancel && cancel->load())
            throw;
        details.warning = quesail::trText(QStringLiteral("无法读取磁盘信息。\n%1"))
                              .arg(QString::fromUtf8(ex.what()));
    }
    return details;
}

} // namespace

TablespaceSurfaceMeta tablespaceSurfaceMeta(DatabaseKind kind) {
    TablespaceSurfaceMeta meta;
    meta.folderKind = QStringLiteral("tablespaces");
    meta.itemKind = QStringLiteral("tablespace");
    meta.paneTitlePrefix = quesail::trText(QStringLiteral("表空间管理"));
    meta.entityLabel = quesail::trText(QStringLiteral("表空间"));
    meta.newActionLabel = quesail::trText(QStringLiteral("新建表空间"));
    meta.manageActionLabel = quesail::trText(QStringLiteral("管理表空间"));
    meta.filesSectionTitle = quesail::trText(QStringLiteral("数据文件"));
    meta.readOnlySurface = false;
    meta.databaseScoped = (kind == DatabaseKind::GBase8a);

    if (kind == DatabaseKind::SQLServer) {
        meta.folderKind = QStringLiteral("filegroups");
        meta.itemKind = QStringLiteral("filegroup");
        meta.paneTitlePrefix = quesail::trText(QStringLiteral("文件组管理"));
        meta.entityLabel = quesail::trText(QStringLiteral("文件组"));
        meta.newActionLabel = quesail::trText(QStringLiteral("新建文件组"));
        meta.manageActionLabel = quesail::trText(QStringLiteral("管理文件组"));
        meta.filesSectionTitle = quesail::trText(QStringLiteral("数据库文件"));
        meta.databaseScoped = true;
    } else if (kind == DatabaseKind::Informix || kind == DatabaseKind::GBase8s) {
        meta.paneTitlePrefix = quesail::trText(QStringLiteral("Dbspace 管理"));
        meta.entityLabel = QStringLiteral("Dbspace");
        meta.newActionLabel = quesail::trText(QStringLiteral("新建 Dbspace"));
        meta.manageActionLabel = quesail::trText(QStringLiteral("管理 Dbspace"));
        meta.filesSectionTitle = quesail::trText(QStringLiteral("Chunk 列表"));
    } else if (kind == DatabaseKind::ClickHouse) {
        meta.paneTitlePrefix = quesail::trText(QStringLiteral("存储策略总览"));
        meta.entityLabel = quesail::trText(QStringLiteral("存储策略"));
        meta.newActionLabel.clear();
        meta.manageActionLabel = quesail::trText(QStringLiteral("查看存储策略"));
        meta.filesSectionTitle = quesail::trText(QStringLiteral("关联磁盘"));
        meta.readOnlySurface = true;
    }

    const auto family = tablespaceFamily(kind);
    switch (family) {
    case Family::Oracle:
    case Family::Dameng:
    case Family::YashanDb:
    case Family::SqlServer:
    case Family::Informix:
    case Family::Oscar:
    case Family::XuguDb:
        meta.archetype = TablespaceStorageArchetype::FileBacked;
        meta.hasDataFiles = true;
        meta.hasCapacityMetrics = true;
        meta.hasUsagePercent = true;
        meta.hasStatusColumn = true;
        meta.hasAutoExtendColumn = (family != Family::Informix);
        meta.hasOwnerColumn = false;
        break;
    case Family::PostgreSql:
    case Family::GBase8a:
        meta.archetype = TablespaceStorageArchetype::DirectoryBacked;
        meta.hasDataFiles = false;
        meta.hasCapacityMetrics = false;
        meta.hasUsagePercent = false;
        meta.hasStatusColumn = true;
        meta.hasAutoExtendColumn = false;
        meta.hasOwnerColumn = (family == Family::PostgreSql);
        break;
    case Family::MySql:
    case Family::MariaDb:
    case Family::Db2:
    case Family::OceanBaseOracle:
    case Family::OceanBaseMySql:
    case Family::GoldenDb:
        meta.archetype = TablespaceStorageArchetype::Managed;
        meta.hasDataFiles = false;
        meta.hasCapacityMetrics = (family == Family::MySql || family == Family::MariaDb || family == Family::Db2);
        meta.hasUsagePercent = (family == Family::Db2);
        meta.hasStatusColumn = true;
        meta.hasAutoExtendColumn = (family == Family::MySql || family == Family::Db2);
        meta.hasOwnerColumn = false;
        break;
    case Family::Yugabyte:
    case Family::ClickHouse:
        meta.archetype = TablespaceStorageArchetype::PolicyBacked;
        meta.hasDataFiles = (family == Family::ClickHouse);
        meta.hasCapacityMetrics = (family == Family::ClickHouse);
        meta.hasUsagePercent = (family == Family::ClickHouse);
        meta.hasStatusColumn = true;
        meta.hasAutoExtendColumn = false;
        meta.hasOwnerColumn = (family == Family::Yugabyte);
        break;
    default:
        break;
    }
    return meta;
}

namespace detail {

bool isExtendedTablespaceFamily(TablespaceFamily family) {
    return family == Family::SqlServer || family == Family::Informix ||
           family == Family::Oscar || family == Family::XuguDb ||
           family == Family::ClickHouse;
}

CatalogResult loadExtendedTablespaces(Database &db, const ConnectionProfile &profile, const Cancellation &cancel) {
    CatalogResult result;
    try {
        switch (tablespaceFamily(profile.driver)) {
        case Family::SqlServer:
            return loadSqlServerFilegroups(db, profile, cancel);
        case Family::Informix:
            return loadInformixDbspaces(db, cancel);
        case Family::Oscar:
            return loadOscarTablespaces(db, cancel);
        case Family::XuguDb:
            return loadXuguTablespaces(db, cancel);
        case Family::ClickHouse:
            return loadClickHousePolicies(db, cancel);
        default:
            return result;
        }
    } catch (const std::exception &ex) {
        result.cancelled = cancel && cancel->load();
        if (!result.cancelled)
            result.error = QString::fromUtf8(ex.what());
        return result;
    }
}

QVector<TablespaceAction> extendedTablespaceActions(const ConnectionProfile &profile, const CatalogNode &node) {
    const auto family = tablespaceFamily(profile.driver);
    if (family == Family::ClickHouse || profile.readOnly || profile.http.enabled)
        return {};
    if (family == Family::SqlServer) {
        if (node.kind == QLatin1String("filegroups"))
            return {Action::Create};
        if (node.kind != QLatin1String("filegroup"))
            return {};
        QVector<Action> actions{Action::AddFile, Action::ResizeFile, Action::ConfigureFileGrowth, Action::DropFile};
        if (!node.tableProperties.value(QStringLiteral("default")).toBool())
            actions.append(Action::SetDatabaseDefault);
        if (!isReservedExt(node, family)) {
            actions.append(Action::Rename);
            actions.append(node.tableProperties.value(QStringLiteral("readOnly")).toBool()
                               ? Action::ReadWrite
                               : Action::ReadOnly);
            actions.append(Action::Drop);
        }
        return actions;
    }
    if (node.kind == QLatin1String("tablespaces"))
        return {Action::Create};
    if (node.kind != QLatin1String("tablespace") || isReservedExt(node, family))
        return {};
    if (family == Family::Informix)
        return {Action::AddFile, Action::Drop};
    if (family == Family::Oscar) {
        const bool offline = node.tableProperties.value(QStringLiteral("status")).toString()
                                 .compare(QLatin1String("OFFLINE"), Qt::CaseInsensitive) == 0;
        return {Action::AddFile, Action::ResizeFile, Action::ConfigureFileGrowth,
                offline ? Action::Online : Action::Offline, Action::Drop};
    }
    if (family == Family::XuguDb)
        return {Action::Rename, Action::AddFile, Action::Drop};
    return {};
}

CatalogObjectDetails readExtendedTablespaceDetails(Database &db, const ConnectionProfile &profile,
                                                   const CatalogNode &node, const Cancellation &cancel) {
    CatalogObjectDetails details;
    try {
        switch (tablespaceFamily(profile.driver)) {
        case Family::SqlServer:
            return readSqlServerFilegroupDetails(db, profile, node, cancel);
        case Family::Informix:
            return readInformixDbspaceDetails(db, profile, node, cancel);
        case Family::Oscar:
            return readOscarTablespaceDetails(db, profile, node, cancel);
        case Family::XuguDb:
            return readXuguTablespaceDetails(db, profile, node, cancel);
        case Family::ClickHouse:
            return readClickHousePolicyDetails(db, profile, node, cancel);
        default:
            return details;
        }
    } catch (const std::exception &ex) {
        details.cancelled = cancel && cancel->load();
        if (!details.cancelled)
            details.error = QString::fromUtf8(ex.what());
        return details;
    }
}

QString extendedTablespaceSql(const ConnectionProfile &profile, const CatalogNode &node,
                              const TablespaceRequest &request) {
    const auto family = tablespaceFamily(profile.driver);
    if (!extendedTablespaceActions(profile, node).contains(request.action))
        failExt(quesail::trText(QStringLiteral("当前表空间或连接不支持此操作")));
    switch (family) {
    case Family::SqlServer:
        return sqlServerFilegroupSql(profile, node, request);
    case Family::Informix:
        return informixDbspaceSql(node, request);
    case Family::Oscar:
        return oscarTablespaceSql(profile, node, request);
    case Family::XuguDb:
        return xuguTablespaceSql(profile, node, request);
    default:
        failExt(quesail::trText(QStringLiteral("当前连接不支持此操作")));
    }
}

CatalogObjectChangeResult applyExtendedTablespace(const ConnectionProfile &profile, const CatalogNode &node,
                                                  const TablespaceRequest &request, const Cancellation &cancel) {
    CatalogObjectChangeResult result;
    try {
        const QString sql = extendedTablespaceSql(profile, node, request);
        if (cancel && cancel->load()) {
            result.cancelled = true;
            return result;
        }
        ConnectionProfile target = profile;
        target.advanced.initialSql.clear();
        if (tablespaceFamily(target.driver) == Family::SqlServer && !node.database.trimmed().isEmpty())
            target.database = node.database.trimmed();
        const auto db = connectDatabase(target);
        const auto response = execBounded(*db, sql, cancel);
        result.applied = !response.cancelled;
        result.cancelled = response.cancelled;
    } catch (const std::exception &ex) {
        result.cancelled = cancel && cancel->load();
        if (!result.cancelled)
            result.error = QString::fromUtf8(ex.what());
    }
    return result;
}

} // namespace detail

QString tablespaceActionName(TablespaceAction action, DatabaseKind kind) {
    if (kind == DatabaseKind::SQLServer) {
        switch (action) {
        case TablespaceAction::Create: return quesail::trText(QStringLiteral("新建文件组"));
        case TablespaceAction::Rename: return quesail::trText(QStringLiteral("重命名文件组"));
        case TablespaceAction::Drop: return quesail::trText(QStringLiteral("删除文件组"));
        case TablespaceAction::SetDatabaseDefault: return quesail::trText(QStringLiteral("设为默认文件组"));
        default: break;
        }
    } else if (kind == DatabaseKind::Informix || kind == DatabaseKind::GBase8s) {
        switch (action) {
        case TablespaceAction::Create: return quesail::trText(QStringLiteral("新建 Dbspace"));
        case TablespaceAction::Drop: return quesail::trText(QStringLiteral("删除 Dbspace"));
        default: break;
        }
    }
    return tablespaceActionName(action);
}

} // namespace quesail
