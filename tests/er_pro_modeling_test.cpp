// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/er_diagrams.hpp"
#include "quesail/er_model.hpp"
#include "quesail/er_svg_export.hpp"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>

namespace m = quesail::er;
using quesail::TableColumn;
using quesail::TableDefinition;
using quesail::TableObject;
using quesail::TableObjectKind;

namespace {

TableDefinition makeTable(const QString &name, const QString &comment = {}) {
    TableDefinition t;
    t.node.kind = QStringLiteral("table");
    t.node.schema = QStringLiteral("public");
    t.node.name = t.node.object = name;
    t.comment = comment;
    t.detailsLoaded = true;
    TableColumn id;
    id.name = QStringLiteral("id");
    id.type = QStringLiteral("BIGINT");
    id.primaryKey = 1;
    id.nullable = false;
    id.comment = QStringLiteral("主键编号");
    t.columns.append(id);
    return t;
}

m::Project buildSampleProject() {
    m::Project project;
    project.title = QStringLiteral("电商模型");
    project.driver = quesail::DatabaseKind::PostgreSQL;

    TableDefinition users = makeTable(QStringLiteral("users"), QStringLiteral("用户表"));
    TableColumn email;
    email.name = QStringLiteral("email");
    email.type = QStringLiteral("VARCHAR(255)");
    email.nullable = false;
    email.comment = QStringLiteral("电子邮箱");
    users.columns.append(email);
    const m::EntityId usersId = project.add(users);

    TableDefinition orders = makeTable(QStringLiteral("orders"), QStringLiteral("订单表"));
    TableColumn userId;
    userId.name = QStringLiteral("user_id");
    userId.type = QStringLiteral("BIGINT");
    userId.nullable = false;
    orders.columns.append(userId);
    TableColumn amount;
    amount.name = QStringLiteral("amount");
    amount.type = QStringLiteral("NUMERIC(12,2)");
    amount.nullable = true;
    orders.columns.append(amount);
    TableObject fk;
    fk.kind = TableObjectKind::ForeignKey;
    fk.name = QStringLiteral("fk_orders_user");
    fk.columns = QStringList{QStringLiteral("user_id")};
    fk.referenceSchema = QStringLiteral("public");
    fk.referenceTable = QStringLiteral("users");
    fk.referenceColumns = QStringList{QStringLiteral("id")};
    orders.objects.append(fk);
    const m::EntityId ordersId = project.add(orders);

    TableDefinition orderItems = makeTable(QStringLiteral("order_items"), QStringLiteral("订单明细"));
    TableColumn orderIdCol;
    orderIdCol.name = QStringLiteral("order_id");
    orderIdCol.type = QStringLiteral("BIGINT");
    orderIdCol.primaryKey = 2;
    orderIdCol.nullable = false;
    orderItems.columns.append(orderIdCol);
    TableObject idFk;
    idFk.kind = TableObjectKind::ForeignKey;
    idFk.name = QStringLiteral("fk_items_order");
    idFk.columns = QStringList{QStringLiteral("order_id")};
    idFk.referenceSchema = QStringLiteral("public");
    idFk.referenceTable = QStringLiteral("orders");
    idFk.referenceColumns = QStringList{QStringLiteral("id")};
    orderItems.objects.append(idFk);
    project.add(orderItems);

    m::LogicalEntityMeta usersMeta;
    usersMeta.logicalTableName = QStringLiteral("会员账户");
    usersMeta.logicalColumnNames.insert(QStringLiteral("email"), QStringLiteral("登录邮箱"));
    usersMeta.domainTypes.insert(QStringLiteral("email"), QStringLiteral("Email"));
    project.logicalMeta.insert(usersId, usersMeta);

    Q_UNUSED(ordersId);
    return project;
}

} // namespace

class ErProModelingTest final : public QObject {
    Q_OBJECT
private slots:
    void multiDiagramCrudAndPositions() {
        m::Project project = buildSampleProject();
        const QString defaultId = m::ensureDefaultDiagram(project);
        QCOMPARE(int(project.diagrams.size()), 1);
        QCOMPARE(project.activeDiagramId, defaultId);
        QCOMPARE(int(project.diagrams.first().entityIds.size()), 3);

        const m::EntityId uId = project.entities.at(0).id;
        const m::EntityId oId = project.entities.at(1).id;
        m::saveCanvasPosition(project, uId, QPointF(100, 120));

        QSet<m::EntityId> subset;
        subset.insert(uId);
        subset.insert(oId);
        const m::DiagramCanvas &second = m::createDiagram(project, QStringLiteral("交易子画布"), subset);
        const QString secondId = second.id;
        QCOMPARE(int(project.diagrams.size()), 2);
        QCOMPARE(project.activeDiagramId, secondId);

        m::saveCanvasPosition(project, uId, QPointF(420, 360));
        QCOMPARE(m::canvasPosition(project, uId).value(), QPointF(420, 360));

        const m::Graph graph = m::makeGraph(project);
        QCOMPARE(int(m::activeDiagramEntities(project, graph).size()), 2);

        project.activeDiagramId = defaultId;
        QCOMPARE(m::canvasPosition(project, uId).value(), QPointF(100, 120));
        QCOMPARE(int(m::activeDiagramEntities(project, graph).size()), 3);

        QVERIFY(m::renameDiagram(project, secondId, QStringLiteral("核心交易视图")));
        QCOMPARE(project.diagrams.at(1).name, QStringLiteral("核心交易视图"));

        QSet<m::EntityId> reduced;
        reduced.insert(uId);
        QVERIFY(m::assignEntitiesToDiagram(project, secondId, reduced));
        QCOMPARE(int(project.diagrams.at(1).entityIds.size()), 1);

        QVERIFY(m::deleteDiagram(project, secondId));
        QCOMPARE(int(project.diagrams.size()), 1);
        QVERIFY(!m::deleteDiagram(project, defaultId));
    }

    void roundTripAndLegacyLoad() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("model.qer"));

        m::Project project = buildSampleProject();
        m::ensureDefaultDiagram(project);
        const m::EntityId uId = project.entities.at(0).id;
        QSet<m::EntityId> onlyUser;
        onlyUser.insert(uId);
        m::createDiagram(project, QStringLiteral("用户画布"), onlyUser);
        m::saveCanvasPosition(project, uId, QPointF(300, 200));
        project.activeLayer = m::ModelLayer::Logical;
        project.notation = m::NotationKind::Uml;

        m::save(project, path);
        const m::Project loaded = m::open(path);
        QCOMPARE(loaded.activeLayer, m::ModelLayer::Logical);
        QCOMPARE(loaded.notation, m::NotationKind::Uml);
        QCOMPARE(int(loaded.diagrams.size()), 2);
        QCOMPARE(loaded.activeDiagramId, project.activeDiagramId);
        QCOMPARE(m::canvasPosition(loaded, uId).value(), QPointF(300, 200));
        QVERIFY(loaded.logicalMeta.contains(uId));
        QCOMPARE(loaded.logicalMeta.value(uId).logicalTableName, QStringLiteral("会员账户"));

        // Legacy file without new keys must load cleanly with defaults
        const QString legacyPath = dir.filePath(QStringLiteral("legacy.qer"));
        QFile f(path);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QJsonObject obj = QJsonDocument::fromJson(f.readAll()).object();
        f.close();
        obj.remove(QStringLiteral("activeLayer"));
        obj.remove(QStringLiteral("notation"));
        obj.remove(QStringLiteral("diagrams"));
        obj.remove(QStringLiteral("activeDiagramId"));
        obj.remove(QStringLiteral("logicalMeta"));
        QFile out(legacyPath);
        QVERIFY(out.open(QIODevice::WriteOnly));
        out.write(QJsonDocument(obj).toJson(QJsonDocument::Compact));
        out.close();

        const m::Project legacy = m::open(legacyPath);
        QCOMPARE(legacy.activeLayer, m::ModelLayer::Physical);
        QCOMPARE(legacy.notation, m::NotationKind::CrowsFoot);
        QVERIFY(legacy.diagrams.isEmpty());
        QVERIFY(legacy.logicalMeta.isEmpty());
    }

    void layerLabelsAndNotationSvgExport() {
        m::Project project = buildSampleProject();
        const m::Entity &users = project.entities.at(0);
        const TableColumn &email = users.table.columns.at(1);

        QVERIFY(m::formatLayerEntityTitle(project, users, m::ModelLayer::Physical).contains(QStringLiteral("users")));
        QCOMPARE(m::formatLayerEntityTitle(project, users, m::ModelLayer::Logical), QStringLiteral("会员账户"));
        QCOMPARE(m::formatLayerEntityTitle(project, users, m::ModelLayer::Conceptual), QStringLiteral("会员账户"));

        QCOMPARE(m::formatLayerColumnType(project, users, email, m::ModelLayer::Physical), QStringLiteral("VARCHAR(255)"));
        QCOMPARE(m::formatLayerColumnType(project, users, email, m::ModelLayer::Logical), QStringLiteral("Email"));
        QVERIFY(m::formatLayerColumnType(project, users, email, m::ModelLayer::Conceptual).isEmpty());

        QVERIFY(m::formatLayerColumnLabel(project, users, email, false, m::ModelLayer::Physical).contains(QStringLiteral("NOT NULL")));
        QVERIFY(m::formatLayerColumnLabel(project, users, email, false, m::ModelLayer::Logical).contains(QStringLiteral("登录邮箱")));
        QCOMPARE(m::formatLayerColumnLabel(project, users, email, false, m::ModelLayer::Conceptual), QStringLiteral("登录邮箱"));

        const m::NotationMarkerSpec umlMany = m::resolveNotationMarkers(m::NotationKind::Uml, false, true, false);
        QCOMPARE(umlMany.sourceLabel, QStringLiteral("0..*"));
        QCOMPARE(umlMany.targetLabel, QStringLiteral("0..1"));
        QVERIFY(umlMany.dashed);

        const m::NotationMarkerSpec umlIdOne = m::resolveNotationMarkers(m::NotationKind::Uml, true, false, true);
        QCOMPARE(umlIdOne.sourceLabel, QStringLiteral("1"));
        QCOMPARE(umlIdOne.targetLabel, QStringLiteral("1"));
        QVERIFY(!umlIdOne.dashed);

        const m::NotationMarkerSpec idef = m::resolveNotationMarkers(m::NotationKind::Idef1x, false, false, true);
        QVERIFY(idef.dotOnSource);
        QVERIFY(!idef.dashed);
        QCOMPARE(idef.sourceLabel, QStringLiteral("P"));

        // Verify identifying FK detection
        QVERIFY(!m::isIdentifyingForeignKey(project.entities.at(1).table, project.entities.at(1).table.objects.at(0)));
        QVERIFY(m::isIdentifyingForeignKey(project.entities.at(2).table, project.entities.at(2).table.objects.at(0)));

        // Export SVG under all 3 notations and Conceptual layer
        const m::Graph graph = m::makeGraph(project);
        const m::Arrangement scene = m::arrange(project, graph);

        project.notation = m::NotationKind::Idef1x;
        const QString idefSvg = QString::fromUtf8(m::renderErProjectSvg(project, graph, scene));
        QVERIFY(idefSvg.contains(QStringLiteral("<circle")));
        QVERIFY(idefSvg.contains(QStringLiteral("stroke-dasharray=\"5 4\"")));

        project.notation = m::NotationKind::Uml;
        const QString umlSvg = QString::fromUtf8(m::renderErProjectSvg(project, graph, scene));
        QVERIFY(umlSvg.contains(QStringLiteral("1..*")));

        project.notation = m::NotationKind::CrowsFoot;
        project.activeLayer = m::ModelLayer::Conceptual;
        const QString conceptSvg = QString::fromUtf8(m::renderErProjectSvg(project, graph, scene));
        QVERIFY(conceptSvg.contains(QStringLiteral("会员账户")));
        QVERIFY(!conceptSvg.contains(QStringLiteral("VARCHAR(255)")));
        QVERIFY(conceptSvg.contains(QStringLiteral("条关系")));

        // Verify active diagram subset filters SVG export
        m::ensureDefaultDiagram(project);
        QSet<m::EntityId> subset;
        subset.insert(project.entities.at(0).id);
        m::createDiagram(project, QStringLiteral("仅用户"), subset);
        project.activeLayer = m::ModelLayer::Physical;
        const QString subsetSvg = QString::fromUtf8(m::renderErProjectSvg(project, graph, scene));
        QVERIFY(subsetSvg.contains(QStringLiteral("users")));
        QVERIFY(!subsetSvg.contains(QStringLiteral("order_items")));
    }
};

QTEST_MAIN(ErProModelingTest)
#include "er_pro_modeling_test.moc"
