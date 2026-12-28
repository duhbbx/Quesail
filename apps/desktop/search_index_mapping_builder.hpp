// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail::searchui {

struct SearchMappingFieldRow {
    QString name;
    QString type = QStringLiteral("text");
    QString analyzer;
    QString searchAnalyzer;
    bool addKeywordSubfield = false;
    QString dateFormat;
    int vectorDims = 0;
    QString vectorSimilarity;
    bool indexed = true;
    bool docValues = true;
    int ignoreAbove = 0;
    QString nullValue;
};

struct SearchCreateIndexSpec {
    QString indexName;
    int shards = 1;
    int replicas = 1;
    QString refreshInterval = QStringLiteral("1s");
    QString dynamicPolicy;
    QStringList aliases;
    QVector<SearchMappingFieldRow> fields;
};

struct SearchDynamicSettingsSpec {
    bool applyReplicas = false;
    int replicas = 1;
    QString refreshInterval;
    QString maxResultWindow;
    QString readOnlyAllowDelete;
};

const QStringList &searchFieldTypes();
const QStringList &searchAnalyzers();
const QStringList &searchDateFormats();
const QStringList &searchVectorSimilarities();
QVector<SearchMappingFieldRow> searchIndexPresetFields(const QString &presetKey);
QString summarizeSearchFieldRow(const SearchMappingFieldRow &row);
QJsonObject buildSearchMappingProperties(const QVector<SearchMappingFieldRow> &rows, QString *errorOut = nullptr);
QJsonObject buildSearchCreateIndexBody(const SearchCreateIndexSpec &spec, QString *errorOut = nullptr);
QJsonObject buildSearchDynamicSettingsBody(const SearchDynamicSettingsSpec &spec, QString *errorOut = nullptr);

} // namespace quesail::searchui
