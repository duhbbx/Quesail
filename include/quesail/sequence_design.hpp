// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "source_design.hpp"

namespace quesail {
// Capabilities describe schema objects, never counters, identity columns or
// message offsets. Unknown/custom protocols do not imply sequence support.
bool supportsSequences(DatabaseKind);
bool supportsSequences(const ConnectionProfile &);
bool supportsSequenceAlter(DatabaseKind);
bool supportsSequenceRename(DatabaseKind);
bool supportsSequenceCascade(DatabaseKind);
struct SequenceParameterField {
    QString key, label;
    QStringList choices;
    QString hint;
};
QJsonObject sequenceParameterDefaults(const ConnectionProfile &,
                                      const SourceDefinition &);
QVector<SequenceParameterField>
sequenceParameterFields(const ConnectionProfile &, const SourceDefinition &,
                        const QJsonObject &values = {});
QString sequenceParameterSql(const ConnectionProfile &,
                             const SourceDefinition &, const CatalogNode &,
                             const QJsonObject &values);
bool sequenceFolderParent(const ConnectionProfile &, const CatalogNode &);
void verifySequenceSessionScope(Database &, const ConnectionProfile &,
                                const CatalogNode &, const Cancellation &);
QString sequenceQualifiedName(const ConnectionProfile &, const CatalogNode &);
QString sequenceNextValueSql(const ConnectionProfile &, const CatalogNode &);
QString sequenceCurrentValueSql(const ConnectionProfile &, const CatalogNode &);
QString sequenceListSql(const ConnectionProfile &, const CatalogNode &);
QString sequenceDetailsSql(const ConnectionProfile &, const CatalogNode &);
CatalogResult loadSequenceCatalog(Database &, const ConnectionProfile &,
                                  const CatalogNode &, const Cancellation &);
SourceDefinition readSequenceDefinition(Database &, const ConnectionProfile &,
                                        const CatalogNode &,
                                        const Cancellation &);
QString sequenceTemplate(const ConnectionProfile &, const CatalogNode &);
QString sequenceEditSql(const SourceDefinition &);
QString rewriteSequenceTarget(const QString &, const ConnectionProfile &,
                              const CatalogNode &);
QString sequenceDropSql(const ConnectionProfile &, const CatalogNode &,
                        bool cascade = false);
QString sequenceRenameSql(const ConnectionProfile &, const CatalogNode &,
                          const QString &);
// Validates identity and one DDL statement before a connection is opened.
QString sequenceChangeSql(const ConnectionProfile &, const SourceDefinition &,
                          const CatalogNode &, const QString &,
                          bool remove = false);
SourceDesignResult applySequenceChanges(Database &, const ConnectionProfile &,
                                        const SourceDefinition &,
                                        const CatalogNode &, const QString &,
                                        bool, const Cancellation &);
SourceDesignResult applySequenceChanges(const ConnectionProfile &,
                                        const SourceDefinition &,
                                        const CatalogNode &, const QString &,
                                        bool, const Cancellation &);

struct SequenceSyncSpec {
    QString schema;
    QString name;
    qint64 startValue = 1;
    qint64 incrementBy = 1;
    std::optional<qint64> minValue;
    std::optional<qint64> maxValue;
    qint64 cacheSize = 1;
    bool cycle = false;
    std::optional<qint64> lastValue;
    bool isCalled = true;
};
QStringList buildSequenceCreateOrSyncSql(DatabaseKind kind, const SequenceSyncSpec &spec);
QString buildPostgresSequenceSetValueSql(const QString &schema,
                                         const QString &sequenceName,
                                         qint64 value,
                                         bool isCalled = true);
QString buildPostgresPostImportSequenceResyncSql(const QString &schema,
                                                 const QString &tableName,
                                                 const QString &serialColumn);
} // namespace quesail
