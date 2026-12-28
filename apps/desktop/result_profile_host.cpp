// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "result_profile_host.hpp"

#include "result_model.hpp"
#include "quesail/i18n.hpp"

#include <QAbstractItemModel>
#include <QHeaderView>
#include <QTableView>
#include <QVariantList>
#include <QVariantMap>
#include <QWidget>
#include <memory>

namespace quesail::ui {
namespace {

constexpr const char *kWindowHostProp = "quesailResultProfileWindowHost";

} // namespace

void installResultProfileWindowHost(QWidget *window, ResultProfileWindowHost host) {
    if (!window)
        return;
    auto holder = std::make_shared<ResultProfileWindowHost>(std::move(host));
    window->setProperty(kWindowHostProp, QVariant::fromValue(holder));
}

std::optional<ResultProfileWindowHost> findResultProfileWindowHost(const QWidget *widget) {
    for (const QWidget *cur = widget; cur; cur = cur->parentWidget()) {
        const QVariant v = cur->property(kWindowHostProp);
        if (v.canConvert<std::shared_ptr<ResultProfileWindowHost>>()) {
            const auto ptr = v.value<std::shared_ptr<ResultProfileWindowHost>>();
            if (ptr)
                return *ptr;
        }
    }
    if (widget && widget->window() && widget->window() != widget) {
        const QVariant v = widget->window()->property(kWindowHostProp);
        if (v.canConvert<std::shared_ptr<ResultProfileWindowHost>>()) {
            const auto ptr = v.value<std::shared_ptr<ResultProfileWindowHost>>();
            if (ptr)
                return *ptr;
        }
    }
    return std::nullopt;
}

quesail::QueryResult extractBoundedQueryResultFromModel(const QAbstractItemModel *model,
                                                        int maxRows,
                                                        const QString &title) {
    quesail::QueryResult out;
    if (!model)
        return out;
    const int cols = model->columnCount();
    const int rawRows = model->rowCount();
    const int cap = qBound(1, maxRows, 100000);
    const int takeRows = qMin(rawRows, cap);
    out.title = title;
    out.truncated = rawRows > cap;
    out.columns.reserve(cols);
    out.columnTypes.reserve(cols);
    for (int c = 0; c < cols; ++c) {
        QString name = model->headerData(c, Qt::Horizontal, Qt::UserRole).toString().trimmed();
        if (name.isEmpty()) {
            name = model->headerData(c, Qt::Horizontal, Qt::DisplayRole).toString().trimmed();
            const int nl = name.indexOf(QLatin1Char('\n'));
            if (nl >= 0)
                name = name.left(nl).trimmed();
        }
        if (name.isEmpty())
            name = quesail::trText(QStringLiteral("第 %1 列")).arg(c + 1);
        out.columns.push_back(name);
        out.columnTypes.push_back(model->headerData(c, Qt::Horizontal, Qt::UserRole + 1).toString().trimmed());
    }
    out.rows.reserve(takeRows);
    for (int r = 0; r < takeRows; ++r) {
        QVector<QVariant> row;
        row.reserve(cols);
        for (int c = 0; c < cols; ++c) {
            const QModelIndex idx = model->index(r, c);
            QVariant val = model->data(idx, Qt::UserRole);
            if (!val.isValid())
                val = model->data(idx, Qt::DisplayRole);
            row.push_back(val);
        }
        out.rows.push_back(std::move(row));
    }
    return out;
}

QVector<HeaderMiniProfile> buildHeaderMiniProfiles(const quesail::DatasetProfileReport &report) {
    QVector<HeaderMiniProfile> list;
    list.reserve(int(report.columns.size()));
    for (const auto &c : report.columns) {
        HeaderMiniProfile mp;
        if (c.totalRows > 0) {
            const double inv = 1.0 / double(c.totalRows);
            mp.validRatio = qBound(0.0, double(c.validNonEmptyCount) * inv, 1.0);
            mp.emptyRatio = qBound(0.0, double(c.emptyStringCount + c.whitespaceOnlyCount) * inv, 1.0);
            mp.nullRatio = qBound(0.0, double(c.nullCount) * inv, 1.0);
        }
        mp.hasCritical = (c.maxSeverity == quesail::ProfileQualitySeverity::Critical);
        mp.hasWarning = (c.maxSeverity == quesail::ProfileQualitySeverity::Warning);
        mp.tooltip = quesail::trText(QStringLiteral("%1 · 填充率 %2% · 去重 %3"))
                         .arg(c.columnName)
                         .arg(QString::number(c.fillRatePercent, 'f', 1))
                         .arg(c.distinctCount);
        list.push_back(mp);
    }
    return list;
}

void setGridHeaderMiniProfiles(QTableView *grid, const QVector<HeaderMiniProfile> &profiles) {
    if (!grid)
        return;
    QVariantList packed;
    packed.reserve(int(profiles.size()));
    for (const auto &mp : profiles) {
        QVariantMap m;
        m.insert(QStringLiteral("v"), mp.validRatio);
        m.insert(QStringLiteral("e"), mp.emptyRatio);
        m.insert(QStringLiteral("n"), mp.nullRatio);
        m.insert(QStringLiteral("w"), mp.hasWarning);
        m.insert(QStringLiteral("c"), mp.hasCritical);
        m.insert(QStringLiteral("t"), mp.tooltip);
        packed.push_back(m);
    }
    grid->setProperty(kHeaderMiniProfilesProp, packed);
    if (auto *hdr = grid->horizontalHeader()) {
        hdr->updateGeometry();
        if (hdr->viewport())
            hdr->viewport()->update();
    }
}

void clearGridHeaderMiniProfiles(QTableView *grid) {
    if (!grid)
        return;
    grid->setProperty(kHeaderMiniProfilesProp, QVariantList{});
    if (auto *hdr = grid->horizontalHeader()) {
        hdr->updateGeometry();
        if (hdr->viewport())
            hdr->viewport()->update();
    }
}

} // namespace quesail::ui

Q_DECLARE_METATYPE(std::shared_ptr<quesail::ui::ResultProfileWindowHost>)
