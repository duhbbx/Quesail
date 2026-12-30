// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/node_actions.hpp"
#include "quesail/database_types.hpp"
#include <QSet>
#include <QStringList>
#include <QtTest>

class NodeActionInvariantsTest final : public QObject {
    Q_OBJECT
private slots:
    void exhaustiveDriverNodeActionPolicyInvariants() {
        using namespace quesail;
        const QStringList kinds{
            QStringLiteral("connection"), QStringLiteral("group"),
            QStringLiteral("database"), QStringLiteral("schema"),
            QStringLiteral("tables"), QStringLiteral("tableGroup"), QStringLiteral("table"),
            QStringLiteral("views"), QStringLiteral("view"),
            QStringLiteral("materializedViews"), QStringLiteral("materializedView"),
            QStringLiteral("columns"), QStringLiteral("column"),
            QStringLiteral("indexes"), QStringLiteral("index"),
            QStringLiteral("constraints"), QStringLiteral("constraint"),
            QStringLiteral("primaryKeys"), QStringLiteral("primaryKey"),
            QStringLiteral("foreignKeys"), QStringLiteral("foreignKey"),
            QStringLiteral("checks"), QStringLiteral("check"),
            QStringLiteral("triggers"), QStringLiteral("trigger"),
            QStringLiteral("functions"), QStringLiteral("function"),
            QStringLiteral("procedures"), QStringLiteral("procedure"),
            QStringLiteral("packages"), QStringLiteral("package"), QStringLiteral("packageBody"),
            QStringLiteral("sequences"), QStringLiteral("sequence"),
            QStringLiteral("partitions"), QStringLiteral("partition"),
            QStringLiteral("events"), QStringLiteral("event"),
            QStringLiteral("types"), QStringLiteral("type"),
            QStringLiteral("domains"), QStringLiteral("domain"),
            QStringLiteral("tablespaces"), QStringLiteral("tablespace"),
            QStringLiteral("redisDatabase"), QStringLiteral("redisKeys"), QStringLiteral("redisKey"),
            QStringLiteral("mongoCollections"), QStringLiteral("mongoCollection")};

        static const QSet<int> kConnectionOnly{
            int(NodeAction::NewConnection), int(NodeAction::ViewConnection),
            int(NodeAction::DuplicateConnection), int(NodeAction::NewGroup),
            int(NodeAction::ServerAccounts), int(NodeAction::ServerDashboard),
            int(NodeAction::OpenScheduledJobs), int(NodeAction::Connect),
            int(NodeAction::Disconnect), int(NodeAction::DisconnectAll),
            int(NodeAction::EditConnection), int(NodeAction::RenameConnection),
            int(NodeAction::MoveConnection), int(NodeAction::DeleteConnection),
            int(NodeAction::ImportConnections), int(NodeAction::ExportConnection),
            int(NodeAction::FlushRedisAllDatabases), int(NodeAction::OpenQueryLibrary)};

        static const QSet<QString> kNoNewQueryKinds{
            QStringLiteral("constraint"), QStringLiteral("primaryKey"),
            QStringLiteral("foreignKey"), QStringLiteral("check"),
            QStringLiteral("column"), QStringLiteral("index"),
            QStringLiteral("trigger"), QStringLiteral("partition"),
            QStringLiteral("sequence")};

        QStringList rawReport;
        QStringList sanitizedReport;
        for (const auto &entry : driverRegistry()) {
            for (bool opened : {false, true}) {
                for (const auto &kind : kinds) {
                    const auto rawByKind = rawNodeActions(kind, opened, entry.id);
                    for (const auto v : findNodeActionPolicyViolations(rawByKind, kind, entry.id)) {
                        rawReport << QStringLiteral("raw(kind) %1 | %2 | opened=%3 | %4")
                                         .arg(entry.name, kind, opened ? QStringLiteral("1") : QStringLiteral("0"),
                                              nodeActionName(v));
                    }

                    CatalogNode node;
                    node.kind = kind;
                    node.database = QStringLiteral("app_db");
                    node.schema = QStringLiteral("public");
                    node.object = node.name = QStringLiteral("sample_obj");
                    const auto rawByNode = rawNodeActions(node, opened, entry.id);
                    for (const auto v : findNodeActionPolicyViolations(rawByNode, kind, entry.id)) {
                        rawReport << QStringLiteral("raw(node) %1 | %2 | opened=%3 | %4")
                                         .arg(entry.name, kind, opened ? QStringLiteral("1") : QStringLiteral("0"),
                                              nodeActionName(v));
                    }

                    const auto clean = nodeActions(node, opened, entry.id);
                    if (!clean.isEmpty() && clean.first() == NodeAction::Separator)
                        sanitizedReport << QStringLiteral("leading sep: %1 | %2").arg(entry.name, kind);
                    if (!clean.isEmpty() && clean.last() == NodeAction::Separator)
                        sanitizedReport << QStringLiteral("trailing sep: %1 | %2").arg(entry.name, kind);
                    QSet<int> seen;
                    for (int i = 0; i < clean.size(); ++i) {
                        const auto action = clean.at(i);
                        if (action == NodeAction::Separator) {
                            if (i > 0 && clean.at(i - 1) == NodeAction::Separator)
                                sanitizedReport << QStringLiteral("double sep: %1 | %2").arg(entry.name, kind);
                            continue;
                        }
                        if (seen.contains(int(action)))
                            sanitizedReport << QStringLiteral("dup %1: %2 | %3").arg(nodeActionName(action), entry.name, kind);
                        seen.insert(int(action));
                        const bool allowedOnGroup = kind == QLatin1String("group") &&
                            (action == NodeAction::NewConnection || action == NodeAction::NewGroup);
                        if (kind != QLatin1String("connection") && !allowedOnGroup && kConnectionOnly.contains(int(action)))
                            sanitizedReport << QStringLiteral("conn leak %1: %2 | %3").arg(nodeActionName(action), entry.name, kind);
                        if (kNoNewQueryKinds.contains(kind) && action == NodeAction::NewQuery)
                            sanitizedReport << QStringLiteral("NewQuery leak: %1 | %2").arg(entry.name, kind);
                    }
                }
            }
        }
        rawReport.removeDuplicates();
        sanitizedReport.removeDuplicates();
        if (!rawReport.isEmpty()) {
            QSet<QString> uniquePairs;
            for (const auto &line : rawReport) {
                const auto parts = line.split(QLatin1String(" | "));
                if (parts.size() >= 4) {
                    const auto drv = parts.at(0).mid(parts.at(0).indexOf(QLatin1Char(' ')) + 1);
                    uniquePairs.insert(parts.at(1) + QLatin1String(" | ") + parts.at(3) + QLatin1String(" (e.g. ") + drv + QLatin1Char(')'));
                }
            }
            QHash<QString, QStringList> grouped;
            for (const auto &line : rawReport) {
                const auto parts = line.split(QLatin1String(" | "));
                if (parts.size() >= 4) {
                    const auto drv = parts.at(0).mid(parts.at(0).indexOf(QLatin1Char(' ')) + 1);
                    const auto key = parts.at(1) + QLatin1String(" | ") + parts.at(3);
                    if (!grouped[key].contains(drv)) grouped[key] << drv;
                }
            }
            QStringList keys = grouped.keys();
            keys.sort();
            for (const auto &key : keys) {
                const auto &drvs = grouped[key];
                qWarning().noquote() << QStringLiteral("VIOLATION %1 | %2 drivers | %3").arg(key).arg(drvs.size()).arg(drvs.mid(0, 5).join(QStringLiteral(", ")));
            }
        }
        QVERIFY2(sanitizedReport.isEmpty(), qPrintable(sanitizedReport.join(QLatin1Char('\n'))));
        QVERIFY2(rawReport.isEmpty(), qPrintable(QStringLiteral("%1 raw policy violation(s):\n%2")
                                                     .arg(rawReport.size())
                                                     .arg(rawReport.join(QLatin1Char('\n')))));
    }

    void openGaussConstraintAndIndexMenusExcludeNewQuery() {
        using namespace quesail;
        for (const auto drv : {DatabaseKind::OpenGauss, DatabaseKind::GaussDb,
                               DatabaseKind::MogDb, DatabaseKind::Vastbase,
                               DatabaseKind::Firebird, DatabaseKind::DuckDb,
                               DatabaseKind::ClickHouse}) {
            CatalogNode constraint;
            constraint.kind = QStringLiteral("constraint");
            constraint.database = QStringLiteral("opengauss");
            constraint.schema = QStringLiteral("public");
            constraint.object = constraint.name = QStringLiteral("ds_pkey");
            const auto constraintMenu = nodeActions(constraint, true, drv);
            QVERIFY2(!constraintMenu.contains(NodeAction::NewQuery), qPrintable(databaseKindKey(drv)));
            QVERIFY2(constraintMenu.contains(NodeAction::CopyName), qPrintable(databaseKindKey(drv)));

            CatalogNode index;
            index.kind = QStringLiteral("index");
            index.database = QStringLiteral("opengauss");
            index.schema = QStringLiteral("public");
            index.object = index.name = QStringLiteral("ds_idx");
            const auto indexMenu = nodeActions(index, true, drv);
            QVERIFY2(!indexMenu.contains(NodeAction::NewQuery), qPrintable(databaseKindKey(drv)));
            QVERIFY2(indexMenu.contains(NodeAction::CopyName), qPrintable(databaseKindKey(drv)));
        }
    }

    void sanitizerRemovesOutOfScopeDuplicatesAndEdgeSeparators() {
        using namespace quesail;
        using A = NodeAction;
        const QVector<A> messy{
            A::Separator, A::Connect, A::NewQuery, A::Definition, A::Separator, A::Separator,
            A::Definition, A::CopyName, A::DropTable, A::Separator};
        const auto cleaned = sanitizeNodeActions(messy, QStringLiteral("constraint"));
        const QVector<A> expected{A::Definition, A::Separator, A::CopyName};
        QCOMPARE(cleaned, expected);
    }
};

QTEST_MAIN(NodeActionInvariantsTest)
#include "node_action_invariants_test.moc"
