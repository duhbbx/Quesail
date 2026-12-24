// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "data_surface_spec.hpp"

#include "query_surface_spec.hpp"
#include "quesail/analytical_jdbc.hpp"
#include "quesail/i18n.hpp"
#include "quesail/olap_workbench.hpp"
#include "quesail/query_cursor_paging.hpp"
#include "quesail/search_index.hpp"
#include "quesail/vector_service.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>

namespace quesail {
namespace {

bool isJsonCapableDataDriver(DatabaseKind driver) {
    return isMongoFamily(driver) ||
           supportsSearchIndexManagement(driver) ||
           supportsVectorService(driver) ||
           isHttpDocumentDatabase(driver) ||
           isGraphDatabase(driver);
}

bool isToolsInResultBarDriver(DatabaseKind driver) {
    return isGenericJdbc(driver) ||
           isH2Family(driver) ||
           driver == DatabaseKind::HsqlDb ||
           driver == DatabaseKind::Derby ||
           driver == DatabaseKind::Ignite3 ||
           driver == DatabaseKind::Ignite2 ||
           driver == DatabaseKind::Dremio ||
           isTrinoFamily(driver) ||
           hasAnalyticalJdbcWorkbench(driver) ||
           hasOlapWorkbench(driver) ||
           driver == DatabaseKind::SQLite ||
           driver == DatabaseKind::Kylin ||
           driver == DatabaseKind::SunDb ||
           driver == DatabaseKind::Oscar ||
           driver == DatabaseKind::XuguDb ||
           driver == DatabaseKind::Redshift ||
           driver == DatabaseKind::Tdengine ||
           driver == DatabaseKind::IoTDb ||
           driver == DatabaseKind::CnosDb ||
           driver == DatabaseKind::Db2 ||
           driver == DatabaseKind::Access ||
           driver == DatabaseKind::ManticoreSearch ||
           driver == DatabaseKind::ClickHouse ||
           driver == DatabaseKind::DuckDb ||
           driver == DatabaseKind::Databend ||
           isCqlFamily(driver) ||
           usesTranswarpWarehouse(driver) ||
           isMySqlFamily(driver) ||
           driver == DatabaseKind::SQLServer ||
           usesTypedPgwireValues(driver);
}

QJsonValue convertCellToJsonValue(const QVariant &value) {
    if (!value.isValid() || value.isNull())
        return QJsonValue(QJsonValue::Null);
    switch (value.userType()) {
    case QMetaType::Bool:
        return QJsonValue(value.toBool());
    case QMetaType::Int:
    case QMetaType::UInt:
    case QMetaType::LongLong:
        return QJsonValue(value.toLongLong());
    case QMetaType::ULongLong: {
        const qulonglong v = value.toULongLong();
        if (v <= static_cast<qulonglong>(std::numeric_limits<qint64>::max()))
            return QJsonValue(static_cast<qint64>(v));
        return QJsonValue(QString::number(v));
    }
    case QMetaType::Double:
    case QMetaType::Float:
        return QJsonValue(value.toDouble());
    case QMetaType::QByteArray:
        return QJsonValue(QString::fromLatin1(value.toByteArray().toBase64()));
    case QMetaType::QJsonObject:
        return value.toJsonObject();
    case QMetaType::QJsonArray:
        return value.toJsonArray();
    default:
        break;
    }
    const QString text = value.toString();
    const QString trimmed = text.trimmed();
    if (trimmed.size() >= 2 &&
        ((trimmed.startsWith(QLatin1Char('{')) && trimmed.endsWith(QLatin1Char('}'))) ||
         (trimmed.startsWith(QLatin1Char('[')) && trimmed.endsWith(QLatin1Char(']'))))) {
        QJsonParseError err{};
        const QJsonDocument nested = QJsonDocument::fromJson(trimmed.toUtf8(), &err);
        if (err.error == QJsonParseError::NoError && !nested.isNull()) {
            if (nested.isObject())
                return nested.object();
            if (nested.isArray())
                return nested.array();
        }
    }
    return QJsonValue(text);
}

} // namespace

DataSurfaceSpec dataSurfaceSpec(DatabaseKind driver,
                                const CatalogNode &node,
                                bool readOnly,
                                bool httpEnabled) {
    DataSurfaceSpec spec;
    const bool cql = isCqlFamily(driver);
    const bool mongo = isMongoFamily(driver);
    const bool graph = isGraphDatabase(driver);
    const bool jsonCapable = isJsonCapableDataDriver(driver);

    spec.resultViewMode = jsonCapable
        ? DataResultViewMode::TableOrJson
        : DataResultViewMode::TableOnly;
    if (cql)
        spec.pagingStyle = DataPagingStyle::CqlCursor;
    else if (supportsQueryCursorPaging(driver))
        spec.pagingStyle = DataPagingStyle::NativeCursor;
    else
        spec.pagingStyle = DataPagingStyle::OffsetOrKeyset;

    spec.supportsNewTableQuery = !mongo && !cql && !graph;
    spec.hideBasicFilterBar = cql;
    spec.hideWriteButtons =
        driver == DatabaseKind::Kylin ||
        (cql && (node.kind != QLatin1String("table") ||
                 readOnly || httpEnabled ||
                 node.tableProperties.value(QStringLiteral("scyllaCdcLog")).toBool()));
    spec.toolsInResultBar = isToolsInResultBarDriver(driver);
    spec.criteriaButtonLabelKey = cql
        ? QStringLiteral("分区筛选与排序")
        : QStringLiteral("筛选与排序");
    spec.filterPlaceholderKey = jsonCapable
        ? QStringLiteral("筛选文档字段值")
        : QStringLiteral("筛选值");
    spec.viewQueryButtonLabelKey = cql
        ? QStringLiteral("查看 CQL")
        : QStringLiteral("查看 SQL");
    spec.pageSizes = cql
        ? QList<int>{25, 50, 100, 250, 500, 1000}
        : QList<int>{100, 250, 500, 1000};
    return spec;
}

QString formatDataPageResultJson(const DataPageResult &page) {
    QJsonArray arr;
    const int colCount = int(page.schema.columns.size());
    const int resColCount = int(page.result.columns.size());
    for (int r = 0; r < int(page.result.rows.size()); ++r) {
        const auto &row = page.result.rows.at(r);
        if (colCount == 1 && resColCount == 1 && !row.isEmpty()) {
            const QJsonValue single = convertCellToJsonValue(row.at(0));
            if (single.isObject() || single.isArray()) {
                arr.append(single);
                continue;
            }
        }
        QJsonObject obj;
        const int count = qMax(int(row.size()), qMin(colCount, resColCount));
        for (int c = 0; c < count; ++c) {
            QString key;
            if (c < colCount)
                key = page.schema.columns.at(c).name;
            else if (c < resColCount)
                key = page.result.columns.at(c);
            else
                key = QStringLiteral("col_%1").arg(c);
            obj.insert(key, c < int(row.size()) ? convertCellToJsonValue(row.at(c))
                                                : QJsonValue(QJsonValue::Null));
        }
        arr.append(obj);
    }
    return QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Indented));
}

QString formatDataPageProgressText(int pageNumber,
                                   int pageSize,
                                   qint64 knownTotalRows,
                                   bool hasCursor) {
    const int current = qMax(1, pageNumber);
    QString text;
    if (knownTotalRows >= 0 && pageSize > 0) {
        const qint64 totalPages = qMax<qint64>(1, (knownTotalRows + pageSize - 1) / pageSize);
        text = quesail::trText(QStringLiteral("第 %1 / %2 页")).arg(current).arg(totalPages);
    } else {
        text = quesail::trText(QStringLiteral("第 %1 页")).arg(current);
    }
    if (hasCursor)
        text += quesail::trText(QStringLiteral(" · 游标分页"));
    return text;
}

} // namespace quesail
