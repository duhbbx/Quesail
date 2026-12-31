// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/chart_model.hpp"
#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QPair>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

enum class BiCardType { Chart, Kpi, Table, Markdown };

struct BiDashboardParam {
    QString name;
    QString label;
    QString defaultValue;
    QString currentValue;
    QStringList options;
};

struct BiDashboardCard {
    QString id;
    QString title;
    BiCardType cardType = BiCardType::Chart;
    QString connectionId;
    QString database;
    QString schema;
    QString sql;
    QString markdownContent;
    ChartSpec spec;
    int colSpan = 6; // 12-column grid (3, 4, 6, 8, 12)
    int heightPx = 360;
    int refreshSeconds = 0;
};

struct BiDashboard {
    QString id;
    QString name;
    QString description;
    QVector<BiDashboardParam> params;
    QVector<BiDashboardCard> cards;
    int autoRefreshSeconds = 0;
    bool autoRefreshPaused = false;
    int gridVersion = 2;
};

QString substituteBiDashboardParams(const QString &sql,
                                    const QVector<BiDashboardParam> &params);

QJsonObject biDashboardToJson(const BiDashboard &dashboard);
BiDashboard biDashboardFromJson(const QJsonObject &obj);

bool loadBiDashboards(const QString &filePath, QVector<BiDashboard> &out, QString *error = nullptr);
bool saveBiDashboards(const QString &filePath, const QVector<BiDashboard> &dashboards, QString *error = nullptr);

QByteArray exportBiDashboardHtml(const BiDashboard &dashboard,
                                 const QVector<QPair<QString, QByteArray>> &cardSvgs,
                                 bool darkTheme = false,
                                 const ChartRenderTheme *theme = nullptr,
                                 const QHash<QString, QueryResult> *tableResults = nullptr);

} // namespace quesail
