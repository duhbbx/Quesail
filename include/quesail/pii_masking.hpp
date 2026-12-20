// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "types.hpp"

#include <QChar>
#include <QJsonObject>
#include <QString>
#include <QVariant>
#include <QVector>

namespace quesail {

enum class PiiRuleKind {
    MobilePhone,
    IdCard,
    Email,
    BankCard,
    SecretToken,
    CustomRegex
};

QString piiRuleKindKey(PiiRuleKind kind);
PiiRuleKind piiRuleKindFromKey(const QString &key);
QString piiRuleKindLabel(PiiRuleKind kind);

struct PiiMaskRule {
    QString id;
    QString name;
    PiiRuleKind kind = PiiRuleKind::CustomRegex;
    QString columnNamePattern;
    QString valueRegex;
    int keepPrefix = 3;
    int keepSuffix = 4;
    QChar maskChar = QLatin1Char('*');
    bool enabled = true;

    bool operator==(const PiiMaskRule &other) const;
    bool operator!=(const PiiMaskRule &other) const { return !(*this == other); }
};

struct PiiMaskingConfig {
    bool enabled = true;
    QVector<PiiMaskRule> rules;

    bool operator==(const PiiMaskingConfig &other) const;
    bool operator!=(const PiiMaskingConfig &other) const { return !(*this == other); }
};

PiiMaskingConfig defaultPiiMaskingConfig();

QJsonObject piiMaskingConfigToJson(const PiiMaskingConfig &config);
PiiMaskingConfig piiMaskingConfigFromJson(const QJsonObject &obj);

bool loadPiiMaskingConfig(const QString &filePath, PiiMaskingConfig &out, QString *error = nullptr);
bool savePiiMaskingConfig(const QString &filePath, const PiiMaskingConfig &config, QString *error = nullptr);

QString maskStringValue(const QString &raw,
                        PiiRuleKind kind,
                        int keepPrefix = 3,
                        int keepSuffix = 4,
                        QChar maskChar = QLatin1Char('*'));

QVariant maskCellValue(const QString &columnName,
                       const QVariant &value,
                       const PiiMaskingConfig &config,
                       bool *maskedOut = nullptr);

QueryResult maskQueryResult(const QueryResult &input, const PiiMaskingConfig &config);

QString maskSqlOrTextForAi(const QString &text,
                           const PiiMaskingConfig &config,
                           int maxBytes = 65536);

} // namespace quesail
