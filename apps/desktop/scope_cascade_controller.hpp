// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "catalog_surface_spec.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/catalog.hpp"
#include "quesail/types.hpp"

#include <QObject>
#include <QStringList>
#include <QVector>
#include <functional>
#include <optional>

class QComboBox;
class QLabel;

namespace quesail::ui {

class MultiSelectComboBox;

struct ScopeCascadeState {
    bool loading = false;
    bool needsCredentials = false;
    QString error;
    QString stageLabel;
};

struct ScopeCascadeBindings {
    QComboBox *connection = nullptr;
    QComboBox *database = nullptr;
    QLabel *databaseLabel = nullptr;
    QComboBox *schema = nullptr;
    MultiSelectComboBox *multiSchema = nullptr;
    QLabel *schemaLabel = nullptr;
    QComboBox *table = nullptr;
    QString allDatabasesLabel;
    QString allSchemasLabel;
    bool autoLoadOnInit = true;
    bool autoLoadTables = false;
    bool hideUnsupportedFields = true;
    std::function<std::optional<ConnectionProfile>(const QString &)> profileLookup;
    std::function<QVector<CatalogNode>(const QString &)> cachedNamespaces;
    std::function<void(const ScopeCascadeState &)> onStateChanged;
    std::function<void()> onScopeChanged;
    std::function<void(const QVector<CatalogNode> &)> onTablesLoaded;
};

class ScopeCascadeController final : public QObject {
    Q_OBJECT

public:
    explicit ScopeCascadeController(ScopeCascadeBindings bindings, QObject *parent = nullptr);
    ~ScopeCascadeController() override;

    void onConnectionChanged(const QString &preferredDb = {},
                             const QString &preferredSchema = {},
                             const QString &preferredTable = {},
                             bool preserveCurrent = false);
    void refresh(bool silent = true, bool preserveSelection = true);
    void setLocked(bool locked);
    void cancel();

    QString currentProfileId() const;
    QString currentDatabase() const;
    QString currentSchema() const;
    QStringList currentSchemas() const;
    ScopeNamespaceSpec currentSpec() const;

private:
    void applyFieldStates(const std::optional<ConnectionProfile> &profOpt);
    void updateComboChoices(QComboBox *combo,
                            const QStringList &items,
                            const QString &allLabel,
                            const QString &selectedValue);
    void onDatabaseCommitted();
    void onSchemaCommitted();
    void fetchDatabasesStage(const ConnectionProfile &profile,
                             bool silent,
                             bool preserveSelection,
                             const QString &preferredDb,
                             const QString &preferredSchema,
                             const QString &preferredTable);
    void fetchSchemasStage(const ConnectionProfile &profile,
                           const QString &dbName,
                           bool silent,
                           bool preserveSelection,
                           const QString &preferredSchema,
                           const QString &preferredTable);
    void fetchTablesStage(const ConnectionProfile &profile,
                          const QString &dbName,
                          const QString &schemaName,
                          bool silent,
                          const QString &preferredTable);
    void emitState(const ScopeCascadeState &state);

    ScopeCascadeBindings bindings_;
    ScopeNamespaceSpec currentSpec_;
    Cancellation activeCancel_;
    quint64 seq_ = 0;
    bool locked_ = false;
    bool needsCredentials_ = false;
    bool syncing_ = false;
};

} // namespace quesail::ui
