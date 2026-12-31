// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include <QtTest>

#include "command_registry.hpp"
#include "desktop_engine_host.hpp"
#include "main_window.hpp"
#include "quick_jump_dialog.hpp"
#include "quesail/capability_catalog.hpp"

#include <QAction>
#include <QMainWindow>
#include <QMenu>
#include <QMenuBar>
#include <QSet>
#include <QTemporaryDir>

using namespace quesail::ui;

class CommandRegistryTest final : public QObject {
    Q_OBJECT

private slots:
    void registerQueryExecuteAndUnregister() {
        CommandRegistry registry;
        QStringList events;
        connect(&registry, &CommandRegistry::commandRegistered, this, [&](const QString &id) {
            events.append(QStringLiteral("reg:") + id);
        });
        connect(&registry, &CommandRegistry::commandExecuted, this, [&](const QString &id) {
            events.append(QStringLiteral("exec:") + id);
        });
        connect(&registry, &CommandRegistry::commandUnregistered, this, [&](const QString &id) {
            events.append(QStringLiteral("unreg:") + id);
        });

        CommandDescriptor bad;
        bad.id = QStringLiteral("   ");
        QVERIFY(!registry.registerCommand(bad));

        int aRuns = 0;
        CommandDescriptor a;
        a.id = QStringLiteral("tools.alpha");
        a.titleKey = QStringLiteral("Alpha");
        a.category = CommandCategory::Tools;
        a.aiCallable = true;
        a.execute = [&] { ++aRuns; };
        QVERIFY(registry.registerCommand(a));
        QVERIFY(!registry.registerCommand(a));

        int bRuns = 0;
        CommandDescriptor b;
        b.id = QStringLiteral("query.beta");
        b.titleKey = QStringLiteral("Beta");
        b.category = CommandCategory::Query;
        b.aiCallable = false;
        b.execute = [&] { ++bRuns; };
        QVERIFY(registry.registerCommand(b));

        QCOMPARE(registry.count(), 2);
        QVERIFY(registry.contains(QStringLiteral("tools.alpha")));
        QVERIFY(registry.descriptor(QStringLiteral("tools.alpha")).has_value());
        QVERIFY(!registry.descriptor(QStringLiteral("missing")).has_value());

        const auto all = registry.allCommands();
        QCOMPARE(int(all.size()), 2);
        QCOMPARE(all.at(0).id, QStringLiteral("tools.alpha"));
        QCOMPARE(all.at(1).id, QStringLiteral("query.beta"));

        const auto aiList = registry.aiCallableCommands();
        QCOMPARE(int(aiList.size()), 1);
        QCOMPARE(aiList.at(0).id, QStringLiteral("tools.alpha"));

        const auto queryList = registry.commandsByCategory(CommandCategory::Query);
        QCOMPARE(int(queryList.size()), 1);
        QCOMPARE(queryList.at(0).id, QStringLiteral("query.beta"));

        QVERIFY(registry.execute(QStringLiteral("tools.alpha")));
        QCOMPARE(aRuns, 1);
        QVERIFY(!registry.execute(QStringLiteral("missing")));

        QVERIFY(registry.unregisterCommand(QStringLiteral("tools.alpha")));
        QVERIFY(!registry.unregisterCommand(QStringLiteral("tools.alpha")));
        QCOMPARE(registry.count(), 1);
        QVERIFY(!registry.contains(QStringLiteral("tools.alpha")));
        QCOMPARE(events, (QStringList{
                             QStringLiteral("reg:tools.alpha"),
                             QStringLiteral("reg:query.beta"),
                             QStringLiteral("exec:tools.alpha"),
                             QStringLiteral("unreg:tools.alpha"),
                         }));
    }

    void predicateGatesExecutionAndMenuActionSync() {
        CommandRegistry registry;
        bool allowed = false;
        int runs = 0;

        CommandDescriptor desc;
        desc.id = QStringLiteral("table.guarded");
        desc.actionObjectName = QStringLiteral("actGuarded");
        desc.titleKey = QStringLiteral("Guarded");
        desc.defaultShortcut = QStringLiteral("Ctrl+Alt+G");
        desc.category = CommandCategory::Table;
        desc.isEnabled = [&] { return allowed; };
        desc.execute = [&] { ++runs; };
        QVERIFY(registry.registerCommand(desc));

        QMenu menu;
        QAction *action = registry.bindToMenu(desc.id, menu);
        QVERIFY(action != nullptr);
        QCOMPARE(action->objectName(), QStringLiteral("actGuarded"));
        QCOMPARE(action->property("commandId").toString(), desc.id);
        QVERIFY(!action->isEnabled());
        QVERIFY(!registry.execute(desc.id));
        QCOMPARE(runs, 0);

        allowed = true;
        emit menu.aboutToShow();
        QVERIFY(action->isEnabled());
        action->trigger();
        QCOMPARE(runs, 1);

        allowed = false;
        registry.syncActionState(desc.id);
        QVERIFY(!action->isEnabled());
    }

    void quickJumpDeduplicatesAndDispatchesRegisteredCommands() {
        QMainWindow win;
        auto *registry = new CommandRegistry(&win);
        registry->setObjectName(QStringLiteral("mainWindowCommandRegistry"));
        QMenu *tools = win.menuBar()->addMenu(QStringLiteral("TestTools"));

        int boundRuns = 0;
        int unboundRuns = 0;
        int disabledRuns = 0;

        CommandDescriptor bound;
        bound.id = QStringLiteral("test.bound");
        bound.actionObjectName = QStringLiteral("actBound");
        bound.titleKey = QStringLiteral("CMDTEST Bound");
        bound.execute = [&] { ++boundRuns; };
        QVERIFY(registry->registerCommand(bound));
        registry->bindToMenu(bound.id, *tools, &win);

        CommandDescriptor unbound;
        unbound.id = QStringLiteral("test.unbound");
        unbound.titleKey = QStringLiteral("CMDTEST Unbound");
        unbound.execute = [&] { ++unboundRuns; };
        QVERIFY(registry->registerCommand(unbound));

        CommandDescriptor disabled;
        disabled.id = QStringLiteral("test.disabled");
        disabled.actionObjectName = QStringLiteral("actDisabled");
        disabled.titleKey = QStringLiteral("CMDTEST Disabled");
        disabled.isEnabled = [] { return false; };
        disabled.execute = [&] { ++disabledRuns; };
        QVERIFY(registry->registerCommand(disabled));
        registry->bindToMenu(disabled.id, *tools, &win);

        QAction *legacy = tools->addAction(QStringLiteral("CMDTEST Legacy"));
        legacy->setObjectName(QStringLiteral("actLegacy"));

        QSet<QString> claimed;
        const auto regEntries = quesail::QuickJumpDialog::collectRegisteredCommandEntries(&win, &claimed);
        QCOMPARE(int(regEntries.size()), 2);
        QVERIFY(claimed.contains(QStringLiteral("actBound")));
        QVERIFY(claimed.contains(QStringLiteral("actDisabled")));
        QVERIFY(claimed.contains(QStringLiteral("test.unbound")));

        quesail::QuickJumpDialog dialog({}, &win);
        dialog.setQueryForTest(QStringLiteral("CMDTEST"));
        QCOMPARE(dialog.visibleMatchCount(), 3);

        for (int i = 0; i < int(regEntries.size()); ++i) {
            if (regEntries.at(i).id == QStringLiteral("cmd:test.unbound") && regEntries.at(i).callback)
                regEntries.at(i).callback();
        }
        QTRY_COMPARE_WITH_TIMEOUT(unboundRuns, 1, 2000);
        QCOMPARE(boundRuns, 0);
        QCOMPARE(disabledRuns, 0);
    }

    void mainWindowRegistersWave2CommandsInRegistry() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        MainWindow win(dir.path(), nullptr, nullptr, false, false);
        CommandRegistry *registry = win.commandRegistry();
        QVERIFY(registry != nullptr);
        QVERIFY(registry->count() >= 13);
        QVERIFY(registry->contains(QStringLiteral("tools.databaseStorageUsage")));
        QVERIFY(registry->contains(QStringLiteral("tools.fullTextDataSearch")));
        QVERIFY(registry->contains(QStringLiteral("query.sqlEquivalenceWitness")));
        QVERIFY(int(registry->aiCallableCommands().size()) >= 7);

        auto *storageAct = win.findChild<QAction *>(QStringLiteral("toolDatabaseStorageUsage"));
        QVERIFY(storageAct != nullptr);
        QCOMPARE(storageAct->property("commandId").toString(), QStringLiteral("tools.databaseStorageUsage"));

        auto *ftdsAct = win.findChild<QAction *>(QStringLiteral("toolFullTextDataSearch"));
        QVERIFY(ftdsAct != nullptr);
        QCOMPARE(ftdsAct->property("commandId").toString(), QStringLiteral("tools.fullTextDataSearch"));
    }

    void commandRegistryExportsIntoUnifiedCapabilityCatalog() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        MainWindow win(dir.path(), nullptr, nullptr, false, false);
        CommandRegistry *registry = win.commandRegistry();
        QVERIFY(registry != nullptr);

        quesail::CapabilityCatalog unified = quesail::CapabilityCatalog::builtinAgentCatalog();
        const int builtinCount = unified.count();
        registry->exportIntoCapabilityCatalog(unified);
        QCOMPARE(unified.count(), builtinCount + registry->count());

        QVERIFY(unified.contains(QStringLiteral("quesail_query")));
        QVERIFY(unified.contains(QStringLiteral("quesail_execute")));

        const auto storage = unified.find(QStringLiteral("tools.databaseStorageUsage"));
        QVERIFY(storage.has_value());
        QVERIFY(storage->hasSurface(quesail::CapabilitySurface::GuiMenu));
        QVERIFY(storage->hasSurface(quesail::CapabilitySurface::CommandPalette));
        QVERIFY(storage->hasSurface(quesail::CapabilitySurface::McpAgent));
        QCOMPARE(storage->toolName, QStringLiteral("quesail_cmd_tools_databasestorageusage"));

        const auto proxy = unified.find(QStringLiteral("tools.localWireProxy"));
        QVERIFY(proxy.has_value());
        QVERIFY(proxy->hasSurface(quesail::CapabilitySurface::GuiMenu));
        QVERIFY(!proxy->hasSurface(quesail::CapabilitySurface::McpAgent));
    }

    void liveAttachedCapabilityCatalogStaysInSyncAndEvaluatesPolicy() {
        CommandRegistry registry;
        quesail::CapabilityCatalog catalog = quesail::CapabilityCatalog::builtinAgentCatalog();
        registry.attachCapabilityCatalog(&catalog);

        CommandDescriptor desc;
        desc.id = QStringLiteral("tools.dangerousReset");
        desc.titleKey = QStringLiteral("Reset");
        desc.category = CommandCategory::Tools;
        desc.riskTier = CommandRiskTier::Destructive;
        desc.aiCallable = true;
        QVERIFY(registry.registerCommand(desc));
        QVERIFY(catalog.contains(desc.id));

        QString reason;
        QVERIFY(!registry.evaluateExecutionPolicy(desc.id, quesail::AgentPermission::ReadOnly,
                                                  true, false, &reason));
        QVERIFY(!reason.isEmpty());
        QVERIFY(registry.evaluateExecutionPolicy(desc.id, quesail::AgentPermission::FullAccess,
                                                 true, false, &reason));

        QVERIFY(registry.unregisterCommand(desc.id));
        QVERIFY(!catalog.contains(desc.id));
    }

    void desktopEngineHostConvergesMainWindowCommandRegistryAndGraph() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        MainWindow win(dir.path(), nullptr, nullptr, false, false);
        auto *host = DesktopEngineHost::forWindow(&win);
        QVERIFY(host != nullptr);
        QVERIFY(DesktopEngineHost::engineForWindow(&win) == &host->engine());
        QVERIFY(win.commandRegistry() != nullptr);
        QCOMPARE(win.commandRegistry()->attachedCapabilityCatalog(),
                 &host->engine().capabilityCatalog());
        QVERIFY(host->engine().capabilityCatalog().contains(QStringLiteral("tools.databaseStorageUsage")));
        QVERIFY(host->engine().capabilityCatalog().contains(QStringLiteral("tools.changePlanAudit")));
    }
};

QTEST_MAIN(CommandRegistryTest)
#include "command_registry_test.moc"
