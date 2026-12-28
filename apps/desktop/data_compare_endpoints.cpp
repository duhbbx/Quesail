// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "data_compare_pane.hpp"
#include "background_job.hpp"
#include "components.hpp"
#include "quesail/catalog.hpp"
#include "quesail/credentials.hpp"
#include "quesail/database.hpp"
#include "quesail/database_scope.hpp"
#include "quesail/i18n.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/secret_store.hpp"
#include "quesail/sql/compiler/worker_stack.hpp"

#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QSignalBlocker>
#include <QStringListModel>
#include <QThread>
#include <algorithm>
#include <memory>

namespace {

using K = quesail::DatabaseKind;

struct DataCompareNamespaceSupport {
    bool hasDatabase = false;
    bool hasSchema = false;
};

DataCompareNamespaceSupport namespaceSupportFor(const quesail::ConnectionProfile &profile) {
    const K kind = profile.driver;
    if (quesail::isFileDatabase(kind) && kind != K::DuckDb)
        return {false, true};
    if (kind == K::DuckDb || kind == K::YashanDb || kind == K::MogDb ||
        kind == K::Oracle || kind == K::OceanBaseOracle || kind == K::Dameng) {
        return {false, true};
    }
    if (quesail::isMySqlFamily(kind) || quesail::isAnalyticalMySql(kind) ||
        kind == K::GreatSql || kind == K::GoldenDb || kind == K::TdSql ||
        kind == K::PolarDbMySql || kind == K::PolarDbX || kind == K::Impala) {
        return {true, false};
    }
    if (quesail::usesNativePostgres(kind) || quesail::usesPostgresDatabaseCatalogJdbc(kind) ||
        quesail::usesGaussCatalog(kind) || kind == K::SQLServer || kind == K::Db2 ||
        kind == K::Snowflake || kind == K::DatabricksSql || quesail::isTrinoFamily(kind) ||
        quesail::isInterSystems(kind) || quesail::usesSparkObjectDialect(kind) ||
        kind == K::CockroachDb || kind == K::YugabyteDb || kind == K::TimescaleDb) {
        return {true, !profile.http.enabled};
    }
    return {!quesail::usesSchemaAtConnection(kind), quesail::usesSchemaAtConnection(kind)};
}

QStringList extractDatabaseChoices(const QVector<quesail::CatalogNode> &nodes) {
    QStringList out;
    for (const auto &n : nodes) {
        const bool isDb = (n.kind == QLatin1String("database") ||
                           n.kind == QLatin1String("redisDatabase") ||
                           n.kind == QLatin1String("vectorDatabase") ||
                           n.kind == QLatin1String("nacosNamespace"));
        const QString val = n.database.trimmed();
        if (isDb && !val.isEmpty() && !out.contains(val))
            out.append(val);
    }
    std::sort(out.begin(), out.end(), [](const QString &a, const QString &b) {
        return a.compare(b, Qt::CaseInsensitive) < 0;
    });
    return out;
}

QStringList extractSchemaChoices(const QVector<quesail::CatalogNode> &nodes, const QString &databaseFilter) {
    QStringList out;
    const QString dbTrim = databaseFilter.trimmed();
    for (const auto &n : nodes) {
        if (n.kind != QLatin1String("schema"))
            continue;
        if (!dbTrim.isEmpty() && !n.database.isEmpty() && n.database != dbTrim)
            continue;
        const QString val = n.schema.trimmed().isEmpty() ? n.name.trimmed() : n.schema.trimmed();
        if (!val.isEmpty() && !out.contains(val))
            out.append(val);
    }
    std::sort(out.begin(), out.end(), [](const QString &a, const QString &b) {
        return a.compare(b, Qt::CaseInsensitive) < 0;
    });
    return out;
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
    if (quesail::isFileDatabase(profile.driver))
        return false;
    quesail::useSessionCredentialsOnly(profile);
    if (quesail::hasRememberedSecrets(profile) && !profile.secretsLoaded)
        quesail::loadConnectionSecrets(profile);
    const bool missingDb = profile.password.isEmpty() &&
                           profile.credentialSource != quesail::CredentialSource::Passwordless &&
                           !quesail::usesExternalDatabaseAuth(profile);
    const bool missingSsh = profile.ssh.enabled && profile.ssh.password.isEmpty() &&
                            (profile.ssh.authentication == quesail::SshAuthentication::Password ||
                             profile.ssh.authentication == quesail::SshAuthentication::PasswordAndKey);
    const bool missingHttp = profile.http.enabled && profile.http.authentication &&
                             profile.http.password.isEmpty();
    const bool missingKeystore = profile.driver == K::Dameng && profile.tls &&
                                 profile.ssl.damengKeystorePassword.isEmpty();
    return missingDb || missingSsh || missingHttp || missingKeystore ||
           profile.credentialSource == quesail::CredentialSource::LocalDocker;
}

QString tableDisplayName(const quesail::CatalogNode &node, const quesail::CatalogNode &scope) {
    if (!node.schema.isEmpty() && scope.kind != QLatin1String("schema") &&
        node.schema != QLatin1String("main")) {
        return node.schema + QLatin1Char('.') + node.object;
    }
    return node.object;
}

} // namespace

void DataComparePane::populateConnections() {
    const QString prevSrc = currentProfileId(Side::Source);
    const QString prevDst = currentProfileId(Side::Target);

    {
        const QSignalBlocker blockSrc(sourceConnection_);
        const QSignalBlocker blockDst(targetConnection_);
        sourceConnection_->clear();
        targetConnection_->clear();
        sourceConnection_->addItem(QStringLiteral("选择源连接"));
        targetConnection_->addItem(QStringLiteral("选择目标连接"));

        if (profiles_) {
            for (const auto &profile : *profiles_) {
                if (quesail::isNonDatabaseConnection(profile.driver) || quesail::isCommandDatabase(profile.driver))
                    continue;
                const QIcon icon = quesail::ui::connectionListIcon(profile.driver);
                const QString label = profile.name.isEmpty() ? profile.database : profile.name;
                sourceConnection_->addItem(icon, label, profile.id);
                targetConnection_->addItem(icon, label, profile.id);
            }
        }

        if (!prevSrc.isEmpty()) {
            const int idx = sourceConnection_->findData(prevSrc);
            if (idx >= 0)
                sourceConnection_->setCurrentIndex(idx);
        }
        if (!prevDst.isEmpty()) {
            const int idx = targetConnection_->findData(prevDst);
            if (idx >= 0)
                targetConnection_->setCurrentIndex(idx);
        }
    }

    updateEndpointFieldStates(Side::Source);
    updateEndpointFieldStates(Side::Target);
    updateActionStates();
}

void DataComparePane::setSourceSelection(const QString &profileId,
                                         const QString &database,
                                         const QString &schema) {
    const int idx = sourceConnection_->findData(profileId);
    if (idx >= 0)
        sourceConnection_->setCurrentIndex(idx);
    const auto profOpt = findProfile(profileId);
    const DataCompareNamespaceSupport sup = profOpt ? namespaceSupportFor(*profOpt) : DataCompareNamespaceSupport{true, true};
    if (sup.hasDatabase && !sup.hasSchema && database.isEmpty() && !schema.isEmpty()) {
        setEditableSelectTextOnly(sourceDb_, schema);
    } else {
        if (!database.isEmpty())
            setEditableSelectTextOnly(sourceDb_, database);
        if (!schema.isEmpty())
            setEditableSelectTextOnly(sourceSchema_, schema);
    }
    updateEndpointFieldStates(Side::Source);
    updateActionStates();
}

void DataComparePane::setTargetSelection(const QString &profileId,
                                         const QString &database,
                                         const QString &schema) {
    const int idx = targetConnection_->findData(profileId);
    if (idx >= 0)
        targetConnection_->setCurrentIndex(idx);
    const auto profOpt = findProfile(profileId);
    const DataCompareNamespaceSupport sup = profOpt ? namespaceSupportFor(*profOpt) : DataCompareNamespaceSupport{true, true};
    if (sup.hasDatabase && !sup.hasSchema && database.isEmpty() && !schema.isEmpty()) {
        setEditableSelectTextOnly(targetDb_, schema);
    } else {
        if (!database.isEmpty())
            setEditableSelectTextOnly(targetDb_, database);
        if (!schema.isEmpty())
            setEditableSelectTextOnly(targetSchema_, schema);
    }
    updateEndpointFieldStates(Side::Target);
    updateActionStates();
}

std::optional<quesail::ConnectionProfile> DataComparePane::findProfile(const QString &profileId) const {
    if (!profiles_ || profileId.isEmpty())
        return std::nullopt;
    for (const auto &p : *profiles_) {
        if (p.id == profileId)
            return p;
    }
    return std::nullopt;
}

QString DataComparePane::currentProfileId(Side side) const {
    auto *combo = (side == Side::Source) ? sourceConnection_ : targetConnection_;
    return combo ? combo->currentData().toString() : QString{};
}

QString DataComparePane::currentDatabase(Side side) const {
    auto *combo = (side == Side::Source) ? sourceDb_ : targetDb_;
    return combo ? combo->currentText().trimmed() : QString{};
}

QString DataComparePane::currentSchema(Side side) const {
    auto *combo = (side == Side::Source) ? sourceSchema_ : targetSchema_;
    return combo ? combo->currentText().trimmed() : QString{};
}

quesail::CatalogNode DataComparePane::currentScopeNode(Side side) const {
    const auto profOpt = findProfile(currentProfileId(side));
    const QString dbText = currentDatabase(side);
    const QString schemaText = currentSchema(side);

    quesail::CatalogNode node;
    if (!profOpt) {
        node.database = dbText;
        node.schema = schemaText;
        node.kind = schemaText.isEmpty() ? QStringLiteral("database") : QStringLiteral("schema");
        node.name = schemaText.isEmpty() ? dbText : schemaText;
        return node;
    }
    const DataCompareNamespaceSupport sup = namespaceSupportFor(*profOpt);
    node.database = sup.hasDatabase ? (dbText.isEmpty() ? profOpt->database.trimmed() : dbText)
                                    : profOpt->database.trimmed();
    if (sup.hasSchema && !schemaText.isEmpty()) {
        node.kind = QStringLiteral("schema");
        node.schema = schemaText;
        node.name = schemaText;
    } else if (sup.hasDatabase) {
        node.kind = QStringLiteral("database");
        node.name = node.database;
    } else {
        node.kind = QStringLiteral("schema");
        node.schema = (profOpt->driver == K::SQLite) ? QStringLiteral("main") : schemaText;
        node.name = node.schema;
    }
    return node;
}

quesail::ConnectionProfile DataComparePane::scopedProfileForSide(Side side,
                                                                 const quesail::ConnectionProfile &base) const {
    quesail::ConnectionProfile scoped = base;
    const DataCompareNamespaceSupport sup = namespaceSupportFor(base);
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

quesail::CatalogNode DataComparePane::currentTableNode(Side side) const {
    auto *combo = (side == Side::Source) ? sourceTable_ : targetTable_;
    if (!combo)
        return {};
    const QVariant data = combo->currentData();
    return data.canConvert<quesail::CatalogNode>() ? data.value<quesail::CatalogNode>() : quesail::CatalogNode{};
}

std::optional<quesail::ConnectionProfile> DataComparePane::resolveProfile(Side side, const QString &profileId) {
    if (profileId.isEmpty())
        return std::nullopt;
    auto &cached = (side == Side::Source) ? sourceAuthProfile_ : targetAuthProfile_;
    if (cached && cached->id == profileId)
        return cached;
    if (authenticate_) {
        auto auth = authenticate_(profileId);
        if (auth) {
            cached = *auth;
            return cached;
        }
        return std::nullopt;
    }
    if (auto p = findProfile(profileId)) {
        cached = *p;
        return cached;
    }
    return std::nullopt;
}

void DataComparePane::updateEndpointFieldStates(Side side) {
    const bool locked = busy_;
    const auto profOpt = findProfile(currentProfileId(side));
    auto *dbSel = (side == Side::Source) ? sourceDb_ : targetDb_;
    auto *schemaSel = (side == Side::Source) ? sourceSchema_ : targetSchema_;
    auto *refreshBtn = (side == Side::Source) ? sourceRefreshNs_ : targetRefreshNs_;
    auto *tableSel = (side == Side::Source) ? sourceTable_ : targetTable_;
    if (!dbSel || !schemaSel)
        return;

    const DataCompareNamespaceSupport sup = profOpt ? namespaceSupportFor(*profOpt) : DataCompareNamespaceSupport{false, false};
    dbSel->setEnabled(!locked && sup.hasDatabase);
    schemaSel->setEnabled(!locked && sup.hasSchema);
    if (refreshBtn)
        refreshBtn->setEnabled(!locked && profOpt.has_value());
    if (tableSel) {
        const bool single = (mode_ == CompareMode::SingleTable);
        tableSel->setVisible(single);
        tableSel->setEnabled(!locked && single && tableSel->count() > 0);
    }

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

void DataComparePane::onConnectionChanged(Side side) {
    auto &loadCancel = (side == Side::Source) ? sourceLoadCancel_ : targetLoadCancel_;
    auto &nsCancel = (side == Side::Source) ? sourceNsCancel_ : targetNsCancel_;
    auto &nsSeq = (side == Side::Source) ? sourceNsSeq_ : targetNsSeq_;
    auto &authProfile = (side == Side::Source) ? sourceAuthProfile_ : targetAuthProfile_;
    auto *dbSel = (side == Side::Source) ? sourceDb_ : targetDb_;
    auto *schemaSel = (side == Side::Source) ? sourceSchema_ : targetSchema_;
    auto *tableSel = (side == Side::Source) ? sourceTable_ : targetTable_;
    QString &lastAutoDb = (side == Side::Source) ? lastAutoSourceDb_ : lastAutoTargetDb_;
    QString &lastAutoSchema = (side == Side::Source) ? lastAutoSourceSchema_ : lastAutoTargetSchema_;

    if (loadCancel)
        loadCancel->store(true);
    if (nsCancel)
        nsCancel->store(true);
    nsCancel.reset();
    ++nsSeq;
    authProfile.reset();

    {
        const QSignalBlocker blockTable(tableSel);
        tableSel->clear();
    }

    const QString id = currentProfileId(side);
    const auto profileOpt = findProfile(id);
    if (!profileOpt) {
        setEditableSelectItems(dbSel, {}, {}, true);
        setEditableSelectItems(schemaSel, {}, {}, true);
        lastAutoDb.clear();
        lastAutoSchema.clear();
        updateEndpointFieldStates(side);
        updateActionStates();
        return;
    }

    const DataCompareNamespaceSupport sup = namespaceSupportFor(*profileOpt);
    const QString suggestedDb = sup.hasDatabase ? profileOpt->database.trimmed() : QString{};
    const QString suggestedSchema = sup.hasSchema
                                        ? ((profileOpt->driver == K::SQLite) ? QStringLiteral("main") : QString{})
                                        : QString{};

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

    if (mode_ == CompareMode::SingleTable) {
        quesail::ConnectionProfile work = *profileOpt;
        if (!missingSilentCredentials(work))
            loadTablesForSide(side, scopedProfileForSide(side, work), currentScopeNode(side));
    }
}

void DataComparePane::onEndpointDatabaseCommitted(Side side) {
    const auto profileOpt = findProfile(currentProfileId(side));
    if (!profileOpt)
        return;
    const DataCompareNamespaceSupport sup = namespaceSupportFor(*profileOpt);
    if (sup.hasDatabase && sup.hasSchema && namespacesProvider_) {
        const auto cached = namespacesProvider_(profileOpt->id);
        const QStringList schemas = extractSchemaChoices(cached, currentDatabase(side));
        if (!schemas.isEmpty())
            setEditableSelectItems((side == Side::Source) ? sourceSchema_ : targetSchema_,
                                   schemas, currentSchema(side), true);
    }
    refreshEndpointNamespaces(side, false);
    if (mode_ == CompareMode::SingleTable) {
        quesail::ConnectionProfile work = *profileOpt;
        if (auto &cachedAuth = (side == Side::Source) ? sourceAuthProfile_ : targetAuthProfile_)
            work = *cachedAuth;
        else if (missingSilentCredentials(work))
            return;
        loadTablesForSide(side, scopedProfileForSide(side, work), currentScopeNode(side));
    }
    updateActionStates();
}

void DataComparePane::onEndpointSchemaChanged(Side side) {
    if (mode_ != CompareMode::SingleTable) {
        updateActionStates();
        return;
    }
    const auto profileOpt = findProfile(currentProfileId(side));
    if (!profileOpt)
        return;
    quesail::ConnectionProfile work = *profileOpt;
    if (auto &cachedAuth = (side == Side::Source) ? sourceAuthProfile_ : targetAuthProfile_)
        work = *cachedAuth;
    else if (missingSilentCredentials(work))
        return;
    loadTablesForSide(side, scopedProfileForSide(side, work), currentScopeNode(side));
    updateActionStates();
}

void DataComparePane::refreshEndpointNamespaces(Side side, bool allowPrompt) {
    const QString profId = currentProfileId(side);
    const auto profOpt = findProfile(profId);
    if (!profOpt)
        return;
    const DataCompareNamespaceSupport sup = namespaceSupportFor(*profOpt);

    quesail::ConnectionProfile workProfile = *profOpt;
    if (allowPrompt) {
        auto auth = resolveProfile(side, profId);
        if (!auth)
            return;
        workProfile = *auth;
    } else if (auto &cachedAuth = (side == Side::Source) ? sourceAuthProfile_ : targetAuthProfile_) {
        workProfile = *cachedAuth;
    } else if (missingSilentCredentials(workProfile)) {
        return;
    }

    auto &activeCancel = (side == Side::Source) ? sourceNsCancel_ : targetNsCancel_;
    auto &seq = (side == Side::Source) ? sourceNsSeq_ : targetNsSeq_;
    if (activeCancel)
        activeCancel->store(true);
    const auto cancel = activeCancel = quesail::cancellation();
    const quint64 mySeq = ++seq;
    const QString selectedDb = currentDatabase(side);
    const bool loadTablesAfter = allowPrompt && mode_ == CompareMode::SingleTable;

    struct NsOutcome {
        QStringList databases;
        QStringList schemas;
        bool hasDbResult = false;
        bool hasSchemaResult = false;
    };
    auto outcome = std::make_shared<NsOutcome>();
    QPointer<DataComparePane> guard(this);

    auto *thread = quesail::ui::createGuardedThread(
        "data_compare_ns",
        [workProfile, sup, selectedDb, cancel, outcome]() mutable {
            if (!sup.hasDatabase && !sup.hasSchema)
                return;
            workProfile.advanced.initialSql.clear();
            if (quesail::isFileDatabase(workProfile.driver))
                workProfile.readOnly = true;
            auto db = quesail::connectDatabase(workProfile);
            if (!db || cancel->load())
                return;

            quesail::CatalogNode root;
            root.database = workProfile.database;
            const auto rootCat = quesail::loadCatalog(*db, workProfile, root, cancel);
            if (cancel->load() || !rootCat.error.isEmpty())
                return;

            if (sup.hasDatabase) {
                outcome->databases = extractDatabaseChoices(rootCat.nodes);
                outcome->hasDbResult = true;
            }
            if (sup.hasSchema && !cancel->load()) {
                quesail::CatalogResult schemaCat = rootCat;
                if (sup.hasDatabase) {
                    const QString targetDb = selectedDb.isEmpty() ? workProfile.database : selectedDb;
                    if (!targetDb.isEmpty()) {
                        quesail::CatalogNode dbNode;
                        dbNode.kind = QStringLiteral("database");
                        dbNode.database = targetDb;
                        dbNode.name = targetDb;
                        if (workProfile.database != targetDb) {
                            workProfile = quesail::scopeDatabase(std::move(workProfile), dbNode);
                            db = quesail::connectDatabase(workProfile);
                            if (!db || cancel->load())
                                return;
                        }
                        schemaCat = quesail::loadCatalog(*db, workProfile, dbNode, cancel);
                    }
                }
                if (!cancel->load() && schemaCat.error.isEmpty()) {
                    outcome->schemas = extractSchemaChoices(schemaCat.nodes, selectedDb);
                    outcome->hasSchemaResult = true;
                }
            }
        });

    connect(thread, &QThread::finished, this,
            [guard, side, profId, mySeq, cancel, outcome, loadTablesAfter, workProfile] {
                if (!guard)
                    return;
                auto &curSeq = (side == Side::Source) ? guard->sourceNsSeq_ : guard->targetNsSeq_;
                auto &curCancel = (side == Side::Source) ? guard->sourceNsCancel_ : guard->targetNsCancel_;
                if (curSeq == mySeq)
                    curCancel.reset();
                if (cancel->load() || curSeq != mySeq || guard->currentProfileId(side) != profId)
                    return;
                if (outcome->hasDbResult) {
                    setEditableSelectItems((side == Side::Source) ? guard->sourceDb_ : guard->targetDb_,
                                           outcome->databases, guard->currentDatabase(side), true);
                }
                if (outcome->hasSchemaResult) {
                    setEditableSelectItems((side == Side::Source) ? guard->sourceSchema_ : guard->targetSchema_,
                                           outcome->schemas, guard->currentSchema(side), true);
                }
                if (loadTablesAfter) {
                    guard->loadTablesForSide(side, guard->scopedProfileForSide(side, workProfile),
                                             guard->currentScopeNode(side));
                }
            });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->setStackSize(quesail::sql::compiler::workerStackBytes);
    thread->start();
}

void DataComparePane::loadTablesForSide(Side side, const quesail::ConnectionProfile &profile,
                                        const quesail::CatalogNode &scopeNode) {
    auto &gen = (side == Side::Source) ? sourceTableGen_ : targetTableGen_;
    const quint64 requestGen = ++gen;

    auto &loadCancel = (side == Side::Source) ? sourceLoadCancel_ : targetLoadCancel_;
    if (loadCancel)
        loadCancel->store(true);
    loadCancel = quesail::cancellation();
    const auto cancel = loadCancel;

    auto *tableCombo = (side == Side::Source) ? sourceTable_ : targetTable_;
    const QString prevObj = currentTableNode(side).object;
    tableCombo->clear();
    tableCombo->addItem(QStringLiteral("正在加载表"));
    tableCombo->setEnabled(false);

    struct TablesResult {
        QVector<quesail::CatalogNode> tables;
        QString error;
        bool cancelled = false;
    };
    auto result = std::make_shared<TablesResult>();
    QPointer<DataComparePane> guard(this);

    auto *thread = quesail::ui::createGuardedThread(
        "data_compare_tables",
        [profile, scopeNode, cancel, result] {
            const auto scoped = quesail::scopeDatabase(profile, scopeNode);
            auto db = quesail::connectDatabase(scoped);
            result->tables = quesail::collectScopeTables(*db, scoped, scopeNode, cancel);
            if (cancel->load())
                result->cancelled = true;
        },
        [result](const QString &err) { result->error = err; });

    connect(thread, &QThread::finished, this, [guard, side, requestGen, scopeNode, prevObj, result] {
        if (!guard)
            return;
        const quint64 currentGen = (side == Side::Source) ? guard->sourceTableGen_ : guard->targetTableGen_;
        if (requestGen != currentGen)
            return;

        auto *tableCombo = (side == Side::Source) ? guard->sourceTable_ : guard->targetTable_;
        {
            const QSignalBlocker blocker(tableCombo);
            tableCombo->clear();
            if (result->cancelled) {
                guard->updateEndpointFieldStates(side);
                return;
            }
            if (!result->error.isEmpty()) {
                guard->statusLabel_->setText(
                    quesail::trText(QStringLiteral("加载表失败：%1")).arg(result->error));
                guard->updateEndpointFieldStates(side);
                guard->updateActionStates();
                return;
            }
            const QIcon tableIcon = quesail::ui::objectIcon(QStringLiteral("table"));
            int restoreIdx = -1;
            for (int i = 0; i < int(result->tables.size()); ++i) {
                const auto &node = result->tables.at(i);
                tableCombo->addItem(tableIcon, tableDisplayName(node, scopeNode), QVariant::fromValue(node));
                if (!prevObj.isEmpty() && node.object.compare(prevObj, Qt::CaseInsensitive) == 0)
                    restoreIdx = i;
            }
            if (restoreIdx >= 0)
                tableCombo->setCurrentIndex(restoreIdx);
        }
        guard->updateEndpointFieldStates(side);
        guard->updateActionStates();
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->setStackSize(quesail::sql::compiler::workerStackBytes);
    thread->start();
}

void DataComparePane::swapSides() {
    if (busy_)
        return;
    const QString srcId = currentProfileId(Side::Source);
    const QString dstId = currentProfileId(Side::Target);
    const QString srcDb = currentDatabase(Side::Source);
    const QString dstDb = currentDatabase(Side::Target);
    const QString srcSchema = currentSchema(Side::Source);
    const QString dstSchema = currentSchema(Side::Target);
    const QStringList srcDbs = selectStringList(sourceDb_);
    const QStringList dstDbs = selectStringList(targetDb_);
    const QStringList srcSchemas = selectStringList(sourceSchema_);
    const QStringList dstSchemas = selectStringList(targetSchema_);

    QVector<QPair<QString, QVariant>> srcTables;
    for (int i = 0; i < sourceTable_->count(); ++i)
        srcTables.append(qMakePair(sourceTable_->itemText(i), sourceTable_->itemData(i)));
    const int srcTableIdx = sourceTable_->currentIndex();

    QVector<QPair<QString, QVariant>> dstTables;
    for (int i = 0; i < targetTable_->count(); ++i)
        dstTables.append(qMakePair(targetTable_->itemText(i), targetTable_->itemData(i)));
    const int dstTableIdx = targetTable_->currentIndex();

    {
        const QSignalBlocker b1(sourceConnection_);
        const QSignalBlocker b2(targetConnection_);
        const int sIdx = sourceConnection_->findData(dstId);
        const int tIdx = targetConnection_->findData(srcId);
        sourceConnection_->setCurrentIndex(sIdx >= 0 ? sIdx : 0);
        targetConnection_->setCurrentIndex(tIdx >= 0 ? tIdx : 0);
    }
    setEditableSelectItems(sourceDb_, dstDbs, dstDb, true);
    setEditableSelectItems(targetDb_, srcDbs, srcDb, true);
    setEditableSelectItems(sourceSchema_, dstSchemas, dstSchema, true);
    setEditableSelectItems(targetSchema_, srcSchemas, srcSchema, true);

    const QIcon tableIcon = quesail::ui::objectIcon(QStringLiteral("table"));
    {
        const QSignalBlocker bSrcT(sourceTable_);
        const QSignalBlocker bDstT(targetTable_);
        sourceTable_->clear();
        targetTable_->clear();
        for (const auto &it : dstTables)
            sourceTable_->addItem(tableIcon, it.first, it.second);
        for (const auto &it : srcTables)
            targetTable_->addItem(tableIcon, it.first, it.second);
        if (dstTableIdx >= 0 && dstTableIdx < sourceTable_->count())
            sourceTable_->setCurrentIndex(dstTableIdx);
        if (srcTableIdx >= 0 && srcTableIdx < targetTable_->count())
            targetTable_->setCurrentIndex(srcTableIdx);
    }

    std::swap(sourceAuthProfile_, targetAuthProfile_);
    std::swap(lastAutoSourceDb_, lastAutoTargetDb_);
    std::swap(lastAutoSourceSchema_, lastAutoTargetSchema_);
    updateEndpointFieldStates(Side::Source);
    updateEndpointFieldStates(Side::Target);
    updateActionStates();
}
