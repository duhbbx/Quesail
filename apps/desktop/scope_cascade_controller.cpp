// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "scope_cascade_controller.hpp"

#include "batch_compile_controls.hpp"
#include "scope_catalog_service.hpp"
#include "quesail/i18n.hpp"

#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QSignalBlocker>
#include <QStringListModel>
#include <QTimer>

namespace quesail::ui {

namespace {

QString comboValue(const QComboBox *combo) {
    if (!combo)
        return {};
    if (combo->isEditable())
        return combo->currentText().trimmed();
    const QVariant data = combo->currentData();
    if (data.isValid() && !data.toString().isNull())
        return data.toString().trimmed();
    return combo->currentText().trimmed();
}

void setEditableComboPreservingCursor(QComboBox *combo,
                                      const QStringList &rawChoices,
                                      const QString &text,
                                      bool updateChoices) {
    auto *model = qobject_cast<QStringListModel *>(combo->model());
    if (!model) {
        model = new QStringListModel(combo);
        combo->setModel(model);
    }
    QStringList choices = rawChoices;
    if (!choices.contains(QString{}))
        choices.prepend(QString{});
    auto *editor = combo->lineEdit();
    const bool keepSelection = editor && editor->text() == text;
    const int cursor = editor ? editor->cursorPosition() : 0;
    const int selStart = editor ? editor->selectionStart() : -1;
    const int selLen = editor ? int(editor->selectedText().size()) : 0;

    const QSignalBlocker bCombo(combo);
    const QSignalBlocker bEditor(editor);
    if (updateChoices && model->stringList() != choices)
        model->setStringList(choices);
    combo->setCurrentIndex(choices.indexOf(text));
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

QString pickPreferred(const QStringList &choices,
                      const QString &preferred,
                      const QString &fallback,
                      bool allowEmpty) {
    if (!preferred.isEmpty()) {
        for (int i = 0; i < int(choices.size()); ++i) {
            if (choices.at(i).compare(preferred, Qt::CaseInsensitive) == 0)
                return choices.at(i);
        }
        return preferred;
    }
    if (allowEmpty)
        return {};
    if (!fallback.isEmpty()) {
        for (int i = 0; i < int(choices.size()); ++i) {
            if (choices.at(i).compare(fallback, Qt::CaseInsensitive) == 0)
                return choices.at(i);
        }
    }
    return choices.isEmpty() ? fallback : choices.first();
}

} // namespace

ScopeCascadeController::ScopeCascadeController(ScopeCascadeBindings bindings, QObject *parent)
    : QObject(parent), bindings_(std::move(bindings)) {
    if (bindings_.connection) {
        connect(bindings_.connection, QOverload<int>::of(&QComboBox::currentIndexChanged),
                this, [this](int) {
                    if (!syncing_)
                        onConnectionChanged();
                });
    }
    if (bindings_.database) {
        if (bindings_.database->isEditable()) {
            connect(bindings_.database, QOverload<int>::of(&QComboBox::activated),
                    this, [this](int) {
                        if (!syncing_)
                            onDatabaseCommitted();
                    });
            if (auto *le = bindings_.database->lineEdit()) {
                connect(le, &QLineEdit::editingFinished, this, [this] {
                    if (!syncing_)
                        onDatabaseCommitted();
                });
            }
        } else {
            connect(bindings_.database, QOverload<int>::of(&QComboBox::currentIndexChanged),
                    this, [this](int) {
                        if (!syncing_)
                            onDatabaseCommitted();
                    });
        }
    }
    if (bindings_.schema) {
        if (bindings_.schema->isEditable()) {
            connect(bindings_.schema, QOverload<int>::of(&QComboBox::activated),
                    this, [this](int) {
                        if (!syncing_)
                            onSchemaCommitted();
                    });
            if (auto *le = bindings_.schema->lineEdit()) {
                connect(le, &QLineEdit::editingFinished, this, [this] {
                    if (!syncing_)
                        onSchemaCommitted();
                });
            }
        } else {
            connect(bindings_.schema, QOverload<int>::of(&QComboBox::currentIndexChanged),
                    this, [this](int) {
                        if (!syncing_)
                            onSchemaCommitted();
                    });
        }
    }
    if (bindings_.multiSchema) {
        connect(bindings_.multiSchema, &MultiSelectComboBox::selectionChanged,
                this, [this](const QStringList &) {
                    if (!syncing_ && bindings_.onScopeChanged)
                        bindings_.onScopeChanged();
                });
    }

    connect(&ScopeCatalogService::instance(), &ScopeCatalogService::profileAuthenticated,
            this, [this](const QString &profileId) {
                if (needsCredentials_ && !profileId.isEmpty() && profileId == currentProfileId())
                    refresh(true, true);
            });

    if (bindings_.autoLoadOnInit) {
        QPointer<ScopeCascadeController> self(this);
        QTimer::singleShot(0, this, [self] {
            if (self)
                self->onConnectionChanged({}, {}, {}, true);
        });
    }
}

ScopeCascadeController::~ScopeCascadeController() {
    cancel();
}

void ScopeCascadeController::cancel() {
    ++seq_;
    if (activeCancel_)
        activeCancel_->store(true);
    activeCancel_.reset();
}

QString ScopeCascadeController::currentProfileId() const {
    return bindings_.connection ? bindings_.connection->currentData().toString() : QString{};
}

QString ScopeCascadeController::currentDatabase() const {
    return currentSpec_.hasDatabase ? comboValue(bindings_.database) : QString{};
}

QString ScopeCascadeController::currentSchema() const {
    return currentSpec_.hasSchema ? comboValue(bindings_.schema) : QString{};
}

QStringList ScopeCascadeController::currentSchemas() const {
    if (!currentSpec_.hasSchema)
        return {};
    if (bindings_.multiSchema)
        return bindings_.multiSchema->selectedValues();
    const QString s = comboValue(bindings_.schema);
    return s.isEmpty() ? QStringList{} : QStringList{s};
}

ScopeNamespaceSpec ScopeCascadeController::currentSpec() const {
    return currentSpec_;
}

void ScopeCascadeController::setLocked(bool locked) {
    locked_ = locked;
    const auto profOpt = bindings_.profileLookup ? bindings_.profileLookup(currentProfileId())
                                                 : std::optional<ConnectionProfile>{};
    applyFieldStates(profOpt);
}

void ScopeCascadeController::applyFieldStates(const std::optional<ConnectionProfile> &profOpt) {
    currentSpec_ = profOpt ? scopeNamespaceSpec(*profOpt) : ScopeNamespaceSpec{};
    const bool hasProf = profOpt.has_value();

    if (bindings_.databaseLabel) {
        bindings_.databaseLabel->setText(currentSpec_.databaseLabel.isEmpty()
                                             ? trText(QStringLiteral("数据库"))
                                             : trText(currentSpec_.databaseLabel));
        if (bindings_.hideUnsupportedFields)
            bindings_.databaseLabel->setVisible(hasProf && currentSpec_.hasDatabase);
    }
    if (bindings_.database) {
        if (bindings_.hideUnsupportedFields)
            bindings_.database->setVisible(hasProf && currentSpec_.hasDatabase);
        bindings_.database->setEnabled(!locked_ && hasProf && currentSpec_.hasDatabase);
        if (auto *le = bindings_.database->lineEdit()) {
            le->setPlaceholderText(currentSpec_.hasDatabase
                                       ? (bindings_.allDatabasesLabel.isEmpty()
                                              ? trText(currentSpec_.databaseLabel)
                                              : bindings_.allDatabasesLabel)
                                       : QStringLiteral("—"));
        }
    }
    if (bindings_.schemaLabel) {
        bindings_.schemaLabel->setText(currentSpec_.schemaLabel.isEmpty()
                                           ? QStringLiteral("Schema")
                                           : trText(currentSpec_.schemaLabel));
        if (bindings_.hideUnsupportedFields)
            bindings_.schemaLabel->setVisible(hasProf && currentSpec_.hasSchema);
    }
    if (bindings_.schema) {
        if (bindings_.hideUnsupportedFields)
            bindings_.schema->setVisible(hasProf && currentSpec_.hasSchema);
        bindings_.schema->setEnabled(!locked_ && hasProf && currentSpec_.hasSchema);
        if (auto *le = bindings_.schema->lineEdit()) {
            le->setPlaceholderText(currentSpec_.hasSchema
                                       ? (bindings_.allSchemasLabel.isEmpty()
                                              ? trText(currentSpec_.schemaLabel)
                                              : bindings_.allSchemasLabel)
                                       : QStringLiteral("—"));
        }
    }
    if (bindings_.multiSchema) {
        if (bindings_.hideUnsupportedFields)
            bindings_.multiSchema->setVisible(hasProf && currentSpec_.hasSchema);
        bindings_.multiSchema->setEnabled(!locked_ && hasProf && currentSpec_.hasSchema);
    }
    if (bindings_.table)
        bindings_.table->setEnabled(!locked_ && hasProf && bindings_.table->count() > 0);
}

void ScopeCascadeController::updateComboChoices(QComboBox *combo,
                                                const QStringList &items,
                                                const QString &allLabel,
                                                const QString &selectedValue) {
    if (!combo)
        return;
    syncing_ = true;
    if (combo->isEditable()) {
        setEditableComboPreservingCursor(combo, items, selectedValue, true);
    } else {
        const QSignalBlocker blocker(combo);
        combo->clear();
        if (!allLabel.isEmpty())
            combo->addItem(allLabel, QString{});
        for (int i = 0; i < int(items.size()); ++i)
            combo->addItem(items.at(i), items.at(i));
        if (!selectedValue.isEmpty() && combo->findData(selectedValue) < 0)
            combo->addItem(selectedValue, selectedValue);
        const int idx = selectedValue.isEmpty() ? 0 : combo->findData(selectedValue);
        combo->setCurrentIndex(idx >= 0 ? idx : 0);
    }
    syncing_ = false;
}

void ScopeCascadeController::emitState(const ScopeCascadeState &state) {
    needsCredentials_ = state.needsCredentials;
    if (bindings_.onStateChanged)
        bindings_.onStateChanged(state);
}

void ScopeCascadeController::onConnectionChanged(const QString &preferredDb,
                                                 const QString &preferredSchema,
                                                 const QString &preferredTable,
                                                 bool preserveCurrent) {
    cancel();
    needsCredentials_ = false;
    const QString profId = currentProfileId();
    const auto profOpt = bindings_.profileLookup ? bindings_.profileLookup(profId)
                                                 : std::optional<ConnectionProfile>{};
    applyFieldStates(profOpt);
    if (!profOpt) {
        updateComboChoices(bindings_.database, {}, bindings_.allDatabasesLabel, {});
        updateComboChoices(bindings_.schema, {}, bindings_.allSchemasLabel, {});
        if (bindings_.multiSchema)
            bindings_.multiSchema->setOptions({}, false);
        emitState(ScopeCascadeState{});
        if (bindings_.onScopeChanged)
            bindings_.onScopeChanged();
        return;
    }

    const QVector<CatalogNode> navFallback =
        bindings_.cachedNamespaces ? bindings_.cachedNamespaces(profOpt->id) : QVector<CatalogNode>{};
    const bool allowEmptyDb = !bindings_.allDatabasesLabel.isEmpty();
    const bool allowEmptySchema = !bindings_.allSchemasLabel.isEmpty();

    QString targetDb = preserveCurrent ? comboValue(bindings_.database) : preferredDb;
    if (targetDb.isEmpty() && !preserveCurrent && !allowEmptyDb)
        targetDb = profOpt->database.trimmed();
    QString targetSchema = preserveCurrent ? comboValue(bindings_.schema) : preferredSchema;

    if (currentSpec_.hasDatabase) {
        const QStringList cachedDbs =
            ScopeCatalogService::instance().cachedDatabases(profOpt->id, navFallback);
        const QString pickedDb = pickPreferred(cachedDbs, targetDb, profOpt->database.trimmed(), allowEmptyDb);
        updateComboChoices(bindings_.database, cachedDbs, bindings_.allDatabasesLabel, pickedDb);
        targetDb = pickedDb;
    } else {
        updateComboChoices(bindings_.database, {}, bindings_.allDatabasesLabel, {});
        targetDb.clear();
    }

    if (currentSpec_.hasSchema) {
        const QStringList cachedSchemas =
            ScopeCatalogService::instance().cachedSchemas(profOpt->id,
                                                            currentSpec_.schemaAtRoot ? QString{} : targetDb,
                                                            navFallback);
        if (bindings_.multiSchema) {
            syncing_ = true;
            bindings_.multiSchema->setOptions(cachedSchemas, preserveCurrent);
            syncing_ = false;
        } else {
            const QString pickedSchema = pickPreferred(cachedSchemas, targetSchema,
                                                       currentSpec_.defaultSchema, allowEmptySchema);
            updateComboChoices(bindings_.schema, cachedSchemas, bindings_.allSchemasLabel, pickedSchema);
            targetSchema = pickedSchema;
        }
    } else {
        updateComboChoices(bindings_.schema, {}, bindings_.allSchemasLabel, {});
        if (bindings_.multiSchema) {
            syncing_ = true;
            bindings_.multiSchema->setOptions({}, false);
            syncing_ = false;
        }
        targetSchema.clear();
    }

    if (bindings_.onScopeChanged)
        bindings_.onScopeChanged();

    if (currentSpec_.hasDatabase) {
        fetchDatabasesStage(*profOpt, true, preserveCurrent, targetDb, targetSchema, preferredTable);
    } else if (currentSpec_.hasSchema) {
        fetchSchemasStage(*profOpt, {}, true, preserveCurrent, targetSchema, preferredTable);
    } else if (bindings_.autoLoadTables) {
        fetchTablesStage(*profOpt, {}, {}, true, preferredTable);
    }
}

void ScopeCascadeController::onDatabaseCommitted() {
    const auto profOpt = bindings_.profileLookup ? bindings_.profileLookup(currentProfileId())
                                                 : std::optional<ConnectionProfile>{};
    if (!profOpt)
        return;
    const QString dbName = currentDatabase();
    if (currentSpec_.hasSchema) {
        const QVector<CatalogNode> navFallback =
            bindings_.cachedNamespaces ? bindings_.cachedNamespaces(profOpt->id) : QVector<CatalogNode>{};
        const QStringList cachedSchemas =
            ScopeCatalogService::instance().cachedSchemas(profOpt->id, dbName, navFallback);
        if (!cachedSchemas.isEmpty()) {
            if (bindings_.multiSchema) {
                syncing_ = true;
                bindings_.multiSchema->setOptions(cachedSchemas, true);
                syncing_ = false;
            } else {
                updateComboChoices(bindings_.schema, cachedSchemas, bindings_.allSchemasLabel,
                                   comboValue(bindings_.schema));
            }
        }
    }
    if (bindings_.onScopeChanged)
        bindings_.onScopeChanged();

    cancel();
    if (currentSpec_.hasSchema && !dbName.isEmpty()) {
        fetchSchemasStage(*profOpt, dbName, true, true, currentSchema(), {});
    } else if (bindings_.autoLoadTables && (!currentSpec_.hasDatabase || !dbName.isEmpty())) {
        fetchTablesStage(*profOpt, dbName, currentSchema(), true, {});
    }
}

void ScopeCascadeController::onSchemaCommitted() {
    if (bindings_.onScopeChanged)
        bindings_.onScopeChanged();
    if (!bindings_.autoLoadTables)
        return;
    const auto profOpt = bindings_.profileLookup ? bindings_.profileLookup(currentProfileId())
                                                 : std::optional<ConnectionProfile>{};
    if (!profOpt)
        return;
    cancel();
    fetchTablesStage(*profOpt, currentDatabase(), currentSchema(), true, {});
}

void ScopeCascadeController::refresh(bool silent, bool preserveSelection) {
    const auto profOpt = bindings_.profileLookup ? bindings_.profileLookup(currentProfileId())
                                                 : std::optional<ConnectionProfile>{};
    if (!profOpt)
        return;
    cancel();
    if (currentSpec_.hasDatabase) {
        fetchDatabasesStage(*profOpt, silent, preserveSelection,
                            currentDatabase(), currentSchema(), {});
    } else if (currentSpec_.hasSchema) {
        fetchSchemasStage(*profOpt, {}, silent, preserveSelection, currentSchema(), {});
    } else if (bindings_.autoLoadTables) {
        fetchTablesStage(*profOpt, {}, {}, silent, {});
    }
}

void ScopeCascadeController::fetchDatabasesStage(const ConnectionProfile &profile,
                                                 bool silent,
                                                 bool preserveSelection,
                                                 const QString &preferredDb,
                                                 const QString &preferredSchema,
                                                 const QString &preferredTable) {
    const quint64 mySeq = ++seq_;
    const auto cancelToken = activeCancel_ = cancellation();
    const QString profId = profile.id;
    const bool allowEmptyDb = !bindings_.allDatabasesLabel.isEmpty();

    ScopeCascadeState loadingState;
    loadingState.loading = true;
    loadingState.stageLabel = trText(QStringLiteral("正在读取数据库列表"));
    emitState(loadingState);

    QPointer<ScopeCascadeController> self(this);
    ScopeCatalogService::instance().fetchDatabases(
        profile, silent, this,
        [self, mySeq, profId, profile, silent, preserveSelection, preferredDb, preferredSchema, preferredTable, allowEmptyDb](const ScopeListResult &res) {
            if (!self || mySeq != self->seq_ || self->currentProfileId() != profId)
                return;
            if (res.cancelled)
                return;
            if (res.needsCredentials) {
                ScopeCascadeState st;
                st.needsCredentials = true;
                st.stageLabel = trText(QStringLiteral("连接需要验证后自动读取范围"));
                self->emitState(st);
                return;
            }
            if (!res.error.isEmpty()) {
                ScopeCascadeState st;
                st.error = res.error;
                self->emitState(st);
                return;
            }
            const QString curDb = preserveSelection ? self->currentDatabase() : preferredDb;
            const QString pickedDb = pickPreferred(res.items, curDb, profile.database.trimmed(), allowEmptyDb);
            self->updateComboChoices(self->bindings_.database, res.items,
                                     self->bindings_.allDatabasesLabel, pickedDb);
            if (self->currentSpec_.hasSchema && !pickedDb.isEmpty()) {
                self->fetchSchemasStage(profile, pickedDb, silent, preserveSelection,
                                        preferredSchema, preferredTable);
                return;
            }
            if (self->bindings_.autoLoadTables && !pickedDb.isEmpty()) {
                self->fetchTablesStage(profile, pickedDb, {}, silent, preferredTable);
                return;
            }
            self->emitState(ScopeCascadeState{});
            if (self->bindings_.onScopeChanged)
                self->bindings_.onScopeChanged();
        },
        cancelToken);
}

void ScopeCascadeController::fetchSchemasStage(const ConnectionProfile &profile,
                                               const QString &dbName,
                                               bool silent,
                                               bool preserveSelection,
                                               const QString &preferredSchema,
                                               const QString &preferredTable) {
    const quint64 mySeq = ++seq_;
    const auto cancelToken = activeCancel_ = cancellation();
    const QString profId = profile.id;
    const bool allowEmptySchema = !bindings_.allSchemasLabel.isEmpty();

    ScopeCascadeState loadingState;
    loadingState.loading = true;
    loadingState.stageLabel = trText(QStringLiteral("正在读取 Schema 列表"));
    emitState(loadingState);

    QPointer<ScopeCascadeController> self(this);
    ScopeCatalogService::instance().fetchSchemas(
        profile, dbName, silent, this,
        [self, mySeq, profId, profile, dbName, silent, preserveSelection, preferredSchema, preferredTable, allowEmptySchema](const ScopeListResult &res) {
            if (!self || mySeq != self->seq_ || self->currentProfileId() != profId)
                return;
            if (res.cancelled)
                return;
            if (res.needsCredentials) {
                ScopeCascadeState st;
                st.needsCredentials = true;
                st.stageLabel = trText(QStringLiteral("连接需要验证后自动读取范围"));
                self->emitState(st);
                return;
            }
            if (!res.error.isEmpty()) {
                ScopeCascadeState st;
                st.error = res.error;
                self->emitState(st);
                return;
            }
            QString pickedSchema = preserveSelection ? self->currentSchema() : preferredSchema;
            if (self->bindings_.multiSchema) {
                self->syncing_ = true;
                self->bindings_.multiSchema->setOptions(res.items, preserveSelection);
                self->syncing_ = false;
            } else {
                pickedSchema = pickPreferred(res.items, pickedSchema,
                                             self->currentSpec_.defaultSchema, allowEmptySchema);
                self->updateComboChoices(self->bindings_.schema, res.items,
                                         self->bindings_.allSchemasLabel, pickedSchema);
            }
            if (self->bindings_.autoLoadTables && (!self->currentSpec_.hasSchema || !pickedSchema.isEmpty())) {
                self->fetchTablesStage(profile, dbName, pickedSchema, silent, preferredTable);
                return;
            }
            self->emitState(ScopeCascadeState{});
            if (self->bindings_.onScopeChanged)
                self->bindings_.onScopeChanged();
        },
        cancelToken);
}

void ScopeCascadeController::fetchTablesStage(const ConnectionProfile &profile,
                                              const QString &dbName,
                                              const QString &schemaName,
                                              bool silent,
                                              const QString &preferredTable) {
    const quint64 mySeq = ++seq_;
    const auto cancelToken = activeCancel_ = cancellation();
    const QString profId = profile.id;

    ScopeCascadeState loadingState;
    loadingState.loading = true;
    loadingState.stageLabel = trText(QStringLiteral("正在读取表列表"));
    emitState(loadingState);

    QPointer<ScopeCascadeController> self(this);
    ScopeCatalogService::instance().fetchTables(
        profile, dbName, schemaName, silent, this,
        [self, mySeq, profId, preferredTable](const ScopeTableResult &res) {
            if (!self || mySeq != self->seq_ || self->currentProfileId() != profId)
                return;
            if (res.cancelled)
                return;
            if (res.needsCredentials) {
                ScopeCascadeState st;
                st.needsCredentials = true;
                st.stageLabel = trText(QStringLiteral("连接需要验证后自动读取表"));
                self->emitState(st);
                return;
            }
            if (!res.error.isEmpty()) {
                ScopeCascadeState st;
                st.error = res.error;
                self->emitState(st);
                return;
            }
            if (self->bindings_.table) {
                const QString keep = preferredTable.isEmpty() ? self->bindings_.table->currentText().trimmed() : preferredTable;
                QStringList names;
                for (int i = 0; i < int(res.tables.size()); ++i) {
                    const QString name = res.tables.at(i).object.trimmed().isEmpty()
                        ? res.tables.at(i).name.trimmed()
                        : res.tables.at(i).object.trimmed();
                    if (!name.isEmpty() && !names.contains(name))
                        names.append(name);
                }
                self->updateComboChoices(self->bindings_.table, names, {}, keep);
                self->bindings_.table->setEnabled(!self->locked_ && !names.isEmpty());
            }
            self->emitState(ScopeCascadeState{});
            if (self->bindings_.onTablesLoaded)
                self->bindings_.onTablesLoaded(res.tables);
            if (self->bindings_.onScopeChanged)
                self->bindings_.onScopeChanged();
        },
        cancelToken);
}

} // namespace quesail::ui
