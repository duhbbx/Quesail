// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "editor_hover_preview.hpp"
#include "quesail/i18n.hpp"
#include "quesail/metadata_cache.hpp"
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

DiagnosticCard::ObjectPreview buildMetadataObjectHoverPreview(const quesail::MetadataObject &obj) {
    DiagnosticCard::ObjectPreview preview;
    const QString qualified = obj.schema.isEmpty() ? obj.name : obj.schema + QLatin1Char('.') + obj.name;
    preview.title = qualified + QStringLiteral(" (%1)").arg(objectKindLabel(obj.kind));
    preview.comment = truncateText(obj.comments.trimmed(), 240);

    const bool isTable = (obj.kind == QLatin1String("table") || obj.kind == QLatin1String("tempTable"));
    const bool isView = (obj.kind == QLatin1String("view") || obj.kind == QLatin1String("materializedView"));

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
        preview.body = quesail::trText(QStringLiteral("暂无缓存字段详情"));
    }

    if (isTable)
        preview.footer = quesail::trText(QStringLiteral("Ctrl/Cmd+点击 打开数据 · Shift 打开设计"));
    else if (isView)
        preview.footer = quesail::trText(QStringLiteral("Ctrl/Cmd+点击 查看视图定义"));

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

} // namespace quesail::ui
