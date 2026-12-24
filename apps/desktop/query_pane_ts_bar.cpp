// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "query_pane_ts_bar.hpp"

#include "components.hpp"
#include "quesail/i18n.hpp"

#include <QHBoxLayout>
#include <QLabel>
#include <QRegularExpression>
#include <QSignalBlocker>
#include <QWidget>

namespace quesail {
namespace {

constexpr const char *kTsRangeLabelName = "tsTimeRangeLabel";
constexpr const char *kTsRangeSelectorName = "tsTimeRangeSelector";
constexpr const char *kTsRefreshLabelName = "tsAutoRefreshLabel";
constexpr const char *kTsRefreshSelectorName = "tsAutoRefreshSelector";

QString rangeToSqlInterval(const QString &range) {
    if (range == QLatin1String("15m")) return QStringLiteral("INTERVAL '15 minutes'");
    if (range == QLatin1String("1h")) return QStringLiteral("INTERVAL '1 hour'");
    if (range == QLatin1String("6h")) return QStringLiteral("INTERVAL '6 hours'");
    if (range == QLatin1String("24h")) return QStringLiteral("INTERVAL '24 hours'");
    if (range == QLatin1String("7d")) return QStringLiteral("INTERVAL '7 days'");
    return {};
}

} // namespace

void attachTimeSeriesToolbarControl(
    QWidget *toolbar,
    QHBoxLayout *tools,
    const std::function<void(const QString &range)> &onRangeSelected,
    const std::function<void(int intervalSec)> &onAutoRefreshChanged) {
    if (!toolbar || !tools)
        return;
    if (toolbar->findChild<QComboBox *>(QString::fromLatin1(kTsRangeSelectorName)))
        return;

    auto *rangeLabel = new QLabel(quesail::trText(QStringLiteral("时间窗口")), toolbar);
    rangeLabel->setObjectName(QString::fromLatin1(kTsRangeLabelName));
    rangeLabel->setProperty("muted", true);
    rangeLabel->setVisible(false);

    auto *rangeSelector = new ui::Select(toolbar);
    rangeSelector->setObjectName(QString::fromLatin1(kTsRangeSelectorName));
    rangeSelector->setAccessibleName(quesail::trText(QStringLiteral("时间窗口")));
    rangeSelector->addItem(quesail::trText(QStringLiteral("不限定")), QString{});
    rangeSelector->addItem(QStringLiteral("15m"), QStringLiteral("15m"));
    rangeSelector->addItem(QStringLiteral("1h"), QStringLiteral("1h"));
    rangeSelector->addItem(QStringLiteral("6h"), QStringLiteral("6h"));
    rangeSelector->addItem(QStringLiteral("24h"), QStringLiteral("24h"));
    rangeSelector->addItem(QStringLiteral("7d"), QStringLiteral("7d"));
    rangeSelector->setVisible(false);
    QObject::connect(rangeSelector, QOverload<int>::of(&QComboBox::activated), rangeSelector,
                     [rangeSelector, onRangeSelected](int idx) {
                         const QString r = rangeSelector->itemData(idx).toString();
                         if (!r.isEmpty() && onRangeSelected)
                             onRangeSelected(r);
                     });

    auto *refreshLabel = new QLabel(quesail::trText(QStringLiteral("自动刷新")), toolbar);
    refreshLabel->setObjectName(QString::fromLatin1(kTsRefreshLabelName));
    refreshLabel->setProperty("muted", true);
    refreshLabel->setVisible(false);

    auto *refreshSelector = new ui::Select(toolbar);
    refreshSelector->setObjectName(QString::fromLatin1(kTsRefreshSelectorName));
    refreshSelector->setAccessibleName(quesail::trText(QStringLiteral("自动刷新")));
    refreshSelector->addItem(quesail::trText(QStringLiteral("关闭")), 0);
    refreshSelector->addItem(QStringLiteral("5s"), 5);
    refreshSelector->addItem(QStringLiteral("15s"), 15);
    refreshSelector->addItem(QStringLiteral("30s"), 30);
    refreshSelector->addItem(QStringLiteral("60s"), 60);
    refreshSelector->setVisible(false);
    QObject::connect(refreshSelector, QOverload<int>::of(&QComboBox::currentIndexChanged), refreshSelector,
                     [refreshSelector, onAutoRefreshChanged](int idx) {
                         if (onAutoRefreshChanged)
                             onAutoRefreshChanged(refreshSelector->itemData(idx).toInt());
                     });

    tools->addWidget(rangeLabel);
    tools->addWidget(rangeSelector);
    tools->addWidget(refreshLabel);
    tools->addWidget(refreshSelector);
}

void syncTimeSeriesToolbarControl(QWidget *pane, DatabaseKind, bool show) {
    if (!pane)
        return;
    for (const char *name : {kTsRangeLabelName, kTsRangeSelectorName,
                             kTsRefreshLabelName, kTsRefreshSelectorName}) {
        if (auto *w = pane->findChild<QWidget *>(QString::fromLatin1(name)))
            w->setVisible(show);
    }
    if (!show) {
        if (auto *refresh = pane->findChild<QComboBox *>(QString::fromLatin1(kTsRefreshSelectorName))) {
            const QSignalBlocker block(refresh);
            refresh->setCurrentIndex(0);
        }
    }
}

QString applyTimeSeriesRangeToQuery(DatabaseKind driver,
                                    const QString &query,
                                    const QString &range) {
    const QString trimmed = range.trimmed();
    if (trimmed.isEmpty())
        return query;
    QString out = query;

    if (driver == DatabaseKind::VictoriaMetrics) {
        const QRegularExpression bracketRe(QStringLiteral(R"(\[\s*\d+[smhdwy]\s*\])"));
        if (bracketRe.match(out).hasMatch())
            out.replace(bracketRe, QStringLiteral("[%1]").arg(trimmed));
        else if (!out.trimmed().isEmpty())
            out = QStringLiteral("rate(%1[%2])").arg(out.trimmed(), trimmed);
        return out;
    }

    if (driver == DatabaseKind::InfluxDb) {
        const QRegularExpression fluxRe(QStringLiteral(R"(range\s*\(\s*start\s*:\s*-[0-9]+[smhdwy]\s*\))"));
        if (fluxRe.match(out).hasMatch()) {
            out.replace(fluxRe, QStringLiteral("range(start: -%1)").arg(trimmed));
            return out;
        }
        const QRegularExpression influxQlRe(QStringLiteral(R"(now\s*\(\s*\)\s*-\s*[0-9]+[smhdwy])"),
                                            QRegularExpression::CaseInsensitiveOption);
        if (influxQlRe.match(out).hasMatch()) {
            out.replace(influxQlRe, QStringLiteral("now() - %1").arg(trimmed));
            return out;
        }
        return out;
    }

    const QString sqlInterval = rangeToSqlInterval(trimmed);
    if (!sqlInterval.isEmpty()) {
        const QRegularExpression intervalRe(
            QStringLiteral(R"(INTERVAL\s+'[0-9]+\s+(?:second|minute|hour|day|week|month)s?')"),
            QRegularExpression::CaseInsensitiveOption);
        if (intervalRe.match(out).hasMatch()) {
            out.replace(intervalRe, sqlInterval);
            return out;
        }
        const QRegularExpression shortRe(
            QStringLiteral(R"(now\s*\(\s*\)\s*-\s*[0-9]+[smhd])"),
            QRegularExpression::CaseInsensitiveOption);
        if (shortRe.match(out).hasMatch()) {
            out.replace(shortRe, QStringLiteral("now() - %1").arg(trimmed));
            return out;
        }
    }
    return out;
}

} // namespace quesail
