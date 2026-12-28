// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/result_profiler.hpp"
#include "quesail/types.hpp"

#include <QString>
#include <QVector>
#include <functional>
#include <optional>

class QAbstractItemModel;
class QTableView;
class QWidget;

namespace quesail::ui {

using ProfileSqlDoneCallback = std::function<void(const quesail::QueryResult &result, const QString &error)>;
using ProfileSqlCancelCallback = std::function<void()>;

struct ResultProfileWindowHost {
    std::function<std::optional<quesail::ConnectionProfile>(const QString &profileId)> profileForId;
    std::function<ProfileSqlCancelCallback(const quesail::ConnectionProfile &profile,
                                           const QString &database,
                                           const QString &schema,
                                           const QString &sql,
                                           ProfileSqlDoneCallback done)> executeSql;
    std::function<void(const QString &sql,
                       const QString &profileId,
                       const QString &database,
                       const QString &schema)> openSqlInEditor;
    std::function<void(const QString &prompt)> sendPromptToAi;
};

void installResultProfileWindowHost(QWidget *window, ResultProfileWindowHost host);
std::optional<ResultProfileWindowHost> findResultProfileWindowHost(const QWidget *widget);

quesail::QueryResult extractBoundedQueryResultFromModel(const QAbstractItemModel *model,
                                                        int maxRows = 100000,
                                                        const QString &title = {});

// Phase 3: Header mini-bar overlay data attached to any QTableView using ResultHeaderView
inline constexpr const char *kHeaderMiniProfilesProp = "quesailHeaderMiniProfiles";

struct HeaderMiniProfile {
    double validRatio = 0.0;
    double emptyRatio = 0.0;
    double nullRatio = 0.0;
    bool hasWarning = false;
    bool hasCritical = false;
    QString tooltip;
};

QVector<HeaderMiniProfile> buildHeaderMiniProfiles(const quesail::DatasetProfileReport &report);
void setGridHeaderMiniProfiles(QTableView *grid, const QVector<HeaderMiniProfile> &profiles);
void clearGridHeaderMiniProfiles(QTableView *grid);

} // namespace quesail::ui
