// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dynamodb_tools_dialog.hpp"
#include "quesail/dynamodb.hpp"
#include "quesail/dynamodb_dba.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTableWidget>
#include <QtTest/QtTest>
#include <stdexcept>

using namespace quesail;

namespace {

QJsonObject parseObj(const QString &json) {
    return QJsonDocument::fromJson(json.toUtf8()).object();
}

DynamoTable makeSampleTable() {
    DynamoTable table;
    table.name = QStringLiteral("orders");
    table.identity = QStringLiteral("tbl-12345");
    table.arn = QStringLiteral("arn:aws:dynamodb:us-east-1:123456789012:table/orders");
    table.status = QStringLiteral("ACTIVE");
    table.keys.append(DynamoKey{QStringLiteral("pk"), QStringLiteral("S")});
    table.keys.append(DynamoKey{QStringLiteral("sk"), QStringLiteral("S")});
    return table;
}

} // namespace

class DynamoDbDbaTest final : public QObject {
    Q_OBJECT

private slots:
    void driverCommandBuildersMatchDynamoRequest() {
        const DynamoTable table = makeSampleTable();

        // tables
        const QString tablesCmd = dynamoDbaBuildListTablesCommand(50, QStringLiteral("alpha_tbl"));
        const DynamoRequest tablesReq = dynamoRequest(parseObj(tablesCmd), 100, true);
        QCOMPARE(tablesReq.action, QByteArrayLiteral("ListTables"));
        QCOMPARE(tablesReq.body.value(QStringLiteral("Limit")).toInt(), 50);
        QCOMPARE(tablesReq.body.value(QStringLiteral("ExclusiveStartTableName")).toString(), QStringLiteral("alpha_tbl"));

        // describe
        const QString descCmd = dynamoDbaBuildDescribeTableCommand(QStringLiteral("orders"));
        const DynamoRequest descReq = dynamoRequest(parseObj(descCmd), 100, true);
        QCOMPARE(descReq.action, QByteArrayLiteral("DescribeTable"));
        QCOMPARE(descReq.body.value(QStringLiteral("TableName")).toString(), QStringLiteral("orders"));

        // createTable
        DynamoDbaCreateTableSpec createSpec;
        createSpec.tableName = QStringLiteral("orders");
        createSpec.partitionKey = QStringLiteral("pk");
        createSpec.partitionType = QStringLiteral("S");
        createSpec.sortKey = QStringLiteral("sk");
        createSpec.sortType = QStringLiteral("N");
        createSpec.deletionProtection = true;
        const QString createCmd = dynamoDbaBuildCreateTableCommand(createSpec);
        const DynamoRequest createReq = dynamoRequest(parseObj(createCmd), 100, false);
        QCOMPARE(createReq.action, QByteArrayLiteral("CreateTable"));
        QCOMPARE(createReq.body.value(QStringLiteral("DeletionProtectionEnabled")).toBool(), true);

        // updateTable
        const QString updTblCmd = dynamoDbaBuildUpdateTableProtectionCommand(QStringLiteral("orders"), QStringLiteral("tbl-12345"), false);
        const DynamoRequest updTblReq = dynamoRequest(parseObj(updTblCmd), 100, false, table);
        QCOMPARE(updTblReq.action, QByteArrayLiteral("UpdateTable"));
        QCOMPARE(updTblReq.body.value(QStringLiteral("DeletionProtectionEnabled")).toBool(), false);

        // deleteTable
        const QString delTblCmd = dynamoDbaBuildDeleteTableCommand(QStringLiteral("orders"), QStringLiteral("tbl-12345"), QStringLiteral("orders"));
        const DynamoRequest delTblReq = dynamoRequest(parseObj(delTblCmd), 100, false, table);
        QCOMPARE(delTblReq.action, QByteArrayLiteral("DeleteTable"));

        // query with BETWEEN and begins_with
        DynamoDbaQuerySpec qSpec;
        qSpec.tableName = QStringLiteral("orders");
        qSpec.indexName = QStringLiteral("gsi_status");
        qSpec.partitionKey = QStringLiteral("pk");
        qSpec.partitionType = QStringLiteral("S");
        qSpec.partitionValue = QStringLiteral("USER#1");
        qSpec.sortKey = QStringLiteral("sk");
        qSpec.sortType = QStringLiteral("S");
        qSpec.sortOp = DynamoDbaKeyOp::Between;
        qSpec.sortValue = QStringLiteral("2025-01");
        qSpec.sortValueEnd = QStringLiteral("2025-12");
        qSpec.filterExpression = QStringLiteral("attribute_exists(total)");
        qSpec.scanIndexForward = false;
        qSpec.limit = 25;
        const QString qCmd = dynamoDbaBuildQueryCommand(qSpec);
        const DynamoRequest qReq = dynamoRequest(parseObj(qCmd), 100, true, table);
        QCOMPARE(qReq.action, QByteArrayLiteral("Query"));
        QVERIFY(qReq.body.value(QStringLiteral("KeyConditionExpression")).toString().contains(QStringLiteral("BETWEEN")));
        QCOMPARE(qReq.body.value(QStringLiteral("ScanIndexForward")).toBool(), false);

        qSpec.sortOp = DynamoDbaKeyOp::BeginsWith;
        const QString qBegins = dynamoDbaBuildQueryCommand(qSpec);
        QVERIFY(dynamoRequest(parseObj(qBegins), 100, true, table)
                    .body.value(QStringLiteral("KeyConditionExpression")).toString()
                    .contains(QStringLiteral("begins_with")));

        // scan
        DynamoDbaScanSpec sSpec;
        sSpec.tableName = QStringLiteral("orders");
        sSpec.filterExpression = QStringLiteral("#st = :s");
        sSpec.extraNamesJson = QStringLiteral("{\"#st\":\"status\"}");
        sSpec.extraValuesJson = QStringLiteral("{\":s\":{\"S\":\"PAID\"}}");
        sSpec.limit = 40;
        const QString scanCmd = dynamoDbaBuildScanCommand(sSpec);
        const DynamoRequest scanReq = dynamoRequest(parseObj(scanCmd), 100, true, table);
        QCOMPARE(scanReq.action, QByteArrayLiteral("Scan"));
        QCOMPARE(scanReq.body.value(QStringLiteral("Limit")).toInt(), 40);

        // partiql
        const QString pqlStmt = dynamoDbaBuildPartiqlTemplate(QStringLiteral("selectByPk"), QStringLiteral("orders"), QStringLiteral("pk"));
        const QString pqlCmd = dynamoDbaBuildPartiqlCommand(pqlStmt, 20);
        const DynamoRequest pqlReq = dynamoRequest(parseObj(pqlCmd), 100, true);
        QCOMPARE(pqlReq.action, QByteArrayLiteral("ExecuteStatement"));

        // getItem / insertItem / updateItem / deleteItem
        const QString keyJson = QStringLiteral("{\"pk\":{\"S\":\"u1\"},\"sk\":{\"S\":\"o1\"}}");
        const QString origJson = QStringLiteral("{\"pk\":{\"S\":\"u1\"},\"sk\":{\"S\":\"o1\"},\"total\":{\"N\":\"10\"}}");
        const QString nextJson = QStringLiteral("{\"pk\":{\"S\":\"u1\"},\"sk\":{\"S\":\"o1\"},\"total\":{\"N\":\"25\"}}");

        QCOMPARE(dynamoRequest(parseObj(dynamoDbaBuildGetItemCommand(QStringLiteral("orders"), keyJson)), 10, true, table).action,
                 QByteArrayLiteral("GetItem"));
        QCOMPARE(dynamoRequest(parseObj(dynamoDbaBuildInsertItemCommand(QStringLiteral("orders"), QStringLiteral("tbl-12345"), origJson)), 10, false, table).action,
                 QByteArrayLiteral("PutItem"));
        QCOMPARE(dynamoRequest(parseObj(dynamoDbaBuildUpdateItemCommand(QStringLiteral("orders"), QStringLiteral("tbl-12345"), keyJson, origJson, nextJson)), 10, false, table).action,
                 QByteArrayLiteral("UpdateItem"));
        QCOMPARE(dynamoRequest(parseObj(dynamoDbaBuildDeleteItemCommand(QStringLiteral("orders"), QStringLiteral("tbl-12345"), keyJson, origJson, QStringLiteral("orders"))), 10, false, table).action,
                 QByteArrayLiteral("DeleteItem"));
    }

    void gsiLsiCreatePayloadAndCli() {
        DynamoDbaCreateTableSpec spec;
        spec.tableName = QStringLiteral("orders-v2");
        spec.partitionKey = QStringLiteral("pk");
        spec.partitionType = QStringLiteral("S");
        spec.sortKey = QStringLiteral("sk");
        spec.sortType = QStringLiteral("S");
        spec.billingMode = QStringLiteral("PROVISIONED");
        spec.readCapacityUnits = 20;
        spec.writeCapacityUnits = 15;

        DynamoDbaIndexSpec gsi;
        gsi.indexName = QStringLiteral("gsi_email");
        gsi.partitionKey = QStringLiteral("email");
        gsi.partitionType = QStringLiteral("S");
        gsi.sortKey = QStringLiteral("createdAt");
        gsi.sortType = QStringLiteral("N");
        gsi.projectionType = QStringLiteral("INCLUDE");
        gsi.nonKeyAttributes = QStringList{QStringLiteral("status")};
        gsi.readCapacityUnits = 10;
        gsi.writeCapacityUnits = 5;
        spec.gsis.append(gsi);

        DynamoDbaIndexSpec lsi;
        lsi.indexName = QStringLiteral("lsi_amount");
        lsi.isLocal = true;
        lsi.sortKey = QStringLiteral("amount");
        lsi.sortType = QStringLiteral("N");
        lsi.projectionType = QStringLiteral("KEYS_ONLY");
        spec.lsis.append(lsi);

        const QJsonObject payload = parseObj(dynamoDbaBuildCreateTableAwsPayload(spec));
        QCOMPARE(payload.value(QStringLiteral("BillingMode")).toString(), QStringLiteral("PROVISIONED"));
        QCOMPARE(payload.value(QStringLiteral("GlobalSecondaryIndexes")).toArray().size(), 1);
        QCOMPARE(payload.value(QStringLiteral("LocalSecondaryIndexes")).toArray().size(), 1);
        QCOMPARE(payload.value(QStringLiteral("AttributeDefinitions")).toArray().size(), 5);

        const QString cli = dynamoDbaBuildCreateTableCli(spec, QStringLiteral("us-west-2"));
        QVERIFY(cli.contains(QStringLiteral("aws dynamodb create-table")));
        QVERIFY(cli.contains(QStringLiteral("--region 'us-west-2'")));
    }

    void validationRejectsInvalidInputs() {
        QVERIFY_EXCEPTION_THROWN(dynamoDbaValidateTableName(QStringLiteral("ab")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(dynamoDbaValidateTableName(QStringLiteral("bad$name")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(dynamoDbaValidateKeyType(QStringLiteral("X")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(dynamoDbaValidateRegion(QStringLiteral("invalid region; rm -rf /")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(dynamoDbaBuildDeleteTableCommand(QStringLiteral("orders"), QStringLiteral("tid"), QStringLiteral("wrong")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(dynamoDbaBuildUpdateTableProtectionCommand(QStringLiteral("orders"), QString{}, true), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(dynamoDbaBuildPartiqlCommand(QStringLiteral("DELETE FROM \"orders\"")), std::runtime_error);

        DynamoDbaQuerySpec badBegins;
        badBegins.tableName = QStringLiteral("orders");
        badBegins.partitionKey = QStringLiteral("pk");
        badBegins.partitionValue = QStringLiteral("1");
        badBegins.sortKey = QStringLiteral("numSk");
        badBegins.sortType = QStringLiteral("N");
        badBegins.sortOp = DynamoDbaKeyOp::BeginsWith;
        badBegins.sortValue = QStringLiteral("10");
        QVERIFY_EXCEPTION_THROWN(dynamoDbaBuildQueryCommand(badBegins), std::runtime_error);

        DynamoDbaCreateTableSpec lsiNoSk;
        lsiNoSk.tableName = QStringLiteral("no-sk-table");
        lsiNoSk.partitionKey = QStringLiteral("pk");
        DynamoDbaIndexSpec lsi;
        lsi.indexName = QStringLiteral("lsi_one");
        lsi.isLocal = true;
        lsi.sortKey = QStringLiteral("altSk");
        lsiNoSk.lsis.append(lsi);
        QVERIFY_EXCEPTION_THROWN(dynamoDbaBuildCreateTableAwsPayload(lsiNoSk), std::runtime_error);
    }

    void parsersAndJsonlHelpers() {
        QueryResult listRes;
        listRes.rows = {{QStringLiteral("orders")}, {QStringLiteral("users")}};
        QCOMPARE(dynamoDbaParseTableList(listRes), (QStringList{QStringLiteral("orders"), QStringLiteral("users")}));

        const QString tableDef = QStringLiteral(R"({
            "TableName": "orders",
            "TableId": "id-99",
            "TableArn": "arn:aws:dynamodb:us-east-1:111:table/orders",
            "TableStatus": "ACTIVE",
            "ItemCount": 1200,
            "TableSizeBytes": 2097152,
            "DeletionProtectionEnabled": true,
            "BillingModeSummary": {"BillingMode": "PROVISIONED"},
            "ProvisionedThroughput": {"ReadCapacityUnits": 50, "WriteCapacityUnits": 25},
            "StreamSpecification": {"StreamEnabled": true, "StreamViewType": "NEW_AND_OLD_IMAGES"},
            "AttributeDefinitions": [
                {"AttributeName": "pk", "AttributeType": "S"},
                {"AttributeName": "sk", "AttributeType": "N"},
                {"AttributeName": "email", "AttributeType": "S"}
            ],
            "KeySchema": [
                {"AttributeName": "pk", "KeyType": "HASH"},
                {"AttributeName": "sk", "KeyType": "RANGE"}
            ],
            "GlobalSecondaryIndexes": [{
                "IndexName": "gsi_email",
                "IndexStatus": "ACTIVE",
                "ItemCount": 1200,
                "IndexSizeBytes": 512000,
                "KeySchema": [{"AttributeName": "email", "KeyType": "HASH"}],
                "Projection": {"ProjectionType": "ALL"},
                "ProvisionedThroughput": {"ReadCapacityUnits": 10, "WriteCapacityUnits": 5}
            }]
        })");

        QueryResult descRes;
        descRes.rows = {{QStringLiteral("orders"), QStringLiteral("id-99"), tableDef}};
        const DynamoDbaTableDescription desc = dynamoDbaParseTableDescription(descRes);
        QVERIFY(desc.valid);
        QCOMPARE(desc.tableId, QStringLiteral("id-99"));
        QCOMPARE(desc.billingMode, QStringLiteral("PROVISIONED"));
        QCOMPARE(desc.itemCount, qint64(1200));
        QCOMPARE(desc.readCapacityUnits, qint64(50));
        QCOMPARE(desc.writeCapacityUnits, qint64(25));
        QVERIFY(desc.streamEnabled);
        QCOMPARE(desc.streamViewType, QStringLiteral("NEW_AND_OLD_IMAGES"));
        QCOMPARE(int(desc.gsis.size()), 1);
        QCOMPARE(desc.gsis.at(0).indexName, QStringLiteral("gsi_email"));

        QueryResult itemRes;
        itemRes.rows = {
            {QStringLiteral("{\"pk\":{\"S\":\"1\"}}"), QStringLiteral("{\"pk\":\"1\"}"), QStringLiteral("{\"pk\":{\"S\":\"1\"}}")},
            {QStringLiteral("{\"pk\":{\"S\":\"2\"}}"), QStringLiteral("{\"pk\":\"2\"}"), QStringLiteral("{\"pk\":{\"S\":\"2\"}}")}
        };
        const auto items = dynamoDbaParseItems(itemRes);
        QCOMPARE(int(items.size()), 2);
        const QString jsonl = dynamoDbaExportItemsJsonl(items, true);
        QCOMPARE(jsonl.split(QLatin1Char('\n')).size(), 2);

        const auto parsed = dynamoDbaParseItemsJsonl(jsonl + QStringLiteral("\n\nnot-json\n"), 100);
        QCOMPARE(int(parsed.itemsJson.size()), 2);
        QCOMPARE(parsed.skippedEmpty, 2);
        QCOMPARE(int(parsed.errors.size()), 1);
    }

    void capacityAdvisorAndAwsCliGenerators() {
        DynamoDbaCapacityInput throttled;
        throttled.tableName = QStringLiteral("hot-orders");
        throttled.billingMode = QStringLiteral("PROVISIONED");
        throttled.readCapacityUnits = 10;
        throttled.writeCapacityUnits = 10;
        throttled.itemCount = 10;
        throttled.sizeBytes = 9LL * 1024 * 1024 * 1024;
        throttled.gsiCount = 7;
        throttled.lsiCount = 1;
        throttled.readThrottleCount = 15.0;
        throttled.peakWriteUtilization = 92.0;

        const auto findings = dynamoDbaAdviseCapacity(throttled);
        QVERIFY(findings.size() >= 4);
        QCOMPARE(findings.at(0).severity, QStringLiteral("critical"));

        DynamoDbaCapacityInput healthy;
        healthy.tableName = QStringLiteral("calm-table");
        const auto healthyFindings = dynamoDbaAdviseCapacity(healthy);
        QCOMPARE(int(healthyFindings.size()), 1);
        QCOMPARE(healthyFindings.at(0).severity, QStringLiteral("info"));

        DynamoDbaBillingSwitchSpec bill;
        bill.tableName = QStringLiteral("orders");
        bill.targetMode = QStringLiteral("PROVISIONED");
        bill.readCapacityUnits = 30;
        bill.writeCapacityUnits = 20;
        QVERIFY(dynamoDbaBuildBillingModeCli(bill, QStringLiteral("eu-west-1")).contains(QStringLiteral("PROVISIONED")));

        QVERIFY(dynamoDbaBuildTtlCli(QStringLiteral("orders"), QStringLiteral("ttl"), true, QStringLiteral("us-east-1"))
                    .contains(QStringLiteral("update-time-to-live")));
        QVERIFY(dynamoDbaBuildStreamsCli(QStringLiteral("orders"), true, QStringLiteral("NEW_IMAGE"), QStringLiteral("us-east-1"))
                    .contains(QStringLiteral("NEW_IMAGE")));
        QVERIFY(dynamoDbaBuildPitrCli(QStringLiteral("orders"), true, QStringLiteral("us-east-1"))
                    .contains(QStringLiteral("update-continuous-backups")));
        QVERIFY(dynamoDbaBuildCreateBackupCli(QStringLiteral("orders"), QStringLiteral("bak-01"), QStringLiteral("us-east-1"))
                    .contains(QStringLiteral("create-backup")));
        QVERIFY(dynamoDbaBuildRestoreBackupCli(QStringLiteral("orders-restored"), QStringLiteral("arn:aws:dynamodb:us-east-1:1:table/orders/backup/1"), QStringLiteral("us-east-1"))
                    .contains(QStringLiteral("restore-table-from-backup")));
        QVERIFY(dynamoDbaBuildGlobalTableReplicaCli(QStringLiteral("orders"), QStringLiteral("ap-northeast-1"), true, QStringLiteral("us-east-1"))
                    .contains(QStringLiteral("replica-updates")));
        QVERIFY(!dynamoDbaGlobalTableTips().isEmpty());
    }

    void dialogOffscreenAndThemeRefresh() {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::DynamoDb;
        profile.name = QStringLiteral("Prod Dynamo");
        profile.database = QStringLiteral("us-east-1");
        profile.host = QStringLiteral("dynamodb.us-east-1.amazonaws.com");

        auto *dlg = new ui::DynamoDbToolsDialog(profile, nullptr, 1, QStringLiteral("orders"));
        dlg->show();
        QCOMPARE(dlg->currentPageIndex(), 1);

        dlg->setTableFormValues(QStringLiteral("orders"), QStringLiteral("pk"), QStringLiteral("S"),
                                QStringLiteral("sk"), QStringLiteral("N"), QStringLiteral("PAY_PER_REQUEST"), true);
        dlg->setQueryFormValues(QStringLiteral("orders"), QStringLiteral("gsi_status"),
                                QStringLiteral("pk"), QStringLiteral("USER#1"),
                                QStringLiteral("sk"), QStringLiteral("begins_with"), QStringLiteral("2026"));
        dlg->setItemFormValues(QStringLiteral("orders"), QStringLiteral("tid-1"),
                               QStringLiteral("{\"pk\":{\"S\":\"1\"}}"),
                               QStringLiteral("{\"pk\":{\"S\":\"1\"}}"),
                               QStringLiteral("{\"pk\":{\"S\":\"1\"},\"v\":{\"S\":\"ok\"}}"),
                               QStringLiteral("orders"));

        dlg->switchToPage(0);
        QCOMPARE(dlg->currentPageIndex(), 0);
        dlg->previewCreateTableCommand();
        dlg->previewCreateTableCli();
        dlg->switchToPage(1);
        dlg->previewQueryCommand();
        dlg->previewScanCommand();
        dlg->switchToPage(2);
        dlg->previewGetItemCommand();
        dlg->previewUpdateItemCommand();
        dlg->switchToPage(3);
        dlg->previewBillingModeCli();
        dlg->previewTtlCli();
        dlg->previewStreamsCli();
        dlg->previewPitrCli();
        dlg->previewCreateBackupCli();
        dlg->runCapacityAdvisor();

        const QString log = dlg->consoleText();
        QVERIFY(log.contains(QStringLiteral("createTable")));
        QVERIFY(log.contains(QStringLiteral("update-time-to-live")));
        QVERIFY(log.contains(QStringLiteral("update-continuous-backups")));
        QVERIFY(log.contains(QStringLiteral("create-backup")));

        auto *advisorTable = dlg->findChild<QTableWidget *>(QStringLiteral("dynamoDbaAdvisorTable"));
        QVERIFY(advisorTable != nullptr);
        QVERIFY(advisorTable->rowCount() >= 1);

        for (const QString &themeId : QStringList{QStringLiteral("light"), QStringLiteral("dark"),
                                                  QStringLiteral("light-yellow"), QStringLiteral("light-green")}) {
            quesail::setCurrentThemeId(themeId);
            dlg->refreshThemeStyles();
        }
        dlg->close();
        QApplication::processEvents();
    }
};

QTEST_MAIN(DynamoDbDbaTest)
#include "dynamodb_dba_test.moc"
