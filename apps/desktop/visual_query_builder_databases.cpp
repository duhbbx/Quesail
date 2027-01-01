// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "visual_query_builder_pane.hpp"

#include "catalog_node_context.hpp"
#include "catalog_surface_spec.hpp"
#include "components.hpp"
#include "scope_catalog_service.hpp"
#include "quesail/credentials.hpp"

#include <QPointer>
#include <QSignalBlocker>

bool VisualQueryBuilderPane::usesDatabaseSelector() const {
    if (currentProfile_.id.isEmpty())
        return false;
    const auto spec = quesail::scopeNamespaceSpec(currentProfile_);
    return spec.hasDatabase && spec.hasSchema;
}

QString VisualQueryBuilderPane::selectedDatabase() const {
    if (!usesDatabaseSelector())
        return currentProfile_.database.trimmed();
    if (databaseSelect_) {
        const QString dataDb = databaseSelect_->currentData().toString().trimmed();
        if (!dataDb.isEmpty())
            return dataDb;
        const QString textDb = databaseSelect_->currentText().trimmed();
        if (!textDb.isEmpty())
            return textDb;
    }
    if (!currentDatabase_.trimmed().isEmpty())
        return currentDatabase_.trimmed();
    return currentProfile_.database.trimmed();
}

quesail::ConnectionProfile VisualQueryBuilderPane::effectiveProfile() const {
    quesail::ConnectionProfile copy = currentProfile_;
    if (usesDatabaseSelector()) {
        const QString db = selectedDatabase();
        if (!db.isEmpty())
            copy.database = db;
    }
    return copy;
}

void VisualQueryBuilderPane::syncDatabaseControl(const QString &preferredDatabase) {
    if (!databaseSelect_)
        return;
    const bool show = usesDatabaseSelector();
    databaseSelect_->setVisible(show);
    if (!show) {
        QSignalBlocker blocker(databaseSelect_);
        databaseSelect_->clear();
        currentDatabase_ = currentProfile_.database.trimmed();
        database = currentDatabase_;
        return;
    }

    const QString desired = !preferredDatabase.trimmed().isEmpty()
                                ? preferredDatabase.trimmed()
                                : (!currentDatabase_.trimmed().isEmpty()
                                       ? currentDatabase_.trimmed()
                                       : currentProfile_.database.trimmed());

    QStringList items = discoveredDatabases_;
    if (!desired.isEmpty() && !items.contains(desired, Qt::CaseInsensitive))
        items.prepend(desired);
    const QString profileDb = currentProfile_.database.trimmed();
    if (!profileDb.isEmpty() && !items.contains(profileDb, Qt::CaseInsensitive))
        items.append(profileDb);

    {
        QSignalBlocker blocker(databaseSelect_);
        databaseSelect_->clear();
        const QIcon dbIcon = quesail::ui::objectIcon(QStringLiteral("database"));
        for (int i = 0; i < int(items.size()); ++i)
            databaseSelect_->addItem(dbIcon, items.at(i), items.at(i));
        if (!desired.isEmpty()) {
            const int idx = quesail::ui::findComboDataCaseInsensitive(databaseSelect_, desired);
            if (idx >= 0)
                databaseSelect_->setCurrentIndex(idx);
        } else if (databaseSelect_->count() > 0) {
            databaseSelect_->setCurrentIndex(0);
        }
    }
    currentDatabase_ = selectedDatabase();
    database = currentDatabase_;
}

void VisualQueryBuilderPane::fetchDatabasesAsync() {
    if (!usesDatabaseSelector()) {
        discoveredDatabases_.clear();
        return;
    }
    quesail::ConnectionProfile probe = currentProfile_;
    if (!quesail::tryPrepareSilentCredentials(probe)) {
        needsAuthProfileId_ = currentProfile_.id;
        return;
    }

    const quint64 gen = ++dbFetchGen_;
    const QString profileId = currentProfile_.id;
    const QString wantedDb = selectedDatabase();
    QPointer<VisualQueryBuilderPane> self(this);
    quesail::ui::ScopeCatalogService::instance().fetchDatabases(
        probe, true, this,
        [self, gen, profileId, wantedDb](const quesail::ui::ScopeListResult &res) {
            if (!self || gen != self->dbFetchGen_ || self->currentProfile_.id != profileId)
                return;
            if (!res.error.isEmpty() || res.items.isEmpty())
                return;
            self->discoveredDatabases_ = res.items;
            const QString keepDb = !self->selectedDatabase().isEmpty() ? self->selectedDatabase() : wantedDb;
            self->syncDatabaseControl(keepDb);
        });
}

void VisualQueryBuilderPane::onDatabaseChanged() {
    if (syncingUi_ || currentProfile_.id.isEmpty() || !usesDatabaseSelector())
        return;
    const QString nextDb = selectedDatabase();
    if (nextDb.isEmpty())
        return;
    currentDatabase_ = nextDb;
    database = currentDatabase_;
    cachedDefinitions_.clear();
    availableTables_.clear();
    populateTablePalette();
    startLoadSchemasAndTables(effectiveProfile(), {});
}
