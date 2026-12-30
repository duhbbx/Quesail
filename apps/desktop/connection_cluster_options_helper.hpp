// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"
#include "quesail/types.hpp"

#include <QMap>
#include <QPair>
#include <QString>
#include <QVector>
#include <functional>

class QFormLayout;
class QWidget;

namespace quesail::ui {

class CheckBox;
class NumberInput;
class Select;
class TextInput;

class ConnectionClusterOptionsHelper final {
public:
    explicit ConnectionClusterOptionsHelper(QFormLayout *advancedForm,
                                            std::function<void()> onChanged);

    void loadFromExtraOptions(const QVector<QPair<QString, QString>> &props);
    void applyToExtraOptions(DatabaseKind kind, QVector<QPair<QString, QString>> &props) const;
    void updateVisibility(QFormLayout *advancedForm, DatabaseKind kind);

private:
    static void upsertOrRemove(QVector<QPair<QString, QString>> &props,
                               const QString &key,
                               const QString &value);

    // PostgreSQL family
    Select *pgTargetSessionAttrs_ = nullptr;
    Select *pgLoadBalanceHosts_ = nullptr;

    // Dameng DM8
    Select *dmLoginMode_ = nullptr;
    CheckBox *dmRwSeparate_ = nullptr;
    NumberInput *dmRwPercent_ = nullptr;
    NumberInput *dmSwitchTimes_ = nullptr;
    NumberInput *dmSwitchInterval_ = nullptr;

    // MySQL / MariaDB / Distributed SQL
    Select *mysqlClusterRouting_ = nullptr;

    // Oracle RAC / Data Guard
    CheckBox *oracleLoadBalance_ = nullptr;
    CheckBox *oracleFailover_ = nullptr;

    // SQL Server Always On AG
    CheckBox *sqlServerMultiSubnet_ = nullptr;
    Select *sqlServerAppIntent_ = nullptr;

    // MongoDB / DocumentDB
    TextInput *mongoReplicaSet_ = nullptr;
    Select *mongoReadPreference_ = nullptr;
};

} // namespace quesail::ui
