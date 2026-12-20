// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/chart_model.hpp"
#include <QByteArray>
#include <QJsonObject>
#include <QPair>
#include <QString>
#include <QVector>

namespace quesail {

struct BiDashboardCard {
    QString id;
    QString title;
    QString connectionId;
    QString schema;
    QString sql;
    ChartSpec spec;
    int colSpan = 1;
    int refreshSeconds = 0;
};

struct BiDashboard {
    QString id;
    QString name;
    QString description;
    QVector<BiDashboardCard> cards;
};

QJsonObject biDashboardToJson(const BiDashboard &dashboard);
BiDashboard biDashboardFromJson(const QJsonObject &obj);

bool loadBiDashboards(const QString &filePath, QVector<BiDashboard> &out, QString *error = nullptr);
bool saveBiDashboards(const QString &filePath, const QVector<BiDashboard> &dashboards, QString *error = nullptr);

QByteArray exportBiDashboardHtml(const BiDashboard &dashboard,
                                   const QVector<QPair<QString, QByteArray>> &cardSvgs,
                                   bool darkTheme = false);

} // namespace quesail
