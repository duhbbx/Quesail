// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "../apps/desktop/batch_compile_pane.hpp"
#include "../apps/desktop/data_compare_pane.hpp"
#include "../apps/desktop/data_generator_pane.hpp"
#include "../apps/desktop/data_transfer_pane.hpp"
#include "../apps/desktop/dictionary_wizard.hpp"
#include "../apps/desktop/fulltext_data_search_pane.hpp"
#include "../apps/desktop/pii_compliance_pane.hpp"
#include "../apps/desktop/recursion_guard.hpp"
#include "../apps/desktop/referential_subset_pane.hpp"
#include "../apps/desktop/save_result_as_table_dialog.hpp"
#include "../apps/desktop/schema_compare_pane.hpp"
#include "../apps/desktop/scope_cascade_controller.hpp"
#include "../apps/desktop/scope_catalog_service.hpp"
#include "../apps/desktop/storage_waste_pane.hpp"
#include "../apps/desktop/visual_query_builder_pane.hpp"
#include "quesail/i18n.hpp"
#include "quesail/query_service.hpp"
#include "quesail/ui_theme.hpp"

#include <QAbstractButton>
#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QScopeGuard>
#include <QSet>
#include <QTemporaryDir>
#include <QtTest>
#include <memory>

using quesail::CatalogNode;
using quesail::ConnectionProfile;
using quesail::DatabaseKind;
using quesail::ui::KeyedRecursionGuard;
using quesail::ui::RecursionGuard;
using quesail::ui::ScopeCatalogService;

class UiChaosTest final : public QObject {
    Q_OBJECT

private:
    static ConnectionProfile makePromptOpenGauss(const QString &id) {
        ConnectionProfile og;
        og.id = id;
        og.name = QStringLiteral("OpenGauss Chaos");
        og.driver = DatabaseKind::OpenGauss;
        og.host = QStringLiteral("127.0.0.1");
        og.port = 5432;
        og.database = QStringLiteral("postgres");
        og.credentialSource = quesail::CredentialSource::Prompt;
        return og;
    }

    static QVector<CatalogNode> makeSampleNamespaces() {
        CatalogNode dbNode;
        dbNode.kind = QStringLiteral("database");
        dbNode.name = QStringLiteral("postgres");
        dbNode.database = QStringLiteral("postgres");

        CatalogNode schemaNode;
        schemaNode.kind = QStringLiteral("schema");
        schemaNode.name = QStringLiteral("public");
        schemaNode.database = QStringLiteral("postgres");
        schemaNode.schema = QStringLiteral("public");
        return QVector<CatalogNode>{dbNode, schemaNode};
    }

private slots:
    void recursionGuardAndKeyedGuardCircuitBreak() {
        int depth = 0;
        int entered = 0;
        int blocked = 0;
        std::function<void()> recurse = [&]() {
            RecursionGuard guard(depth, 3);
            if (!guard.entered()) {
                ++blocked;
                return;
            }
            ++entered;
            recurse();
        };
        recurse();
        QCOMPARE(entered, 3);
        QCOMPARE(blocked, 1);
        QCOMPARE(depth, 0);

        QSet<QString> active;
        {
            KeyedRecursionGuard outer(active, QStringLiteral("p-1"));
            QVERIFY(outer.entered());
            KeyedRecursionGuard sameKey(active, QStringLiteral("p-1"));
            QVERIFY(!sameKey.entered());
            KeyedRecursionGuard otherKey(active, QStringLiteral("p-2"));
            QVERIFY(otherKey.entered());
            KeyedRecursionGuard emptyKey(active, QString());
            QVERIFY(!emptyKey.entered());
        }
        QVERIFY(active.isEmpty());
        KeyedRecursionGuard afterRelease(active, QStringLiteral("p-1"));
        QVERIFY(afterRelease.entered());
    }

    void abruptDestroyDuringPendingAsyncWork() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const ConnectionProfile og = makePromptOpenGauss(QStringLiteral("og-chaos-uaf"));
        const QVector<CatalogNode> namespaces = makeSampleNamespaces();
        const CatalogNode schemaNode = namespaces.at(1);
        QVector<ConnectionProfile> profiles{og};
        quesail::QueryService service;

        auto reentrantAuth = [](const QString &pid) -> std::optional<ConnectionProfile> {
            ScopeCatalogService::instance().notifyProfileAuthenticated(pid);
            return std::nullopt;
        };
        auto cachedNs = [namespaces](const QString &) { return namespaces; };

        auto *batchCompile = new BatchCompilePane(&profiles, reentrantAuth, {}, {}, {}, {}, cachedNs);
        batchCompile->configureScope(og.id, schemaNode, false);

        auto *dataCompare = new DataComparePane(&profiles, reentrantAuth, cachedNs);
        dataCompare->setSourceSelection(og.id, schemaNode.database, schemaNode.schema);
        dataCompare->setTargetSelection(og.id, schemaNode.database, schemaNode.schema);

        auto *schemaCompare = new SchemaComparePane(&profiles, reentrantAuth, cachedNs);
        schemaCompare->setSourceSelection(og.id, schemaNode.schema, schemaNode.database);
        schemaCompare->setTargetSelection(og.id, schemaNode.schema, schemaNode.database);

        auto *dataGen = new DataGeneratorPane(&profiles, reentrantAuth, service, dir.path(), {}, {}, {});
        dataGen->configureTarget(og.id, schemaNode, false);

        auto *dataTransfer = new DataTransferPane(&profiles, reentrantAuth, dir.path());
        dataTransfer->setSourceSelection(og.id, schemaNode.schema);
        dataTransfer->setTargetSelection(og.id, schemaNode.schema);

        auto *fullText = new quesail::ui::FullTextDataSearchPane(
            profiles, reentrantAuth, cachedNs, og.id, schemaNode.database, schemaNode.schema);

        auto *vqPane = new VisualQueryBuilderPane();
        vqPane->connectionsProvider = [&profiles] { return profiles; };
        vqPane->setConnection(og, schemaNode.schema);

        auto *subsetPane = new ReferentialSubsetPane(profiles, og.id);
        auto *piiPane = new PiiCompliancePane(profiles, og.id);
        auto *wastePane = new StorageWastePane(profiles, og.id);

        quesail::QueryResult dummyResult;
        auto *saveDlg = new quesail::ui::SaveResultAsTableDialog(
            DatabaseKind::OpenGauss, og.name, dummyResult,
            QStringLiteral("SELECT 1"), schemaNode.schema, QStringLiteral("t_chaos"));
        saveDlg->bindProfileForAutoSchemas(og, schemaNode.database);

        QWidget wizardOwner;
        quesail::ui::showDictionaryWizard(
            &wizardOwner, profiles, og.id, schemaNode,
            dir.filePath(QStringLiteral("dict_chaos.sqlite")),
            [reentrantAuth](const QString &pid, const CatalogNode &) { return reentrantAuth(pid); },
            cachedNs);
        QDialog *wizard = wizardOwner.findChild<QDialog *>(QStringLiteral("databaseDictionary"));
        QVERIFY(wizard != nullptr);

        // Fire auth notification while timers are pending, then destroy every widget immediately.
        auto &svc = ScopeCatalogService::instance();
        svc.notifyProfileAuthenticated(og.id);

        delete wizard;
        delete saveDlg;
        delete wastePane;
        delete piiPane;
        delete subsetPane;
        delete vqPane;
        delete fullText;
        delete dataTransfer;
        delete dataGen;
        delete schemaCompare;
        delete dataCompare;
        delete batchCompile;

        // Pending singleShot timers, callbacks, and global broadcasts must all be harmless now.
        svc.notifyProfileAuthenticated(og.id);
        QEvent paletteEv(QEvent::ApplicationPaletteChange);
        QCoreApplication::sendEvent(qApp, &paletteEv);
        QCoreApplication::processEvents();
        svc.notifyProfileAuthenticated(og.id);
        QCoreApplication::processEvents();
        svc.invalidateProfile(og.id);
    }

    void rapidThemeAndLanguageSwitchChaos() {
        const auto prevTheme = quesail::currentThemeId();
        const auto prevLang = quesail::currentUiLanguage();
        const auto restore = qScopeGuard([prevTheme, prevLang] {
            quesail::setCurrentThemeId(prevTheme);
            quesail::setCurrentUiLanguage(prevLang);
            QCoreApplication::processEvents();
        });

        const ConnectionProfile og = makePromptOpenGauss(QStringLiteral("og-chaos-theme"));
        QVector<ConnectionProfile> profiles{og};
        const QVector<CatalogNode> namespaces = makeSampleNamespaces();
        auto cachedNs = [namespaces](const QString &) { return namespaces; };

        QWidget host;
        BatchCompilePane batchCompile(&profiles, [](const QString &) { return std::nullopt; }, {}, {}, {}, {}, cachedNs, &host);
        VisualQueryBuilderPane vqPane(&host);
        ReferentialSubsetPane subsetPane(profiles, og.id, QString{}, QString{}, QString{}, &host);
        PiiCompliancePane piiPane(profiles, og.id, QString{}, QString{}, &host);
        StorageWastePane wastePane(profiles, og.id, QString{}, QString{}, &host);
        host.show();

        const QStringList themes{
            QStringLiteral("light"),
            QStringLiteral("dark"),
            QStringLiteral("light-yellow"),
            QStringLiteral("light-green"),
        };
        for (int round = 0; round < 2; ++round) {
            for (int i = 0; i < int(themes.size()); ++i) {
                quesail::setCurrentThemeId(themes.at(i));
                QEvent ev(QEvent::ApplicationPaletteChange);
                QCoreApplication::sendEvent(&host, &ev);
                QCoreApplication::processEvents();
            }
            quesail::setCurrentUiLanguage(quesail::UiLanguage::EnUs);
            QCoreApplication::processEvents();
            quesail::setCurrentUiLanguage(quesail::UiLanguage::ZhCn);
            QCoreApplication::processEvents();
        }
    }

    void rapidCreateTriggerDestroyCycles() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const ConnectionProfile og = makePromptOpenGauss(QStringLiteral("og-chaos-cycles"));
        QVector<ConnectionProfile> profiles{og};
        const QVector<CatalogNode> namespaces = makeSampleNamespaces();
        const CatalogNode schemaNode = namespaces.at(1);
        auto cachedNs = [namespaces](const QString &) { return namespaces; };
        auto reentrantAuth = [](const QString &pid) -> std::optional<ConnectionProfile> {
            ScopeCatalogService::instance().notifyProfileAuthenticated(pid);
            return std::nullopt;
        };

        auto &svc = ScopeCatalogService::instance();
        for (int cycle = 0; cycle < 5; ++cycle) {
            QWidget owner;
            quesail::ui::showDictionaryWizard(
                &owner, profiles, og.id, schemaNode,
                dir.filePath(QStringLiteral("cycle_%1.sqlite").arg(cycle)),
                [reentrantAuth](const QString &pid, const CatalogNode &) { return reentrantAuth(pid); },
                cachedNs);
            auto *wizard = owner.findChild<QDialog *>(QStringLiteral("databaseDictionary"));
            QVERIFY(wizard != nullptr);
            if (auto *nextBtn = wizard->findChild<QAbstractButton *>(QStringLiteral("dictionaryNext")))
                nextBtn->click();
            svc.notifyProfileAuthenticated(og.id);
            wizard->reject();
            delete wizard;

            QComboBox connBox(&owner), dbBox(&owner), schemaBox(&owner);
            connBox.addItem(og.name, og.id);
            quesail::ui::ScopeCascadeBindings bindings;
            bindings.connection = &connBox;
            bindings.database = &dbBox;
            bindings.schema = &schemaBox;
            bindings.autoLoadOnInit = false;
            bindings.profileLookup = reentrantAuth;
            bindings.cachedNamespaces = cachedNs;
            auto controller = std::make_unique<quesail::ui::ScopeCascadeController>(bindings, &owner);
            controller->onConnectionChanged(schemaNode.database, schemaNode.schema, {}, false);
            svc.notifyProfileAuthenticated(og.id);
            controller.reset();
            QCoreApplication::processEvents();
        }
        svc.invalidateProfile(og.id);
    }

    void eventBusHighFrequencyStormAndDynamicListeners() {
        auto &svc = ScopeCatalogService::instance();
        const QString pid = QStringLiteral("og-chaos-storm");
        ConnectionProfile p = makePromptOpenGauss(pid);
        QVector<ConnectionProfile> list{p};
        int observed = 0;

        for (int i = 0; i < 100; ++i) {
            auto *ephemeral = new QObject(this);
            connect(&svc, &ScopeCatalogService::profileAuthenticated, ephemeral,
                    [&svc, &observed, ephemeral, pid, i](const QString &id) {
                        if (id != pid)
                            return;
                        ++observed;
                        svc.notifyProfileAuthenticated(id);
                        if (i % 3 == 0)
                            ephemeral->deleteLater();
                    });
            svc.notifyProfileAuthenticated(pid);
            if (i % 5 == 0)
                svc.syncConnectedProfiles(list, [](const QString &) { return true; });
            if (i % 7 == 0)
                svc.invalidateProfile(pid);
            if (i % 2 == 0)
                delete ephemeral;
            if (i % 10 == 0)
                QCoreApplication::processEvents();
        }
        svc.syncConnectedProfiles(list, [](const QString &) { return false; });
        QCoreApplication::processEvents();
        QVERIFY(observed > 0);
        svc.invalidateProfile(pid);
    }
};

QTEST_MAIN(UiChaosTest)
#include "ui_chaos_test.moc"
