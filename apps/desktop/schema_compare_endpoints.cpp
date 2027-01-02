// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "schema_compare_pane.hpp"
#include "tool_pane_project_scope.hpp"
#include "background_job.hpp"
#include "catalog_surface_spec.hpp"
#include "components.hpp"
#include "scope_catalog_service.hpp"
#include "quesail/catalog.hpp"
#include "quesail/credentials.hpp"
#include "quesail/database.hpp"
#include "quesail/database_scope.hpp"
#include "quesail/i18n.hpp"
#include "quesail/profile_store.hpp"

#include <QLineEdit>
#include <QMetaObject>
#include <QPointer>
#include <QSignalBlocker>
#include <QStringListModel>
#include <QThread>
#include <algorithm>
#include <memory>

namespace {

using K = quesail::DatabaseKind;

using CompareNamespaceSupport = quesail::ScopeNamespaceSpec;

CompareNamespaceSupport namespaceSupportFor(const quesail::ConnectionProfile &profile) {
    return quesail::scopeNamespaceSpec(profile);
}

QStringList extractDatabaseChoices(const QVector<quesail::CatalogNode> &nodes) {
    return quesail::ui::ScopeCatalogService::extractDatabaseNames(nodes);
}

QStringList extractSchemaChoices(const QVector<quesail::CatalogNode> &nodes, const QString &databaseFilter) {
    return quesail::ui::ScopeCatalogService::extractSchemaNames(nodes, databaseFilter);
}

QStringList selectStringList(quesail::ui::Select *field) {
    if (!field)
        return {};
    if (auto *model = qobject_cast<QStringListModel *>(field->model()))
        return model->stringList();
    return {};
}

void setEditableSelectItems(quesail::ui::Select *field,
                            const QStringList &rawChoices,
                            const QString &text,
                            bool updateChoices) {
    if (!field)
        return;
    auto *model = qobject_cast<QStringListModel *>(field->model());
    if (!model) {
        model = new QStringListModel(field);
        field->setModel(model);
    }
    QStringList choices = rawChoices;
    if (!choices.contains(QString{}))
        choices.prepend(QString{});
    auto *editor = field->lineEdit();
    const bool keepSelection = editor && editor->text() == text;
    const int cursor = editor ? editor->cursorPosition() : 0;
    const int selStart = editor ? editor->selectionStart() : -1;
    const int selLen = editor ? int(editor->selectedText().size()) : 0;

    const QSignalBlocker bField(field);
    const QSignalBlocker bEditor(editor);
    if (updateChoices && model->stringList() != choices)
        model->setStringList(choices);
    field->setCurrentIndex(choices.indexOf(text));
    if (editor && editor->text() != text)
        editor->setText(text);
    if (editor && keepSelection) {
        if (selStart < 0)
            editor->setCursorPosition(cursor);
        else if (cursor == selStart)
            editor->setSelection(selStart + selLen, -selLen);
        else
            editor->setSelection(selStart, selLen);
    }
}

void setEditableSelectTextOnly(quesail::ui::Select *field, const QString &text) {
    if (!field)
        return;
    setEditableSelectItems(field, selectStringList(field), text, false);
}

bool missingSilentCredentials(quesail::ConnectionProfile &profile) {
    return !quesail::tryPrepareSilentCredentials(profile);
}

} // namespace

void SchemaComparePane::populateConnections() {
    const QString prevSrc = currentProfileId(Side::Source);
    const QString prevDst = currentProfileId(Side::Target);

    {
        QSignalBlocker srcBlock(sourceConnSelect_);
        QSignalBlocker dstBlock(targetConnSelect_);
        sourceConnSelect_->clear();
        targetConnSelect_->clear();

        const bool includeOthers = crossProjectCheck_ && crossProjectCheck_->isChecked();
        const auto pred = [](const quesail::ConnectionProfile &p) {
            return !quesail::isCommandDatabase(p.driver) && !quesail::isNonDatabaseConnection(p.driver);
        };
        populateToolPaneConnectionCombo(this, sourceConnSelect_, profiles_, includeOthers, prevSrc, pred);
        populateToolPaneConnectionCombo(this, targetConnSelect_, profiles_, includeOthers, prevDst, pred);

        if (!prevSrc.isEmpty()) {
            const int idx = sourceConnSelect_->findData(prevSrc);
            if (idx >= 0)
                sourceConnSelect_->setCurrentIndex(idx);
        }
        if (!prevDst.isEmpty()) {
            const int idx = targetConnSelect_->findData(prevDst);
            if (idx >= 0)
                targetConnSelect_->setCurrentIndex(idx);
        } else if (targetConnSelect_->count() > 1 && sourceConnSelect_->currentIndex() == 0) {
            targetConnSelect_->setCurrentIndex(1);
        }
    }

    onConnectionChanged(Side::Source);
    onConnectionChanged(Side::Target);
}

void SchemaComparePane::setSourceSelection(const QString &profileId,
                                           const QString &schema,
                                           const QString &database) {
    int idx = sourceConnSelect_->findData(profileId);
    if (idx < 0 && !profileId.isEmpty() && crossProjectCheck_ && !crossProjectCheck_->isChecked()) {
        QSignalBlocker cb(crossProjectCheck_);
        crossProjectCheck_->setChecked(true);
        populateConnections();
        idx = sourceConnSelect_->findData(profileId);
    }
    if (idx >= 0)
        sourceConnSelect_->setCurrentIndex(idx);
    const auto profOpt = findProfile(profileId);
    const CompareNamespaceSupport sup = profOpt ? namespaceSupportFor(*profOpt) : CompareNamespaceSupport{true, true};
    if (sup.hasDatabase && !sup.hasSchema && database.isEmpty() && !schema.isEmpty()) {
        setEditableSelectTextOnly(sourceDbSelect_, schema);
    } else {
        if (!database.isEmpty())
            setEditableSelectTextOnly(sourceDbSelect_, database);
        if (!schema.isEmpty())
            setEditableSelectTextOnly(sourceSchemaSelect_, schema);
    }
    updateEndpointFieldStates(Side::Source);
    updateActionStates();
}

void SchemaComparePane::setTargetSelection(const QString &profileId,
                                           const QString &schema,
                                           const QString &database) {
    int idx = targetConnSelect_->findData(profileId);
    if (idx < 0 && !profileId.isEmpty() && crossProjectCheck_ && !crossProjectCheck_->isChecked()) {
        QSignalBlocker cb(crossProjectCheck_);
        crossProjectCheck_->setChecked(true);
        populateConnections();
        idx = targetConnSelect_->findData(profileId);
    }
    if (idx >= 0)
        targetConnSelect_->setCurrentIndex(idx);
    const auto profOpt = findProfile(profileId);
    const CompareNamespaceSupport sup = profOpt ? namespaceSupportFor(*profOpt) : CompareNamespaceSupport{true, true};
    if (sup.hasDatabase && !sup.hasSchema && database.isEmpty() && !schema.isEmpty()) {
        setEditableSelectTextOnly(targetDbSelect_, schema);
    } else {
        if (!database.isEmpty())
            setEditableSelectTextOnly(targetDbSelect_, database);
        if (!schema.isEmpty())
            setEditableSelectTextOnly(targetSchemaSelect_, schema);
    }
    updateEndpointFieldStates(Side::Target);
    updateActionStates();
}

void SchemaComparePane::updateEndpointFieldStates(Side side) {
    const bool locked = busy_ || externalBusy_;
    const auto profOpt = findProfile(currentProfileId(side));
    auto *dbSel = (side == Side::Source) ? sourceDbSelect_ : targetDbSelect_;
    auto *schemaSel = (side == Side::Source) ? sourceSchemaSelect_ : targetSchemaSelect_;
    if (!dbSel || !schemaSel)
        return;

    const CompareNamespaceSupport sup = profOpt ? namespaceSupportFor(*profOpt) : CompareNamespaceSupport{false, false};
    dbSel->setVisible(sup.hasDatabase);
    dbSel->setEnabled(!locked && sup.hasDatabase);
    schemaSel->setVisible(sup.hasSchema);
    schemaSel->setEnabled(!locked && sup.hasSchema);

    if (auto *le = dbSel->lineEdit()) {
        le->setPlaceholderText(sup.hasDatabase
                                   ? quesail::trText(QStringLiteral("数据库"))
                                   : QStringLiteral("—"));
    }
    if (auto *le = schemaSel->lineEdit()) {
        le->setPlaceholderText(sup.hasSchema
                                   ? QStringLiteral("Schema")
                                   : QStringLiteral("—"));
    }
}

void SchemaComparePane::onConnectionChanged(Side side) {
    auto &cancel = (side == Side::Source) ? sourceNsCancel_ : targetNsCancel_;
    auto &seq = (side == Side::Source) ? sourceNsSeq_ : targetNsSeq_;
    if (cancel)
        cancel->store(true);
    cancel.reset();
    ++seq;

    const auto profileOpt = findProfile(currentProfileId(side));
    auto *dbSel = (side == Side::Source) ? sourceDbSelect_ : targetDbSelect_;
    auto *schemaSel = (side == Side::Source) ? sourceSchemaSelect_ : targetSchemaSelect_;
    QString &lastAutoDb = (side == Side::Source) ? lastAutoSourceDb_ : lastAutoTargetDb_;
    QString &lastAutoSchema = (side == Side::Source) ? lastAutoSourceSchema_ : lastAutoTargetSchema_;

    if (!profileOpt) {
        setEditableSelectItems(dbSel, {}, {}, true);
        setEditableSelectItems(schemaSel, {}, {}, true);
        lastAutoDb.clear();
        lastAutoSchema.clear();
        updateEndpointFieldStates(side);
        updateActionStates();
        return;
    }

    const CompareNamespaceSupport sup = namespaceSupportFor(*profileOpt);
    const QString suggestedDb = sup.hasDatabase ? profileOpt->database.trimmed() : QString{};
    const QString suggestedSchema = sup.hasSchema ? defaultSchemaForProfile(*profileOpt) : QString{};

    const QVector<quesail::CatalogNode> cached = namespacesProvider_
                                                     ? namespacesProvider_(profileOpt->id)
                                                     : QVector<quesail::CatalogNode>{};
    const QStringList dbChoices = sup.hasDatabase ? extractDatabaseChoices(cached) : QStringList{};
    const QString curDb = currentDatabase(side);
    const QString nextDb = (!sup.hasDatabase)
                               ? QString{}
                               : ((curDb.isEmpty() || curDb == lastAutoDb) ? suggestedDb : curDb);
    const QStringList schemaChoices = sup.hasSchema ? extractSchemaChoices(cached, nextDb) : QStringList{};
    const QString curSchema = currentSchema(side);
    const QString nextSchema = (!sup.hasSchema)
                                   ? QString{}
                                   : ((curSchema.isEmpty() || curSchema == lastAutoSchema) ? suggestedSchema : curSchema);

    setEditableSelectItems(dbSel, dbChoices, nextDb, true);
    setEditableSelectItems(schemaSel, schemaChoices, nextSchema, true);
    lastAutoDb = suggestedDb;
    lastAutoSchema = suggestedSchema;

    updateEndpointFieldStates(side);
    updateActionStates();
    refreshEndpointNamespaces(side, false);
}

void SchemaComparePane::onDatabaseCommitted(Side side) {
    const auto profileOpt = findProfile(currentProfileId(side));
    if (!profileOpt)
        return;
    const CompareNamespaceSupport sup = namespaceSupportFor(*profileOpt);
    if (!sup.hasDatabase || !sup.hasSchema)
        return;
    const QString dbName = currentDatabase(side);
    if (namespacesProvider_) {
        const auto cached = namespacesProvider_(profileOpt->id);
        const QStringList schemas = extractSchemaChoices(cached, dbName);
        if (!schemas.isEmpty())
            applyEndpointNamespaceChoices(side, {}, schemas, false, true);
    }
    refreshEndpointNamespaces(side, false);
}

void SchemaComparePane::applyEndpointNamespaceChoices(Side side,
                                                      const QStringList &databases,
                                                      const QStringList &schemas,
                                                      bool updateDatabases,
                                                      bool updateSchemas) {
    auto *dbSel = (side == Side::Source) ? sourceDbSelect_ : targetDbSelect_;
    auto *schemaSel = (side == Side::Source) ? sourceSchemaSelect_ : targetSchemaSelect_;
    if (updateDatabases)
        setEditableSelectItems(dbSel, databases, currentDatabase(side), true);
    if (updateSchemas)
        setEditableSelectItems(schemaSel, schemas, currentSchema(side), true);
}

void SchemaComparePane::refreshEndpointNamespaces(Side side, bool allowPrompt) {
    if (!nsAuthHooked_) {
        nsAuthHooked_ = true;
        connect(&quesail::ui::ScopeCatalogService::instance(), &quesail::ui::ScopeCatalogService::profileAuthenticated,
                this, [this](const QString &pid) {
                    if (sourceNsNeedsAuth_ && pid == currentProfileId(Side::Source))
                        refreshEndpointNamespaces(Side::Source, false);
                    if (targetNsNeedsAuth_ && pid == currentProfileId(Side::Target))
                        refreshEndpointNamespaces(Side::Target, false);
                });
    }
    const QString profId = currentProfileId(side);
    const auto profOpt = findProfile(profId);
    if (!profOpt)
        return;
    const CompareNamespaceSupport sup = namespaceSupportFor(*profOpt);
    if (!sup.hasDatabase && !sup.hasSchema)
        return;

    bool &needsAuth = (side == Side::Source) ? sourceNsNeedsAuth_ : targetNsNeedsAuth_;
    quesail::ConnectionProfile workProfile = *profOpt;
    if (allowPrompt) {
        auto auth = authenticateProfile(profId);
        if (!auth)
            return;
        workProfile = *auth;
    } else if (missingSilentCredentials(workProfile)) {
        needsAuth = true;
        return;
    }
    needsAuth = false;

    auto &activeCancel = (side == Side::Source) ? sourceNsCancel_ : targetNsCancel_;
    auto &seq = (side == Side::Source) ? sourceNsSeq_ : targetNsSeq_;
    if (activeCancel)
        activeCancel->store(true);
    const auto cancel = activeCancel = quesail::cancellation();
    const quint64 mySeq = ++seq;
    const QString selectedDb = currentDatabase(side);
    const QString targetDb = selectedDb.isEmpty() ? workProfile.database : selectedDb;
    QPointer<SchemaComparePane> guard(this);

    auto fetchSchemasFn = [guard, side, profId, mySeq, cancel, workProfile, targetDb]() {
        if (!guard || cancel->load() || guard->currentProfileId(side) != profId)
            return;
        quesail::ui::ScopeCatalogService::instance().fetchSchemas(
            workProfile, targetDb, false, guard.data(),
            [guard, side, profId, mySeq, cancel](const quesail::ui::ScopeListResult &sres) {
                if (!guard || cancel->load() || sres.cancelled || !sres.error.isEmpty())
                    return;
                const quint64 curSeq = (side == Side::Source) ? guard->sourceNsSeq_ : guard->targetNsSeq_;
                if (curSeq != mySeq || guard->currentProfileId(side) != profId)
                    return;
                guard->applyEndpointNamespaceChoices(side, {}, sres.items, false, true);
            },
            cancel);
    };

    if (sup.hasDatabase) {
        quesail::ui::ScopeCatalogService::instance().fetchDatabases(
            workProfile, false, this,
            [guard, side, profId, mySeq, cancel, sup, targetDb, fetchSchemasFn](const quesail::ui::ScopeListResult &dres) {
                if (!guard || cancel->load() || dres.cancelled || !dres.error.isEmpty())
                    return;
                const quint64 curSeq = (side == Side::Source) ? guard->sourceNsSeq_ : guard->targetNsSeq_;
                if (curSeq != mySeq || guard->currentProfileId(side) != profId)
                    return;
                guard->applyEndpointNamespaceChoices(side, dres.items, {}, true, false);
                if (sup.hasSchema && !targetDb.isEmpty())
                    fetchSchemasFn();
            },
            cancel);
    } else if (sup.hasSchema) {
        fetchSchemasFn();
    }
}

void SchemaComparePane::swapSides() {
    if (busy_ || externalBusy_)
        return;
    const QString srcId = currentProfileId(Side::Source);
    const QString dstId = currentProfileId(Side::Target);
    const QString srcDb = currentDatabase(Side::Source);
    const QString dstDb = currentDatabase(Side::Target);
    const QString srcSchema = currentSchema(Side::Source);
    const QString dstSchema = currentSchema(Side::Target);
    const QStringList srcDbs = selectStringList(sourceDbSelect_);
    const QStringList dstDbs = selectStringList(targetDbSelect_);
    const QStringList srcSchemas = selectStringList(sourceSchemaSelect_);
    const QStringList dstSchemas = selectStringList(targetSchemaSelect_);

    {
        QSignalBlocker b1(sourceConnSelect_);
        QSignalBlocker b2(targetConnSelect_);
        const int sIdx = sourceConnSelect_->findData(dstId);
        const int tIdx = targetConnSelect_->findData(srcId);
        if (sIdx >= 0)
            sourceConnSelect_->setCurrentIndex(sIdx);
        if (tIdx >= 0)
            targetConnSelect_->setCurrentIndex(tIdx);
    }
    setEditableSelectItems(sourceDbSelect_, dstDbs, dstDb, true);
    setEditableSelectItems(targetDbSelect_, srcDbs, srcDb, true);
    setEditableSelectItems(sourceSchemaSelect_, dstSchemas, dstSchema, true);
    setEditableSelectItems(targetSchemaSelect_, srcSchemas, srcSchema, true);
    std::swap(lastAutoSourceDb_, lastAutoTargetDb_);
    std::swap(lastAutoSourceSchema_, lastAutoTargetSchema_);
    updateEndpointFieldStates(Side::Source);
    updateEndpointFieldStates(Side::Target);
    updateActionStates();
}

std::optional<quesail::ConnectionProfile> SchemaComparePane::findProfile(const QString &profileId) const {
    if (!profiles_ || profileId.isEmpty())
        return std::nullopt;
    for (const auto &p : *profiles_) {
        if (p.id == profileId)
            return p;
    }
    return std::nullopt;
}

std::optional<quesail::ConnectionProfile> SchemaComparePane::authenticateProfile(const QString &profileId) {
    if (authenticate_) {
        if (auto auth = authenticate_(profileId))
            return auth;
        return std::nullopt;
    }
    return findProfile(profileId);
}

QString SchemaComparePane::currentProfileId(Side side) const {
    auto *combo = (side == Side::Source) ? sourceConnSelect_ : targetConnSelect_;
    return combo ? combo->currentData().toString() : QString{};
}

QString SchemaComparePane::currentDatabase(Side side) const {
    auto *combo = (side == Side::Source) ? sourceDbSelect_ : targetDbSelect_;
    return combo ? combo->currentText().trimmed() : QString{};
}

QString SchemaComparePane::currentSchema(Side side) const {
    auto *combo = (side == Side::Source) ? sourceSchemaSelect_ : targetSchemaSelect_;
    return combo ? combo->currentText().trimmed() : QString{};
}

QString SchemaComparePane::effectiveSchemaForCompare(Side side) const {
    const auto profOpt = findProfile(currentProfileId(side));
    const QString dbText = currentDatabase(side);
    const QString schemaText = currentSchema(side);
    if (!profOpt)
        return schemaText.isEmpty() ? dbText : schemaText;
    const CompareNamespaceSupport sup = namespaceSupportFor(*profOpt);
    if (sup.hasDatabase && !sup.hasSchema)
        return dbText.isEmpty() ? profOpt->database.trimmed() : dbText;
    return schemaText;
}

quesail::ConnectionProfile SchemaComparePane::scopedProfileForCompare(Side side,
                                                                      const quesail::ConnectionProfile &base) const {
    quesail::ConnectionProfile scoped = base;
    const CompareNamespaceSupport sup = namespaceSupportFor(base);
    const QString dbText = currentDatabase(side);
    if (sup.hasDatabase && !dbText.isEmpty() && scoped.database != dbText) {
        quesail::CatalogNode node;
        node.kind = QStringLiteral("database");
        node.database = dbText;
        node.name = dbText;
        scoped = quesail::scopeDatabase(std::move(scoped), node);
    }
    return scoped;
}

QString SchemaComparePane::defaultSchemaForProfile(const quesail::ConnectionProfile &profile) const {
    if (profile.driver == K::SQLite)
        return QStringLiteral("main");
    if (quesail::isMySqlFamily(profile.driver))
        return profile.database;
    return {};
}
