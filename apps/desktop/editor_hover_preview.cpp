// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "editor_hover_preview.hpp"
#include "editor_completion.hpp"
#include "editor_lsp_session.hpp"
#include "quesail/database_storage_usage.hpp"
#include "quesail/i18n.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/pii_compliance_scanner.hpp"
#include "quesail/semantic_graph.hpp"
#include "quesail/view_column_trace.hpp"
#include "quesail/sql/compiler/symbol_info.hpp"
#include <QSet>
#include <QStringList>

namespace quesail::ui {
namespace {

QString truncateText(const QString &text, int maxLen) {
    if (text.size() <= maxLen)
        return text;
    QString clipped = text.left(maxLen);
    if (!clipped.isEmpty() && clipped.at(clipped.size() - 1).isHighSurrogate())
        clipped.chop(1);
    return clipped.trimmed() + QChar(0x2026);
}

QString objectKindLabel(const QString &kind) {
    if (kind == QLatin1String("tempTable"))
        return quesail::trText(QStringLiteral("临时表"));
    if (kind == QLatin1String("view"))
        return quesail::trText(QStringLiteral("视图"));
    if (kind == QLatin1String("materializedView"))
        return quesail::trText(QStringLiteral("物化视图"));
    if (kind == QLatin1String("function") || kind == QLatin1String("package_function"))
        return quesail::trText(QStringLiteral("函数"));
    if (kind == QLatin1String("procedure") || kind == QLatin1String("package_procedure"))
        return quesail::trText(QStringLiteral("存储过程"));
    if (kind == QLatin1String("trigger"))
        return quesail::trText(QStringLiteral("触发器"));
    if (kind == QLatin1String("package"))
        return quesail::trText(QStringLiteral("包"));
    if (kind == QLatin1String("schema"))
        return quesail::trText(QStringLiteral("模式"));
    if (kind == QLatin1String("database"))
        return quesail::trText(QStringLiteral("数据库"));
    if (kind == QLatin1String("sequence"))
        return quesail::trText(QStringLiteral("序列"));
    if (kind == QLatin1String("index"))
        return quesail::trText(QStringLiteral("索引"));
    if (kind == QLatin1String("event"))
        return quesail::trText(QStringLiteral("事件"));
    if (kind == QLatin1String("type"))
        return quesail::trText(QStringLiteral("类型"));
    if (kind == QLatin1String("column"))
        return quesail::trText(QStringLiteral("字段"));
    if (kind == QLatin1String("variable") || kind == QLatin1String("constant"))
        return quesail::trText(QStringLiteral("变量"));
    if (kind == QLatin1String("parameter"))
        return quesail::trText(QStringLiteral("参数"));
    if (kind == QLatin1String("cursor"))
        return quesail::trText(QStringLiteral("游标"));
    return quesail::trText(QStringLiteral("表"));
}

} // namespace

bool isNavigableSourceObjectKind(const QString &kind) {
    static const QStringList kKinds{
        QStringLiteral("view"), QStringLiteral("materializedView"),
        QStringLiteral("function"), QStringLiteral("procedure"),
        QStringLiteral("package_function"), QStringLiteral("package_procedure"),
        QStringLiteral("trigger"), QStringLiteral("sequence"),
        QStringLiteral("package"), QStringLiteral("packageSpec"),
        QStringLiteral("packageBody"), QStringLiteral("event")
    };
    return kKinds.contains(kind);
}

std::optional<quesail::MetadataObject> findCachedRoutineOrSourceObject(
    const quesail::MetadataSnapshotPtr &primary,
    const QVector<quesail::MetadataSnapshotPtr> &related,
    const QString &diagnosticSchema,
    const QString &identSchema,
    const QString &identObject,
    bool exactCase) {
    if (!primary || primary->invalidated || identObject.trimmed().isEmpty())
        return std::nullopt;
    const auto isSourceNonRelation = [](const QString &kind) {
        return isNavigableSourceObjectKind(kind) &&
            kind != QLatin1String("view") && kind != QLatin1String("materializedView");
    };
    const auto isSystemSchema = [](const QString &schema) {
        const QString lower = schema.toLower();
        return lower == QLatin1String("pg_catalog") || lower == QLatin1String("information_schema") ||
            lower == QLatin1String("sys") || lower == QLatin1String("mysql") ||
            lower == QLatin1String("performance_schema");
    };
    QStringList owners;
    if (!identSchema.isEmpty()) {
        owners.append(identSchema);
    } else {
        for (const auto &sp : primary->searchPath)
            if (!sp.isEmpty() && !owners.contains(sp)) owners.append(sp);
        if (!diagnosticSchema.isEmpty() && !owners.contains(diagnosticSchema))
            owners.append(diagnosticSchema);
        if (!primary->schema.isEmpty() && !owners.contains(primary->schema))
            owners.append(primary->schema);
    }

    const quesail::MetadataObject *best = nullptr;
    int bestOwnerRank = 1000000;
    int bestScore = -1;
    const auto scanSnapshot = [&](const quesail::MetadataSnapshotPtr &snap) {
        if (!snap || snap->invalidated)
            return;
        for (const auto &obj : snap->objects) {
            if (!isSourceNonRelation(obj.kind))
                continue;
            if (identSchema.isEmpty() && isSystemSchema(obj.schema))
                continue;
            const bool nameExact = (obj.name == identObject);
            const bool nameCi = nameExact || (obj.name.compare(identObject, Qt::CaseInsensitive) == 0);
            if (!nameCi)
                continue;
            int ownerRank = int(owners.size());
            if (!identSchema.isEmpty()) {
                const bool schemaMatch = exactCase
                    ? (obj.schema == identSchema)
                    : (obj.schema.compare(identSchema, Qt::CaseInsensitive) == 0);
                const bool pkgMatch = !obj.packageName.isEmpty() &&
                    obj.packageName.compare(identSchema, Qt::CaseInsensitive) == 0;
                if (!schemaMatch && !pkgMatch)
                    continue;
                ownerRank = schemaMatch ? 0 : 1;
            } else {
                const int idx = owners.indexOf(obj.schema);
                ownerRank = idx >= 0 ? idx : int(owners.size()) + 1;
            }
            const int score = (nameExact ? 8 : 0)
                + (!obj.definition.trimmed().isEmpty() ? 4 : 0)
                + (!obj.type.trimmed().isEmpty() ? 2 : 0)
                + (obj.minArgs == 0 ? 1 : 0);
            if (!best || ownerRank < bestOwnerRank || (ownerRank == bestOwnerRank && score > bestScore)) {
                best = &obj;
                bestOwnerRank = ownerRank;
                bestScore = score;
            }
        }
    };

    scanSnapshot(primary);
    for (const auto &peer : related) {
        if (!peer || peer->invalidated || peer->driver != primary->driver ||
            peer->profileId != primary->profileId || peer->identity != primary->identity)
            continue;
        scanSnapshot(peer);
    }
    return best ? std::optional<quesail::MetadataObject>(*best) : std::nullopt;
}

DiagnosticCard::ObjectPreview buildMetadataObjectHoverPreview(const quesail::MetadataObject &obj) {
    DiagnosticCard::ObjectPreview preview;
    const QString qualified = obj.schema.isEmpty() ? obj.name : obj.schema + QLatin1Char('.') + obj.name;
    preview.title = qualified + QStringLiteral(" (%1)").arg(objectKindLabel(obj.kind));
    preview.comment = truncateText(obj.comments.trimmed(), 240);

    const bool isTable = (obj.kind == QLatin1String("table") || obj.kind == QLatin1String("tempTable"));
    const bool isView = (obj.kind == QLatin1String("view") || obj.kind == QLatin1String("materializedView"));
    const bool isRoutine = (obj.kind == QLatin1String("function") || obj.kind == QLatin1String("procedure") ||
                            obj.kind == QLatin1String("package_function") || obj.kind == QLatin1String("package_procedure"));
    const bool isSourceObj = isNavigableSourceObjectKind(obj.kind) && !isView;

    QSet<QString> pkLower;
    if (isTable) {
        for (const QString &pkCol : obj.primaryKey) {
            const QString trimmed = pkCol.trimmed();
            if (trimmed.isEmpty())
                continue;
            preview.primaryKey.push_back(trimmed);
            pkLower.insert(trimmed.toLower());
        }
    }

    QStringList bodyLines;
    if (isTable && !obj.columns.isEmpty()) {
        constexpr int kTablePreviewLimit = 12;
        const int previewCount = qMin<int>(obj.columns.size(), kTablePreviewLimit);
        preview.columns.reserve(previewCount);
        for (int i = 0; i < previewCount; ++i) {
            const auto &col = obj.columns.at(i);
            DiagnosticCard::ColumnPreview row;
            row.name = col.name;
            row.type = col.type;
            row.comment = truncateText(col.comments.simplified(), 80);
            row.primaryKey = pkLower.contains(col.name.toLower());
            preview.columns.push_back(std::move(row));
        }
        if (obj.columns.size() > previewCount) {
            bodyLines << quesail::trText(QString("… 另有 %1 个字段")).arg(obj.columns.size() - previewCount);
        }
    } else {
        if (isRoutine && !obj.type.trimmed().isEmpty())
            bodyLines << quesail::trText(QStringLiteral("返回类型: %1")).arg(obj.type.trimmed());
        constexpr int kListPreviewLimit = 10;
        const int previewCount = qMin<int>(obj.columns.size(), kListPreviewLimit);
        for (int i = 0; i < previewCount; ++i) {
            const auto &col = obj.columns.at(i);
            QString line = col.type.isEmpty() ? col.name : col.name + QStringLiteral("  ") + col.type;
            const QString colComment = truncateText(col.comments.simplified(), 60);
            if (!colComment.isEmpty())
                line += QStringLiteral("  -- ") + colComment;
            bodyLines << line;
        }
        if (obj.columns.size() > previewCount) {
            bodyLines << quesail::trText(QString("… 另有 %1 个字段")).arg(obj.columns.size() - previewCount);
        }
        if (bodyLines.isEmpty() || isView) {
            QString snippet = obj.definition.left(240).section(QLatin1Char('\n'), 0, 3);
            if (!snippet.isEmpty() && snippet.at(snippet.size() - 1).isHighSurrogate())
                snippet.chop(1);
            const bool truncated = snippet.size() < obj.definition.size();
            snippet = snippet.trimmed();
            if (!snippet.isEmpty())
                bodyLines << (truncated ? snippet + QChar(0x2026) : snippet);
        }
    }

    preview.body = bodyLines.join(QLatin1Char('\n'));
    if (preview.columns.isEmpty() && preview.body.isEmpty() &&
        preview.comment.isEmpty() && preview.primaryKey.isEmpty()) {
        preview.body = (isRoutine && obj.maxArgs == 0)
            ? quesail::trText(QStringLiteral("无参数"))
            : quesail::trText(QStringLiteral("暂无缓存字段详情"));
    }

    if (isTable)
        preview.footer = quesail::trText(QStringLiteral("Ctrl/Cmd+点击 打开数据 · Shift 打开设计"));
    else if (isView)
        preview.footer = quesail::trText(QStringLiteral("Ctrl/Cmd+点击 查看视图定义"));
    else if (isSourceObj)
        preview.footer = quesail::trText(QStringLiteral("Ctrl/Cmd+点击 打开定义"));

    QStringList copyLines;
    copyLines << preview.title;
    if (!preview.comment.isEmpty())
        copyLines << preview.comment;
    if (!preview.primaryKey.isEmpty()) {
        copyLines << quesail::trText(QStringLiteral("主键")) + QStringLiteral(": ") +
                         preview.primaryKey.join(QStringLiteral(", "));
    }
    if (!preview.columns.isEmpty()) {
        copyLines << quesail::trText(QStringLiteral("字段名")) + QLatin1Char('\t') +
                         quesail::trText(QStringLiteral("类型")) + QLatin1Char('\t') +
                         quesail::trText(QStringLiteral("注释"));
        for (const auto &col : preview.columns) {
            const QString colName = col.primaryKey ? col.name + QStringLiteral(" [PK]") : col.name;
            copyLines << colName + QLatin1Char('\t') + col.type + QLatin1Char('\t') + col.comment;
        }
    }
    if (!preview.body.isEmpty())
        copyLines << preview.body;
    preview.copyText = copyLines.join(QLatin1Char('\n'));
    return preview;
}

QString formatLocalSymbolHoverHeading(const quesail::sql::compiler::SymbolInfo &info) {
    using SK = quesail::sql::compiler::SqlSymbolKind;
    const QString qualified = QString::fromStdString(info.qualifiedName.empty() ? info.name : info.qualifiedName);
    QString label;
    if (info.temporary) label = quesail::trText(QStringLiteral("临时表"));
    else switch (info.kind) {
    case SK::View: label = quesail::trText(QStringLiteral("视图")); break;
    case SK::Cte: label = QStringLiteral("CTE"); break;
    case SK::Alias: label = quesail::trText(QStringLiteral("别名")); break;
    case SK::Column: label = quesail::trText(QStringLiteral("字段")); break;
    case SK::Function: label = quesail::trText(QStringLiteral("函数")); break;
    case SK::Procedure: label = quesail::trText(QStringLiteral("存储过程")); break;
    case SK::Trigger: label = quesail::trText(QStringLiteral("触发器")); break;
    case SK::Package: label = quesail::trText(QStringLiteral("包")); break;
    case SK::Schema: label = quesail::trText(QStringLiteral("模式")); break;
    case SK::Database: label = quesail::trText(QStringLiteral("数据库")); break;
    case SK::Variable: case SK::Constant: label = quesail::trText(QStringLiteral("变量")); break;
    case SK::Parameter: label = quesail::trText(QStringLiteral("参数")); break;
    case SK::Cursor: label = quesail::trText(QStringLiteral("游标")); break;
    case SK::Sequence: label = quesail::trText(QStringLiteral("序列")); break;
    case SK::Index: label = quesail::trText(QStringLiteral("索引")); break;
    case SK::Event: label = quesail::trText(QStringLiteral("事件")); break;
    case SK::Type: label = quesail::trText(QStringLiteral("类型")); break;
    default: label = quesail::trText(QStringLiteral("表")); break;
    }
    return qualified + QStringLiteral(" (%1)").arg(label);
}

DiagnosticCard::ObjectPreview buildLocalSymbolObjectHoverPreview(const quesail::sql::compiler::SymbolInfo &info) {
    DiagnosticCard::ObjectPreview preview;
    preview.title = formatLocalSymbolHoverHeading(info);

    constexpr int kTablePreviewLimit = 12;
    const int totalCols = static_cast<int>(info.columns.size());
    const int previewCount = qMin(totalCols, kTablePreviewLimit);
    preview.columns.reserve(previewCount);
    for (int i = 0; i < totalCols; ++i) {
        const auto &col = info.columns[static_cast<std::size_t>(i)];
        const QString colName = QString::fromStdString(col.name);
        if (col.primaryKey && !colName.isEmpty())
            preview.primaryKey.push_back(colName);
        if (i >= previewCount)
            continue;
        DiagnosticCard::ColumnPreview row;
        row.name = colName;
        row.type = QString::fromStdString(col.type);
        row.primaryKey = col.primaryKey;
        QStringList attrs;
        if (col.notNull)
            attrs << QStringLiteral("NOT NULL");
        if (!col.defaultValue.empty())
            attrs << QStringLiteral("DEFAULT ") + QString::fromStdString(col.defaultValue);
        if (!col.comment.empty())
            attrs << QString::fromStdString(col.comment).simplified();
        row.comment = truncateText(attrs.join(QStringLiteral(" · ")), 80);
        preview.columns.push_back(std::move(row));
    }

    if (totalCols > previewCount) {
        preview.body = quesail::trText(QString("… 另有 %1 个字段")).arg(totalCols - previewCount);
    } else if (preview.columns.isEmpty() && !info.documentation.empty()) {
        preview.body = QString::fromStdString(info.documentation);
    }
    if (info.canJumpToDefinition)
        preview.footer = quesail::trText(QStringLiteral("按 F12 跳转到定义"));

    QStringList copyLines;
    copyLines << preview.title;
    if (!preview.primaryKey.isEmpty()) {
        copyLines << quesail::trText(QStringLiteral("主键")) + QStringLiteral(": ") +
                         preview.primaryKey.join(QStringLiteral(", "));
    }
    if (!preview.columns.isEmpty()) {
        copyLines << quesail::trText(QStringLiteral("字段名")) + QLatin1Char('\t') +
                         quesail::trText(QStringLiteral("类型")) + QLatin1Char('\t') +
                         quesail::trText(QStringLiteral("注释"));
        for (const auto &col : preview.columns) {
            const QString colName = col.primaryKey ? col.name + QStringLiteral(" [PK]") : col.name;
            copyLines << colName + QLatin1Char('\t') + col.type + QLatin1Char('\t') + col.comment;
        }
    }
    if (!preview.body.isEmpty())
        copyLines << preview.body;
    preview.copyText = copyLines.join(QLatin1Char('\n'));
    return preview;
}

DiagnosticCard::ObjectPreview buildColumnHoverPreview(const quesail::sql::compiler::SymbolInfo &info,
                                                      const quesail::MetadataSnapshotPtr &primary,
                                                      const QVector<quesail::MetadataSnapshotPtr> &related,
                                                      int line,
                                                      int column) {
    DiagnosticCard::ObjectPreview preview;
    preview.title = formatLocalSymbolHoverHeading(info);

    const QString ownerDb = QString::fromStdString(info.ownerDatabase);
    const QString ownerSchema = QString::fromStdString(info.ownerSchema);
    const QString ownerRelation = QString::fromStdString(info.ownerRelation);
    const QString colName = QString::fromStdString(info.name);

    // Resolve owning metadata object from primary/related snapshots.
    std::optional<quesail::MetadataObject> ownerObj;
    if (primary && !ownerRelation.isEmpty()) {
        QStringList owners;
        if (!ownerSchema.isEmpty()) owners << ownerSchema;
        if (!ownerDb.isEmpty() && !owners.contains(ownerDb)) owners << ownerDb;
        if (owners.isEmpty()) {
            for (const auto &sp : primary->searchPath)
                if (!sp.isEmpty() && !owners.contains(sp)) owners << sp;
            if (!primary->schema.isEmpty() && !owners.contains(primary->schema)) owners << primary->schema;
            if (!primary->database.isEmpty() && !owners.contains(primary->database)) owners << primary->database;
        }
        ownerObj = quesail::MetadataCatalog::exactCachedRelation(*primary, related, owners, ownerRelation, !ownerSchema.isEmpty());
        if (!ownerObj) {
            const auto scan = [&](const quesail::MetadataSnapshotPtr &snap) -> std::optional<quesail::MetadataObject> {
                if (!snap) return std::nullopt;
                std::optional<quesail::MetadataObject> fallback;
                for (const auto &o : snap->objects) {
                    if (o.kind != QLatin1String("table") && o.kind != QLatin1String("view") &&
                        o.kind != QLatin1String("materializedView"))
                        continue;
                    if (o.name.compare(ownerRelation, Qt::CaseInsensitive) != 0) continue;
                    if (!ownerSchema.isEmpty() && !o.schema.isEmpty() &&
                        o.schema.compare(ownerSchema, Qt::CaseInsensitive) == 0)
                        return o;
                    if (!fallback) fallback = o;
                }
                return fallback;
            };
            ownerObj = scan(primary);
            if (!ownerObj) {
                for (const auto &peer : related) {
                    ownerObj = scan(peer);
                    if (ownerObj) break;
                }
            }
        }
    }

    const quesail::MetadataColumn *ownerCol = nullptr;
    if (ownerObj) {
        for (const auto &c : ownerObj->columns) {
            if (c.name.compare(colName, Qt::CaseInsensitive) == 0) {
                ownerCol = &c;
                break;
            }
        }
    }

    const bool ownerIsView = ownerObj &&
        (ownerObj->kind == QLatin1String("view") || ownerObj->kind == QLatin1String("materializedView"));
    quesail::ViewColumnTraceResult traced;
    if (ownerIsView && primary) {
        traced = quesail::traceViewColumn(primary, related, ownerObj->database,
                                          ownerObj->schema, ownerObj->name, colName);
    }

    // Separate optional "Lineage: ..." suffix from column comment documentation.
    QString rawDoc = QString::fromStdString(info.documentation);
    QString lineageLine;
    QStringList docLines;
    for (const QString &ln : rawDoc.split(QLatin1Char('\n'))) {
        if (ln.startsWith(QLatin1String("Lineage: ")))
            lineageLine = ln.mid(9).trimmed();
        else if (!ln.trimmed().isEmpty())
            docLines << ln;
    }
    const QString docComment = docLines.join(QLatin1Char('\n')).trimmed();

    // 1. Metadata line: type · nullability · PK · FK · attributes
    QStringList metaParts;
    QString typeText = ownerCol && !ownerCol->type.trimmed().isEmpty()
        ? ownerCol->type.trimmed()
        : QString::fromStdString(info.typeName).trimmed();
    if (typeText.isEmpty() && traced.status == quesail::ViewTraceStatus::Direct)
        typeText = traced.directBase.type.trimmed();
    if (!typeText.isEmpty())
        metaParts << typeText;

    // 3-state nullability
    using CN = quesail::ColumnNullability;
    if ((ownerCol && ownerCol->nullability == CN::NotNull) || info.isNotNull) {
        metaParts << QStringLiteral("NOT NULL");
    } else if (ownerCol && ownerCol->nullability == CN::Nullable) {
        metaParts << QStringLiteral("NULL");
    } else if (traced.status == quesail::ViewTraceStatus::Direct && traced.directBase.nullability == CN::NotNull) {
        metaParts << quesail::trText(QStringLiteral("NOT NULL（追溯）"));
    } else if (traced.status == quesail::ViewTraceStatus::Direct && traced.directBase.nullability == CN::Nullable) {
        metaParts << quesail::trText(QStringLiteral("NULL（追溯）"));
    } else if (info.flowNonNull) {
        metaParts << quesail::trText(QStringLiteral("NOT NULL（WHERE/JOIN 推断）"));
    } else {
        metaParts << quesail::trText(QStringLiteral("可空性未知"));
    }

    // Primary key badge
    bool isPk = info.isPrimaryKey ||
        (traced.status == quesail::ViewTraceStatus::Direct && traced.directBase.isPrimaryKey);
    if (!isPk && ownerObj) {
        for (const auto &pk : ownerObj->primaryKey) {
            if (pk.compare(colName, Qt::CaseInsensitive) == 0) {
                isPk = true;
                break;
            }
        }
    }
    if (isPk)
        metaParts << QStringLiteral("PK");

    // Foreign key badge
    if (ownerObj) {
        for (const auto &fk : ownerObj->foreignKeys) {
            for (int fi = 0; fi < int(fk.columns.size()); ++fi) {
                if (fk.columns.at(fi).compare(colName, Qt::CaseInsensitive) != 0)
                    continue;
                const QString refCol = fi < int(fk.refColumns.size()) ? fk.refColumns.at(fi) : QString{};
                const QString target = refCol.isEmpty() ? fk.refTable : (fk.refTable + QLatin1Char('.') + refCol);
                if (!target.isEmpty())
                    metaParts << (QStringLiteral("FK → ") + target);
                break;
            }
        }
    }

    // Column generation / auto-increment attributes
    if (ownerCol) {
        if (ownerCol->mysqlAutoIncrement ||
            ownerCol->derbyGeneration == quesail::DerbyColumnGeneration::IdentityAlways ||
            ownerCol->derbyGeneration == quesail::DerbyColumnGeneration::IdentityByDefault) {
            metaParts << QStringLiteral("AUTO_INCREMENT");
        }
        if (ownerCol->mysqlGenerated != quesail::sql::compiler::MySqlGeneratedStorage::Ordinary ||
            quesail::sql::compiler::postgresGeneratedColumn(ownerCol->postgresGenerated) ||
            ownerCol->sqlServerComputedPersisted.has_value() ||
            ownerCol->derbyGeneration == quesail::DerbyColumnGeneration::Expression) {
            metaParts << QStringLiteral("GENERATED");
        }
    }
    preview.metaLine = metaParts.join(QStringLiteral(" · "));

    // 2. Comment (subtitle)
    QString ownComment = (ownerCol && !ownerCol->comments.trimmed().isEmpty())
        ? ownerCol->comments.trimmed()
        : docComment;
    if (!ownComment.isEmpty()) {
        preview.comment = truncateText(ownComment, 240);
    } else if (traced.status == quesail::ViewTraceStatus::Direct && !traced.directBase.comment.trimmed().isEmpty()) {
        const QString baseLabel = traced.directBase.table.isEmpty()
            ? traced.directBase.column
            : (traced.directBase.table + QLatin1Char('.') + traced.directBase.column);
        preview.comment = truncateText(traced.directBase.comment.trimmed(), 200) + QLatin1Char(' ') +
            quesail::trText(QString("（追溯自 %1）")).arg(baseLabel);
    }

    // 3. Body: owning table/view + view trace chain / expression + query lineage
    QStringList bodyLines;
    if (ownerObj) {
        const QString ownerQual = ownerObj->schema.isEmpty()
            ? ownerObj->name
            : (ownerObj->schema + QLatin1Char('.') + ownerObj->name);
        QString ownerLine;
        if (ownerObj->kind == QLatin1String("materializedView"))
            ownerLine = quesail::trText(QString("所属物化视图：%1")).arg(ownerQual);
        else if (ownerObj->kind == QLatin1String("view"))
            ownerLine = quesail::trText(QString("所属视图：%1")).arg(ownerQual);
        else
            ownerLine = quesail::trText(QString("所属表：%1")).arg(ownerQual);
        const QString ownerCmt = truncateText(ownerObj->comments.simplified(), 80);
        if (!ownerCmt.isEmpty())
            ownerLine += QStringLiteral(" — ") + ownerCmt;
        bodyLines << ownerLine;
    } else if (!ownerRelation.isEmpty()) {
        const QString ownerQual = ownerSchema.isEmpty() ? ownerRelation : (ownerSchema + QLatin1Char('.') + ownerRelation);
        bodyLines << quesail::trText(QString("所属对象：%1")).arg(ownerQual);
    }

    if (traced.status == quesail::ViewTraceStatus::Direct && traced.hopChain.size() >= 2) {
        bodyLines << quesail::trText(QString("视图溯源：%1")).arg(traced.hopChain.join(QStringLiteral(" → ")));
        const QString baseCmt = traced.directBase.comment.trimmed();
        if (!ownComment.isEmpty() && !baseCmt.isEmpty() && baseCmt != ownComment)
            bodyLines << quesail::trText(QString("基表注释：%1")).arg(truncateText(baseCmt, 160));
    } else if (traced.status == quesail::ViewTraceStatus::Expression) {
        if (!traced.expressionSql.isEmpty())
            bodyLines << quesail::trText(QString("视图表达式：%1")).arg(traced.expressionSql);
        for (const auto &src : traced.sources) {
            const QString srcName = src.table.isEmpty() ? src.column : (src.table + QLatin1Char('.') + src.column);
            QString srcLine = quesail::trText(QString("来源：%1")).arg(srcName);
            if (!src.type.isEmpty())
                srcLine += QStringLiteral("  ") + src.type;
            if (!src.comment.trimmed().isEmpty())
                srcLine += QStringLiteral("  -- ") + truncateText(src.comment.simplified(), 80);
            bodyLines << srcLine;
        }
    } else if (traced.status == quesail::ViewTraceStatus::Unresolved && !traced.truncatedReason.isEmpty()) {
        const QString reason = traced.truncatedReason == QLatin1String("cycle")
            ? quesail::trText(QStringLiteral("检测到循环引用"))
            : quesail::trText(QStringLiteral("已达追溯深度上限"));
        bodyLines << quesail::trText(QString("视图溯源：%1")).arg(reason);
    }

    if (!lineageLine.isEmpty())
        bodyLines << quesail::trText(QString("查询溯源：%1")).arg(lineageLine);

    preview.body = bodyLines.join(QLatin1Char('\n'));

    // 4. Footer
    if (info.canJumpToDefinition)
        preview.footer = quesail::trText(QStringLiteral("按 F12 跳转到定义"));
    else if (line > 0)
        preview.footer = quesail::trText(QString("第 %1 行 · 第 %2 列")).arg(line).arg(column);

    // 5. Copy text
    QStringList copyLines;
    copyLines << preview.title;
    if (!preview.metaLine.isEmpty()) copyLines << preview.metaLine;
    if (!preview.comment.isEmpty()) copyLines << preview.comment;
    if (!preview.body.isEmpty()) copyLines << preview.body;
    preview.copyText = copyLines.join(QLatin1Char('\n'));
    return preview;
}

namespace {

QString stripSqlQuotes(QString part) {
    part = part.trimmed();
    if (part.size() >= 2) {
        const QChar a = part.front();
        const QChar b = part.back();
        if ((a == QLatin1Char('"') && b == QLatin1Char('"')) ||
            (a == QLatin1Char('`') && b == QLatin1Char('`')) ||
            (a == QLatin1Char('[') && b == QLatin1Char(']'))) {
            part = part.mid(1, int(part.size()) - 2);
        }
    }
    return part.trimmed();
}

void splitQualifiedObjectName(const QString &raw, QString *db, QString *schema, QString *name) {
    const QStringList rawParts = raw.split(QLatin1Char('.'), Qt::SkipEmptyParts);
    QStringList parts;
    parts.reserve(int(rawParts.size()));
    for (int i = 0; i < int(rawParts.size()); ++i) {
        const QString clean = stripSqlQuotes(rawParts.at(i));
        if (!clean.isEmpty())
            parts.push_back(clean);
    }
    if (parts.isEmpty())
        return;
    if (name)
        *name = parts.last();
    if (parts.size() >= 2 && schema)
        *schema = parts.at(int(parts.size()) - 2);
    if (parts.size() >= 3 && db)
        *db = parts.at(int(parts.size()) - 3);
}

std::optional<quesail::MetadataObject> findRelationInSnapshots(const quesail::MetadataSnapshotPtr &primary,
                                                               const QVector<quesail::MetadataSnapshotPtr> &related,
                                                               const QString &ownerDb,
                                                               const QString &ownerSchema,
                                                               const QString &ownerRelation) {
    if (!primary || ownerRelation.trimmed().isEmpty())
        return std::nullopt;
    QStringList owners;
    if (!ownerSchema.isEmpty()) owners << ownerSchema;
    if (!ownerDb.isEmpty() && !owners.contains(ownerDb)) owners << ownerDb;
    if (owners.isEmpty()) {
        for (const auto &sp : primary->searchPath)
            if (!sp.isEmpty() && !owners.contains(sp)) owners << sp;
        if (!primary->schema.isEmpty() && !owners.contains(primary->schema)) owners << primary->schema;
        if (!primary->database.isEmpty() && !owners.contains(primary->database)) owners << primary->database;
    }
    if (auto exact = quesail::MetadataCatalog::exactCachedRelation(*primary, related, owners, ownerRelation, !ownerSchema.isEmpty()))
        return exact;
    const auto scan = [&](const quesail::MetadataSnapshotPtr &snap) -> std::optional<quesail::MetadataObject> {
        if (!snap) return std::nullopt;
        std::optional<quesail::MetadataObject> fallback;
        for (const auto &o : snap->objects) {
            if (o.kind != QLatin1String("table") && o.kind != QLatin1String("view") &&
                o.kind != QLatin1String("materializedView"))
                continue;
            if (o.name.compare(ownerRelation, Qt::CaseInsensitive) != 0) continue;
            if (!ownerSchema.isEmpty() && !o.schema.isEmpty() &&
                o.schema.compare(ownerSchema, Qt::CaseInsensitive) == 0)
                return o;
            if (!fallback) fallback = o;
        }
        return fallback;
    };
    if (auto hit = scan(primary))
        return hit;
    for (const auto &peer : related) {
        if (auto hit = scan(peer))
            return hit;
    }
    return std::nullopt;
}

} // namespace

std::optional<quesail::CachedObjectName> buildLocateTargetForMetadataObject(const quesail::MetadataObject &obj,
                                                                            const QString &defaultDatabase,
                                                                            const QString &defaultSchema) {
    if (obj.name.trimmed().isEmpty() || obj.kind == QLatin1String("tempTable"))
        return std::nullopt;
    quesail::CachedObjectName target;
    target.database = obj.database.trimmed().isEmpty() ? defaultDatabase.trimmed() : obj.database.trimmed();
    target.schema = obj.schema.trimmed().isEmpty() ? defaultSchema.trimmed() : obj.schema.trimmed();
    target.kind = obj.kind.trimmed();
    target.name = obj.name.trimmed();
    target.fingerprint = obj.key.trimmed().isEmpty()
        ? QString{}
        : quesail::metadataObjectFingerprint(target.kind, target.schema, obj.key.trimmed());
    if (target.kind == QLatin1String("schema"))
        target.schema = target.name;
    else if (target.kind == QLatin1String("database"))
        target.database = target.name;
    return target;
}

std::optional<quesail::CachedObjectName> buildLocateTargetForSymbol(const quesail::sql::compiler::SymbolInfo &info,
                                                                    const quesail::MetadataSnapshotPtr &primary,
                                                                    const QVector<quesail::MetadataSnapshotPtr> &related,
                                                                    const QString &defaultDatabase,
                                                                    const QString &defaultSchema) {
    using SK = quesail::sql::compiler::SqlSymbolKind;
    if (info.temporary)
        return std::nullopt;
    const QString fallbackDb = primary && !primary->database.trimmed().isEmpty()
        ? primary->database.trimmed()
        : defaultDatabase.trimmed();
    const QString fallbackSchema = primary && !primary->schema.trimmed().isEmpty()
        ? primary->schema.trimmed()
        : defaultSchema.trimmed();

    if (info.kind == SK::Column) {
        const QString colName = stripSqlQuotes(QString::fromStdString(info.name));
        QString ownerDb = stripSqlQuotes(QString::fromStdString(info.ownerDatabase));
        QString ownerSchema = stripSqlQuotes(QString::fromStdString(info.ownerSchema));
        QString ownerRel = stripSqlQuotes(QString::fromStdString(info.ownerRelation));
        QString ownerKind = QString::fromStdString(info.ownerKind).trimmed().toLower();
        if (colName.isEmpty() || ownerRel.isEmpty() || ownerKind == QLatin1String("cte") ||
            ownerKind == QLatin1String("subquery") || ownerKind == QLatin1String("temptable"))
            return std::nullopt;
        if (const auto resolved = findRelationInSnapshots(primary, related, ownerDb, ownerSchema, ownerRel)) {
            if (resolved->kind == QLatin1String("tempTable"))
                return std::nullopt;
            quesail::CachedObjectName target;
            target.database = resolved->database.isEmpty() ? fallbackDb : resolved->database;
            target.schema = resolved->schema.isEmpty() ? (ownerSchema.isEmpty() ? fallbackSchema : ownerSchema) : resolved->schema;
            target.kind = QStringLiteral("column");
            target.name = colName;
            target.parent = resolved->name;
            target.parentKind = resolved->kind;
            return target;
        }
        if (ownerKind.isEmpty() || ownerKind == QLatin1String("table") ||
            ownerKind == QLatin1String("view") || ownerKind == QLatin1String("materializedview")) {
            quesail::CachedObjectName target;
            target.database = ownerDb.isEmpty() ? fallbackDb : ownerDb;
            target.schema = ownerSchema.isEmpty() ? fallbackSchema : ownerSchema;
            target.kind = QStringLiteral("column");
            target.name = colName;
            target.parent = ownerRel;
            target.parentKind = ownerKind == QLatin1String("view") ? QStringLiteral("view")
                : ownerKind == QLatin1String("materializedview") ? QStringLiteral("materializedView")
                : QStringLiteral("table");
            return target;
        }
        return std::nullopt;
    }

    if (info.kind == SK::Alias) {
        const QString detail = QString::fromStdString(info.detail).trimmed();
        if (detail.compare(QLatin1String("CTE"), Qt::CaseInsensitive) == 0 ||
            detail.startsWith(QLatin1String("CTE "), Qt::CaseInsensitive) ||
            detail.startsWith(QLatin1String("CTE("), Qt::CaseInsensitive))
            return std::nullopt;
        QString db = stripSqlQuotes(QString::fromStdString(info.ownerDatabase));
        QString schema = stripSqlQuotes(QString::fromStdString(info.ownerSchema));
        QString name = stripSqlQuotes(QString::fromStdString(info.ownerRelation));
        if (name.isEmpty()) {
            const QString qual = QString::fromStdString(info.qualifiedName).trimmed();
            if (qual.isEmpty())
                return std::nullopt;
            splitQualifiedObjectName(qual, &db, &schema, &name);
        }
        if (name.isEmpty())
            return std::nullopt;
        if (const auto resolved = findRelationInSnapshots(primary, related, db, schema, name))
            return buildLocateTargetForMetadataObject(*resolved, fallbackDb, fallbackSchema);
        if (primary) {
            return std::nullopt;
        }
        quesail::CachedObjectName target;
        target.database = db.isEmpty() ? fallbackDb : db;
        target.schema = schema.isEmpty() ? fallbackSchema : schema;
        target.kind = QStringLiteral("table");
        target.name = name;
        return target;
    }

    QString kind;
    switch (info.kind) {
    case SK::Table: kind = QStringLiteral("table"); break;
    case SK::View: kind = QStringLiteral("view"); break;
    case SK::Function: kind = QStringLiteral("function"); break;
    case SK::Procedure: kind = QStringLiteral("procedure"); break;
    case SK::Trigger: kind = QStringLiteral("trigger"); break;
    case SK::Package: kind = QStringLiteral("package"); break;
    case SK::Sequence: kind = QStringLiteral("sequence"); break;
    case SK::Index: kind = QStringLiteral("index"); break;
    case SK::Event: kind = QStringLiteral("event"); break;
    case SK::Type: kind = QStringLiteral("type"); break;
    case SK::Schema: kind = QStringLiteral("schema"); break;
    case SK::Database: kind = QStringLiteral("database"); break;
    default: return std::nullopt;
    }

    QString db, schema, name;
    const QString qual = QString::fromStdString(info.qualifiedName.empty() ? info.name : info.qualifiedName);
    splitQualifiedObjectName(qual, &db, &schema, &name);
    if (name.isEmpty())
        return std::nullopt;
    if (kind == QLatin1String("table") || kind == QLatin1String("view")) {
        if (const auto resolved = findRelationInSnapshots(primary, related, db, schema, name))
            return buildLocateTargetForMetadataObject(*resolved, fallbackDb, fallbackSchema);
    }
    quesail::CachedObjectName target;
    target.database = db.isEmpty() ? fallbackDb : db;
    target.schema = schema.isEmpty() ? fallbackSchema : schema;
    target.kind = kind;
    target.name = name;
    if (info.kind == SK::Schema)
        target.schema = name;
    else if (info.kind == SK::Database)
        target.database = name;
    return target;
}

bool enrichHoverPreviewFromLspSession(DiagnosticCard::ObjectPreview &preview,
                                      const std::string &uri,
                                      std::size_t byteOffset) {
    if (uri.empty())
        return false;
    auto &session = quesail::desktop::EditorLspSession::shared();
    if (!session.hasDocument(uri))
        return false;
    const quesail::sql::lsp::LspHoverInfo hover = session.hoverAt(uri, byteOffset);
    if (!hover.found)
        return false;

    bool changed = false;
    if (preview.title.isEmpty() && !hover.symbolName.empty()) {
        preview.title = QString::fromStdString(hover.symbolName);
        changed = true;
    }
    const QString inferred = QString::fromStdString(hover.inferredType).trimmed();
    if (!inferred.isEmpty()) {
        const QString inferredLabel =
            quesail::trText(QStringLiteral("推断类型：%1")).arg(inferred);
        if (preview.metaLine.isEmpty()) {
            preview.metaLine = inferredLabel;
            changed = true;
        } else if (!preview.metaLine.contains(inferred, Qt::CaseInsensitive)) {
            preview.metaLine += QStringLiteral(" · ") + inferredLabel;
            changed = true;
        }
    }
    if (preview.body.isEmpty() && !hover.markdown.empty()) {
        const QString markdownText = QString::fromStdString(hover.markdown).trimmed();
        if (!markdownText.isEmpty()) {
            preview.body = truncateText(markdownText, 600);
            changed = true;
        }
    }
    if (changed) {
        QStringList copyLines;
        if (!preview.title.isEmpty()) copyLines << preview.title;
        if (!preview.metaLine.isEmpty()) copyLines << preview.metaLine;
        if (!preview.comment.isEmpty()) copyLines << preview.comment;
        if (!preview.body.isEmpty()) copyLines << preview.body;
        preview.copyText = copyLines.join(QLatin1Char('\n'));
    }
    return changed;
}

void enrichHoverPreviewFromSemanticGraph(DiagnosticCard::ObjectPreview &preview,
                                         const quesail::SemanticGraph *graph,
                                         const quesail::EntityId &entityId) {
    if (!graph || !entityId.isValid())
        return;

    const quesail::EntitySemanticSummary summary = graph->summarizeEntity(entityId);
    QStringList extraLines;

    if (summary.node.has_value() && summary.node->storage.present) {
        QString line = quesail::trText(QStringLiteral("总占用")) + QStringLiteral(": ") +
                       quesail::formatUsageBytes(summary.node->storage.totalBytes);
        if (summary.node->storage.estimatedRows >= 0) {
            line += QStringLiteral(" · ") + quesail::trText(QStringLiteral("估算行数")) +
                    QStringLiteral(": ") + QString::number(summary.node->storage.estimatedRows);
        }
        extraLines.append(line);
    }

    if (summary.node.has_value() && summary.node->governance.present) {
        quesail::ComplianceRiskLevel risk = quesail::ComplianceRiskLevel::Low;
        if (summary.node->governance.highestRisk == quesail::GovernanceSensitivity::Critical)
            risk = quesail::ComplianceRiskLevel::Critical;
        else if (summary.node->governance.highestRisk == quesail::GovernanceSensitivity::High)
            risk = quesail::ComplianceRiskLevel::High;
        else if (summary.node->governance.highestRisk == quesail::GovernanceSensitivity::Medium)
            risk = quesail::ComplianceRiskLevel::Medium;
        QString govLine = quesail::trText(QStringLiteral("隐私合规扫描")) + QStringLiteral(": ") +
                          quesail::complianceRiskLevelLabel(risk);
        if (!summary.node->governance.findingKinds.isEmpty()) {
            govLine += QStringLiteral(" (") +
                       summary.node->governance.findingKinds.join(QStringLiteral(", ")) +
                       QLatin1Char(')');
        }
        extraLines.append(govLine);
    }

    if (entityId.kind == quesail::EntityKind::Column) {
        const QVector<quesail::EntityId> origins = graph->traceViewColumnOrigins(entityId, 4);
        if (!origins.isEmpty()) {
            QStringList originLabels;
            const int cap = qMin(4, int(origins.size()));
            for (int i = 0; i < cap; ++i) {
                const quesail::EntityId &o = origins.at(i);
                const QString rel = o.schema.isEmpty() ? o.name : (o.schema + QLatin1Char('.') + o.name);
                originLabels.append(o.column.isEmpty() ? rel : (rel + QLatin1Char('.') + o.column));
            }
            extraLines.append(quesail::trText(QStringLiteral("来源")) + QStringLiteral(": ") +
                              originLabels.join(QStringLiteral(", ")));
        }
    }

    if (!summary.directDependents.isEmpty()) {
        extraLines.append(quesail::trText(QStringLiteral("依赖对象")) + QStringLiteral(": ") +
                          QString::number(int(summary.directDependents.size())));
    }

    if (extraLines.isEmpty())
        return;

    const QString block = extraLines.join(QLatin1Char('\n'));
    if (preview.body.isEmpty())
        preview.body = block;
    else
        preview.body += QLatin1Char('\n') + block;
    if (!preview.copyText.isEmpty())
        preview.copyText += QLatin1Char('\n') + block;
    else
        preview.copyText = block;
}

void enrichMetadataObjectHoverFromSemanticGraph(DiagnosticCard::ObjectPreview &preview,
                                                const quesail::SemanticGraph *graph,
                                                const quesail::MetadataObject &obj,
                                                const quesail::MetadataSnapshotPtr &primary,
                                                const QString &defaultDatabase,
                                                const QString &defaultSchema) {
    if (!graph || !primary || primary->profileId.isEmpty())
        return;
    quesail::EntityId id;
    id.profileId = primary->profileId;
    id.database = obj.database.isEmpty()
                      ? (primary->database.isEmpty() ? defaultDatabase : primary->database)
                      : obj.database;
    id.schema = obj.schema.isEmpty()
                    ? (primary->schema.isEmpty() ? defaultSchema : primary->schema)
                    : obj.schema;
    id.kind = quesail::entityKindFromMetadataString(obj.kind);
    id.name = obj.name;
    enrichHoverPreviewFromSemanticGraph(preview, graph, id);
}

void enrichColumnHoverFromSemanticGraph(DiagnosticCard::ObjectPreview &preview,
                                        const quesail::SemanticGraph *graph,
                                        const quesail::sql::compiler::SymbolInfo &info,
                                        const quesail::MetadataSnapshotPtr &primary,
                                        const QString &defaultDatabase,
                                        const QString &defaultSchema) {
    if (!graph || !primary || primary->profileId.isEmpty())
        return;
    const QString colName = QString::fromStdString(info.name).trimmed();
    const QString qual = QString::fromStdString(info.qualifiedName).trimmed();
    if (colName.isEmpty() || qual.isEmpty())
        return;
    const QStringList parts = qual.split(QLatin1Char('.'), Qt::SkipEmptyParts);
    if (parts.size() < 2)
        return;
    quesail::EntityId id;
    id.profileId = primary->profileId;
    id.database = (parts.size() >= 4)
                      ? parts.at(parts.size() - 4)
                      : (primary->database.isEmpty() ? defaultDatabase : primary->database);
    id.schema = (parts.size() >= 3)
                    ? parts.at(parts.size() - 3)
                    : (primary->schema.isEmpty() ? defaultSchema : primary->schema);
    id.kind = quesail::EntityKind::Column;
    id.name = parts.at(parts.size() - 2);
    id.column = parts.at(parts.size() - 1);
    enrichHoverPreviewFromSemanticGraph(preview, graph, id);
}

void enrichCompletionResultFromSemanticGraph(EditorCompletionResult &result,
                                             const quesail::SemanticGraph *graph,
                                             const quesail::MetadataSnapshotPtr &primary,
                                             const QString &defaultDatabase,
                                             const QString &defaultSchema) {
    if (!graph || !primary || primary->profileId.trimmed().isEmpty() || result.items.isEmpty())
        return;
    const QString pid = primary->profileId.trimmed();
    const QString db = primary->database.isEmpty() ? defaultDatabase : primary->database;
    const QString sch = primary->schema.isEmpty() ? defaultSchema : primary->schema;
    const int cap = qMin(64, int(result.items.size()));

    auto appendBadge = [](QString &detail, const QString &badge) {
        if (badge.isEmpty())
            return;
        if (detail.isEmpty())
            detail = badge;
        else
            detail += QStringLiteral(" · ") + badge;
    };

    for (int i = 0; i < cap; ++i) {
        EditorCompletionItem &item = result.items[i];
        const QString kindLower = item.kind.trimmed().toLower();
        if (kindLower == QLatin1String("table") ||
            kindLower == QLatin1String("view") ||
            kindLower == QLatin1String("materialized_view") ||
            kindLower == QLatin1String("materializedview")) {
            const QStringList parts = item.label.split(QLatin1Char('.'), Qt::SkipEmptyParts);
            if (parts.isEmpty())
                continue;
            quesail::EntityId id;
            id.profileId = pid;
            id.database = parts.size() >= 3 ? parts.at(parts.size() - 3) : db;
            id.schema = parts.size() >= 2 ? parts.at(parts.size() - 2) : sch;
            id.kind = quesail::entityKindFromMetadataString(kindLower);
            id.name = parts.last().trimmed();
            quesail::EntitySemanticSummary summary = graph->summarizeEntity(id);
            if (!summary.node.has_value() && !id.database.isEmpty()) {
                quesail::EntityId noDb = id;
                noDb.database.clear();
                summary = graph->summarizeEntity(noDb);
            }
            if (!summary.node.has_value())
                continue;
            if (summary.node->storage.present)
                appendBadge(item.detail, quesail::formatUsageBytes(summary.node->storage.totalBytes));
            if (summary.node->governance.present) {
                quesail::ComplianceRiskLevel risk = quesail::ComplianceRiskLevel::Low;
                if (summary.node->governance.highestRisk == quesail::GovernanceSensitivity::Critical)
                    risk = quesail::ComplianceRiskLevel::Critical;
                else if (summary.node->governance.highestRisk == quesail::GovernanceSensitivity::High)
                    risk = quesail::ComplianceRiskLevel::High;
                else if (summary.node->governance.highestRisk == quesail::GovernanceSensitivity::Medium)
                    risk = quesail::ComplianceRiskLevel::Medium;
                appendBadge(item.detail, quesail::complianceRiskLevelLabel(risk));
            }
            if (!summary.directDependents.isEmpty()) {
                appendBadge(item.detail,
                            quesail::trText(QStringLiteral("依赖对象")) + QStringLiteral(": ") +
                                QString::number(int(summary.directDependents.size())));
            }
        } else if (kindLower == QLatin1String("column")) {
            const QStringList parts = item.label.split(QLatin1Char('.'), Qt::SkipEmptyParts);
            if (parts.size() < 2)
                continue;
            quesail::EntityId id;
            id.profileId = pid;
            id.database = parts.size() >= 4 ? parts.at(parts.size() - 4) : db;
            id.schema = parts.size() >= 3 ? parts.at(parts.size() - 3) : sch;
            id.kind = quesail::EntityKind::Column;
            id.name = parts.at(parts.size() - 2).trimmed();
            id.column = parts.last().trimmed();
            const auto node = graph->findNode(id);
            if (node.has_value() && node->governance.present) {
                quesail::ComplianceRiskLevel risk = quesail::ComplianceRiskLevel::Low;
                if (node->governance.highestRisk == quesail::GovernanceSensitivity::Critical)
                    risk = quesail::ComplianceRiskLevel::Critical;
                else if (node->governance.highestRisk == quesail::GovernanceSensitivity::High)
                    risk = quesail::ComplianceRiskLevel::High;
                else if (node->governance.highestRisk == quesail::GovernanceSensitivity::Medium)
                    risk = quesail::ComplianceRiskLevel::Medium;
                appendBadge(item.detail, quesail::complianceRiskLevelLabel(risk));
            }
            const QVector<quesail::EntityId> origins = graph->traceViewColumnOrigins(id, 4);
            if (!origins.isEmpty()) {
                const quesail::EntityId &o = origins.first();
                const QString originLabel = (o.schema.isEmpty() ? o.name : (o.schema + QLatin1Char('.') + o.name)) +
                                            (o.column.isEmpty() ? QString{} : (QLatin1Char('.') + o.column));
                appendBadge(item.detail, quesail::trText(QStringLiteral("来源")) + QStringLiteral(": ") + originLabel);
            }
        }
    }
}

} // namespace quesail::ui
