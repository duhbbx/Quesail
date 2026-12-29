// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/referential_subset.hpp"

#include "quesail/database.hpp"
#include "quesail/er_model.hpp"

#include <QFile>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QtTest>

using quesail::ConnectionProfile;
using quesail::Database;
using quesail::DatabaseKind;
using quesail::QueryLimits;
using quesail::SubsetColumnMaskRule;
using quesail::SubsetDirection;
using quesail::SubsetExtractionConfig;
using quesail::SubsetMaskStrategy;
using quesail::TableColumn;
using quesail::TableDefinition;
using quesail::TableObject;
using quesail::TableObjectKind;

namespace {

TableColumn makeCol(const QString &name, const QString &type, int pk = 0, bool nullable = true) {
    TableColumn c;
    c.name = name;
    c.type = type;
    c.primaryKey = pk;
    c.nullable = (pk > 0) ? false : nullable;
    return c;
}

TableObject makeFk(const QString &name,
                   const QString &childCol,
                   const QString &refSchema,
                   const QString &refTable,
                   const QString &refCol) {
    TableObject fk;
    fk.kind = TableObjectKind::ForeignKey;
    fk.name = name;
    fk.columns = QStringList{childCol};
    fk.referenceSchema = refSchema;
    fk.referenceTable = refTable;
    fk.referenceColumns = QStringList{refCol};
    return fk;
}

TableDefinition makeTable(const QString &schema, const QString &name) {
    TableDefinition t;
    t.node.kind = QStringLiteral("table");
    t.node.schema = schema;
    t.node.name = name;
    t.node.object = name;
    t.detailsLoaded = true;
    return t;
}

int indexOfTableInPlan(const quesail::SubsetPlan &plan, const QString &name) {
    for (int i = 0; i < plan.orderedEntries.size(); ++i) {
        if (plan.orderedEntries.at(i).table == name)
            return i;
    }
    return -1;
}

bool isValidChinaIdCardMod112(const QString &id) {
    if (id.size() != 18)
        return false;
    static const int kWeights[17] = {7, 9, 10, 5, 8, 4, 2, 1, 6, 3, 7, 9, 10, 5, 8, 4, 2};
    static const char kCheckMap[12] = "10X98765432";
    int sum = 0;
    for (int i = 0; i < 17; ++i) {
        if (!id.at(i).isDigit())
            return false;
        sum += (id.at(i).unicode() - '0') * kWeights[i];
    }
    const QChar expected = QLatin1Char(kCheckMap[sum % 11]);
    return id.at(17).toUpper() == expected;
}

bool isValidLuhn(const QString &digits) {
    if (digits.isEmpty())
        return false;
    int sum = 0;
    bool doubleDigit = false;
    for (int i = digits.size() - 1; i >= 0; --i) {
        if (!digits.at(i).isDigit())
            return false;
        int d = digits.at(i).unicode() - '0';
        if (doubleDigit) {
            d *= 2;
            if (d > 9)
                d -= 9;
        }
        sum += d;
        doubleDigit = !doubleDigit;
    }
    return (sum % 10) == 0;
}

void execOrFail(Database &db, const QString &sql) {
    const auto res = db.executeDefinition(sql, QueryLimits::forDdl(), quesail::cancellation());
    if (!res.error.isEmpty())
        QFAIL(qPrintable(QStringLiteral("SQL failed: %1\n%2").arg(res.error, sql)));
}

qint64 scalarCount(Database &db, const QString &sql) {
    const auto res = db.execute(sql, QueryLimits::forMetadata(10), quesail::cancellation());
    if (!res.error.isEmpty() || res.rows.isEmpty() || res.rows.first().isEmpty())
        return -1;
    return res.rows.first().first().toLongLong();
}

} // namespace

class ReferentialSubsetTest : public QObject {
    Q_OBJECT

private slots:
    void bfsPlanAndTopologicalOrder() {
        TableDefinition users = makeTable(QStringLiteral("main"), QStringLiteral("users"));
        users.columns.append(makeCol(QStringLiteral("id"), QStringLiteral("INTEGER"), 1));
        users.columns.append(makeCol(QStringLiteral("email"), QStringLiteral("TEXT")));

        TableDefinition products = makeTable(QStringLiteral("main"), QStringLiteral("products"));
        products.columns.append(makeCol(QStringLiteral("id"), QStringLiteral("INTEGER"), 1));
        products.columns.append(makeCol(QStringLiteral("title"), QStringLiteral("TEXT")));

        TableDefinition orders = makeTable(QStringLiteral("main"), QStringLiteral("orders"));
        orders.columns.append(makeCol(QStringLiteral("id"), QStringLiteral("INTEGER"), 1));
        orders.columns.append(makeCol(QStringLiteral("user_id"), QStringLiteral("INTEGER"), 0, false));
        orders.objects.append(makeFk(QStringLiteral("fk_orders_user"),
                                     QStringLiteral("user_id"),
                                     QStringLiteral("main"),
                                     QStringLiteral("users"),
                                     QStringLiteral("id")));

        TableDefinition orderItems = makeTable(QStringLiteral("main"), QStringLiteral("order_items"));
        orderItems.columns.append(makeCol(QStringLiteral("id"), QStringLiteral("INTEGER"), 1));
        orderItems.columns.append(makeCol(QStringLiteral("order_id"), QStringLiteral("INTEGER"), 0, false));
        orderItems.columns.append(makeCol(QStringLiteral("product_id"), QStringLiteral("INTEGER"), 0, false));
        orderItems.objects.append(makeFk(QStringLiteral("fk_items_order"),
                                         QStringLiteral("order_id"),
                                         QStringLiteral("main"),
                                         QStringLiteral("orders"),
                                         QStringLiteral("id")));
        orderItems.objects.append(makeFk(QStringLiteral("fk_items_product"),
                                         QStringLiteral("product_id"),
                                         QStringLiteral("main"),
                                         QStringLiteral("products"),
                                         QStringLiteral("id")));

        const QVector<TableDefinition> tables{users, products, orders, orderItems};

        SubsetExtractionConfig cfg;
        cfg.seedSchema = QStringLiteral("main");
        cfg.seedTable = QStringLiteral("orders");
        cfg.pullParents = true;
        cfg.pullChildren = true;
        cfg.maxDepth = 1; // Must STILL pull transitive parent `products`!

        const quesail::SubsetPlan plan = quesail::planReferentialSubset(tables, cfg);
        QCOMPARE(plan.orderedEntries.size(), 4);
        QVERIFY(plan.cyclicTables.isEmpty());

        const int usersIdx = indexOfTableInPlan(plan, QStringLiteral("users"));
        const int productsIdx = indexOfTableInPlan(plan, QStringLiteral("products"));
        const int ordersIdx = indexOfTableInPlan(plan, QStringLiteral("orders"));
        const int itemsIdx = indexOfTableInPlan(plan, QStringLiteral("order_items"));

        QVERIFY(usersIdx >= 0);
        QVERIFY(productsIdx >= 0);
        QVERIFY(ordersIdx >= 0);
        QVERIFY(itemsIdx >= 0);

        QCOMPARE(plan.orderedEntries.at(usersIdx).direction, SubsetDirection::Parent);
        QCOMPARE(plan.orderedEntries.at(productsIdx).direction, SubsetDirection::Parent);
        QCOMPARE(plan.orderedEntries.at(ordersIdx).direction, SubsetDirection::Seed);
        QCOMPARE(plan.orderedEntries.at(itemsIdx).direction, SubsetDirection::Child);

        QVERIFY(usersIdx < ordersIdx);
        QVERIFY(ordersIdx < itemsIdx);
        QVERIFY(productsIdx < itemsIdx);
    }

    void cycleDetectionWarnsClearly() {
        TableDefinition a = makeTable(QStringLiteral("main"), QStringLiteral("node_a"));
        a.columns.append(makeCol(QStringLiteral("id"), QStringLiteral("INTEGER"), 1));
        a.columns.append(makeCol(QStringLiteral("b_id"), QStringLiteral("INTEGER")));
        a.objects.append(makeFk(QStringLiteral("fk_a_b"),
                                QStringLiteral("b_id"),
                                QStringLiteral("main"),
                                QStringLiteral("node_b"),
                                QStringLiteral("id")));

        TableDefinition b = makeTable(QStringLiteral("main"), QStringLiteral("node_b"));
        b.columns.append(makeCol(QStringLiteral("id"), QStringLiteral("INTEGER"), 1));
        b.columns.append(makeCol(QStringLiteral("a_id"), QStringLiteral("INTEGER")));
        b.objects.append(makeFk(QStringLiteral("fk_b_a"),
                                QStringLiteral("a_id"),
                                QStringLiteral("main"),
                                QStringLiteral("node_a"),
                                QStringLiteral("id")));

        SubsetExtractionConfig cfg;
        cfg.seedSchema = QStringLiteral("main");
        cfg.seedTable = QStringLiteral("node_a");
        const auto plan = quesail::planReferentialSubset(QVector<TableDefinition>{a, b}, cfg);

        QCOMPARE(plan.orderedEntries.size(), 2);
        QCOMPARE(plan.cyclicTables.size(), 2);
        QVERIFY(!plan.warnings.isEmpty());
    }

    void deterministicMaskingProperties() {
        const QString salt1 = QStringLiteral("salt-alpha");
        const QString salt2 = QStringLiteral("salt-beta");

        // NULL and empty strings preserved
        QVERIFY(quesail::deterministicMaskValue(QVariant(), SubsetMaskStrategy::DeterministicPhone, salt1).isNull());
        QCOMPARE(quesail::deterministicMaskValue(QStringLiteral(""), SubsetMaskStrategy::DeterministicEmail, salt1).toString(),
                 QStringLiteral(""));

        // Phone
        const QString p1 = quesail::deterministicMaskValue(QStringLiteral("13800138000"),
                                                           SubsetMaskStrategy::DeterministicPhone, salt1).toString();
        const QString p1Repeat = quesail::deterministicMaskValue(QStringLiteral("13800138000"),
                                                                 SubsetMaskStrategy::DeterministicPhone, salt1).toString();
        const QString p2 = quesail::deterministicMaskValue(QStringLiteral("13800138000"),
                                                           SubsetMaskStrategy::DeterministicPhone, salt2).toString();
        QCOMPARE(p1, p1Repeat);
        QVERIFY(p1 != p2);
        QVERIFY(QRegularExpression(QStringLiteral("^1\\d{10}$")).match(p1).hasMatch());

        // ID Card (MOD 11-2)
        const QString id1 = quesail::deterministicMaskValue(QStringLiteral("110101199001011234"),
                                                            SubsetMaskStrategy::DeterministicIdCard, salt1).toString();
        QCOMPARE(id1.size(), 18);
        QVERIFY(isValidChinaIdCardMod112(id1));

        // Bank Card (Luhn)
        const QString card1 = quesail::deterministicMaskValue(QStringLiteral("6222021234567890123"),
                                                              SubsetMaskStrategy::DeterministicBankCard, salt1).toString();
        QCOMPARE(card1.size(), 16);
        QVERIFY(isValidLuhn(card1));

        // Email
        const QString mail1 = quesail::deterministicMaskValue(QStringLiteral("alice@example.org"),
                                                              SubsetMaskStrategy::DeterministicEmail, salt1).toString();
        QVERIFY(QRegularExpression(QStringLiteral("^user_[0-9a-f]{8}@masked\\.example$")).match(mail1).hasMatch());

        // Name / Secret / HashToken
        const QString name1 = quesail::deterministicMaskValue(QStringLiteral("张三"),
                                                              SubsetMaskStrategy::DeterministicName, salt1).toString();
        QVERIFY(!name1.isEmpty());
        QVERIFY(name1 != QStringLiteral("张三"));

        const QString secret1 = quesail::deterministicMaskValue(QStringLiteral("top-secret-key"),
                                                                SubsetMaskStrategy::DeterministicSecret, salt1).toString();
        QVERIFY(secret1.startsWith(QStringLiteral("redacted_")));

        const QString tok1 = quesail::deterministicMaskValue(QStringLiteral("ref-123"),
                                                             SubsetMaskStrategy::HashToken, salt1).toString();
        QVERIFY(tok1.startsWith(QStringLiteral("tok_")));
    }

    void autoDetectionReusesPiiPatterns() {
        TableDefinition t = makeTable(QStringLiteral("main"), QStringLiteral("customers"));
        t.columns.append(makeCol(QStringLiteral("id"), QStringLiteral("INTEGER"), 1));
        t.columns.append(makeCol(QStringLiteral("mobile"), QStringLiteral("TEXT")));
        t.columns.append(makeCol(QStringLiteral("id_card"), QStringLiteral("TEXT")));
        t.columns.append(makeCol(QStringLiteral("email"), QStringLiteral("TEXT")));
        t.columns.append(makeCol(QStringLiteral("bank_card"), QStringLiteral("TEXT")));
        t.columns.append(makeCol(QStringLiteral("password"), QStringLiteral("TEXT")));
        t.columns.append(makeCol(QStringLiteral("real_name"), QStringLiteral("TEXT")));
        t.columns.append(makeCol(QStringLiteral("created_at"), QStringLiteral("TEXT")));

        const auto rules = quesail::detectDefaultSubsetMaskRules(QVector<TableDefinition>{t});
        QHash<QString, SubsetMaskStrategy> byCol;
        for (const auto &r : rules)
            byCol.insert(r.column, r.strategy);

        QCOMPARE(byCol.value(QStringLiteral("mobile")), SubsetMaskStrategy::DeterministicPhone);
        QCOMPARE(byCol.value(QStringLiteral("id_card")), SubsetMaskStrategy::DeterministicIdCard);
        QCOMPARE(byCol.value(QStringLiteral("email")), SubsetMaskStrategy::DeterministicEmail);
        QCOMPARE(byCol.value(QStringLiteral("bank_card")), SubsetMaskStrategy::DeterministicBankCard);
        QCOMPARE(byCol.value(QStringLiteral("password")), SubsetMaskStrategy::DeterministicSecret);
        QCOMPARE(byCol.value(QStringLiteral("real_name")), SubsetMaskStrategy::DeterministicName);
        QVERIFY(!byCol.contains(QStringLiteral("created_at")));
    }

    void endToEndSqliteSubsetAndCrossTableJoinConsistency() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString srcPath = tempDir.filePath(QStringLiteral("source.db"));
        const QString dstPath = tempDir.filePath(QStringLiteral("target.db"));
        const QString sqlPath = tempDir.filePath(QStringLiteral("subset.sql"));

        ConnectionProfile srcProfile;
        srcProfile.driver = DatabaseKind::SQLite;
        srcProfile.database = srcPath;
        srcProfile.name = QStringLiteral("src-sqlite");

        {
            QFile touch(srcPath);
            QVERIFY(touch.open(QIODevice::WriteOnly));
            touch.close();

            auto srcDb = quesail::connectDatabase(srcProfile);
            QVERIFY(srcDb != nullptr);

            execOrFail(*srcDb, QStringLiteral("PRAGMA foreign_keys = ON;"));
            execOrFail(*srcDb, QStringLiteral(
                "CREATE TABLE users ("
                "  id INTEGER PRIMARY KEY,"
                "  email TEXT NOT NULL,"
                "  mobile TEXT NOT NULL,"
                "  id_card TEXT,"
                "  bank_card TEXT"
                ");"));
            execOrFail(*srcDb, QStringLiteral(
                "CREATE TABLE products ("
                "  id INTEGER PRIMARY KEY,"
                "  title TEXT NOT NULL"
                ");"));
            execOrFail(*srcDb, QStringLiteral(
                "CREATE TABLE orders ("
                "  id INTEGER PRIMARY KEY,"
                "  user_id INTEGER NOT NULL,"
                "  user_email TEXT NOT NULL,"
                "  shipping_phone TEXT NOT NULL,"
                "  FOREIGN KEY (user_id) REFERENCES users(id)"
                ");"));
            execOrFail(*srcDb, QStringLiteral(
                "CREATE TABLE order_items ("
                "  id INTEGER PRIMARY KEY,"
                "  order_id INTEGER NOT NULL,"
                "  product_id INTEGER NOT NULL,"
                "  qty INTEGER NOT NULL,"
                "  FOREIGN KEY (order_id) REFERENCES orders(id),"
                "  FOREIGN KEY (product_id) REFERENCES products(id)"
                ");"));

            // Synthetic test PII fixtures (not real people)
            execOrFail(*srcDb, QStringLiteral(
                "INSERT INTO users (id, email, mobile, id_card, bank_card) VALUES "
                "(1, 'alice.test@example.org', '13800001111', '110101199001011234', '6222020200012345678'),"
                "(2, 'bob.test@example.org',   '13900002222', '310101199202025678', '6222020200098765432');"));
            execOrFail(*srcDb, QStringLiteral(
                "INSERT INTO products (id, title) VALUES (10, 'Widget A'), (20, 'Widget B');"));
            execOrFail(*srcDb, QStringLiteral(
                "INSERT INTO orders (id, user_id, user_email, shipping_phone) VALUES "
                "(1, 1, 'alice.test@example.org', '13800001111'),"
                "(2, 2, 'bob.test@example.org',   '13900002222');"));
            execOrFail(*srcDb, QStringLiteral(
                "INSERT INTO order_items (id, order_id, product_id, qty) VALUES "
                "(101, 1, 10, 2),"
                "(102, 1, 10, 3),"
                "(103, 2, 20, 1);"));

            // Reverse schema using ER reverse engineering
            quesail::er::ImportOptions opts;
            opts.schema = QStringLiteral("main");
            opts.includeViews = false;
            const auto imported = quesail::er::reverse(*srcDb, srcProfile, opts, quesail::cancellation());
            QVector<TableDefinition> tables;
            for (const auto &ent : imported.project.entities) {
                if (!ent.removed)
                    tables.append(ent.table);
            }
            QCOMPARE(tables.size(), 4);

            SubsetExtractionConfig cfg;
            cfg.seedSchema = QStringLiteral("main");
            cfg.seedTable = QStringLiteral("orders");
            cfg.seedWhere = QStringLiteral("id = 1");
            cfg.pullParents = true;
            cfg.pullChildren = true;
            cfg.deterministicSalt = QStringLiteral("test-salt-2026");
            cfg.targetSqlitePath = dstPath;
            cfg.exportSqlPath = sqlPath;
            cfg.maskRules = QVector<SubsetColumnMaskRule>{
                SubsetColumnMaskRule{QStringLiteral("main"), QStringLiteral("users"), QStringLiteral("email"), SubsetMaskStrategy::DeterministicEmail},
                SubsetColumnMaskRule{QStringLiteral("main"), QStringLiteral("orders"), QStringLiteral("user_email"), SubsetMaskStrategy::DeterministicEmail},
                SubsetColumnMaskRule{QStringLiteral("main"), QStringLiteral("users"), QStringLiteral("mobile"), SubsetMaskStrategy::DeterministicPhone},
                SubsetColumnMaskRule{QStringLiteral("main"), QStringLiteral("orders"), QStringLiteral("shipping_phone"), SubsetMaskStrategy::DeterministicPhone},
                SubsetColumnMaskRule{QStringLiteral("main"), QStringLiteral("users"), QStringLiteral("id_card"), SubsetMaskStrategy::DeterministicIdCard},
                SubsetColumnMaskRule{QStringLiteral("main"), QStringLiteral("users"), QStringLiteral("bank_card"), SubsetMaskStrategy::DeterministicBankCard},
            };

            const auto report = quesail::runReferentialSubset(
                *srcDb, srcProfile, tables, cfg, quesail::cancellation());

            QVERIFY2(report.error.isEmpty(), qPrintable(report.error));
            QVERIFY(!report.cancelled);
            QVERIFY(report.fkCheckPassed);
            QVERIFY(report.fkViolations.isEmpty());
            QCOMPARE(report.totalRowsExtracted, qint64(5)); // 1 user + 1 product + 1 order + 2 order_items
            QVERIFY(report.maskedCells >= 6);

            // Raw PII must NOT appear in exported SQL
            QVERIFY(!report.exportedSql.contains(QStringLiteral("alice.test@example.org")));
            QVERIFY(!report.exportedSql.contains(QStringLiteral("13800001111")));
            QVERIFY(!report.exportedSql.contains(QStringLiteral("110101199001011234")));
            QVERIFY(!report.exportedSql.contains(QStringLiteral("6222020200012345678")));
            QVERIFY(QFile::exists(sqlPath));
        }

        // Inspect target SQLite DB directly
        ConnectionProfile dstProfile;
        dstProfile.driver = DatabaseKind::SQLite;
        dstProfile.database = dstPath;
        auto dstDb = quesail::connectDatabase(dstProfile);
        QVERIFY(dstDb != nullptr);

        QCOMPARE(scalarCount(*dstDb, QStringLiteral("SELECT COUNT(*) FROM users;")), qint64(1));
        QCOMPARE(scalarCount(*dstDb, QStringLiteral("SELECT COUNT(*) FROM products;")), qint64(1));
        QCOMPARE(scalarCount(*dstDb, QStringLiteral("SELECT COUNT(*) FROM orders;")), qint64(1));
        QCOMPARE(scalarCount(*dstDb, QStringLiteral("SELECT COUNT(*) FROM order_items;")), qint64(2));

        // Independent PRAGMA foreign_key_check must return 0 violations
        const auto fkCheck = dstDb->execute(
            QStringLiteral("PRAGMA foreign_key_check;"), QueryLimits::forMetadata(100), quesail::cancellation());
        QVERIFY(fkCheck.error.isEmpty());
        QCOMPARE(fkCheck.rows.size(), 0);

        // Raw PII must NOT exist in target DB
        QCOMPARE(scalarCount(*dstDb, QStringLiteral("SELECT COUNT(*) FROM users WHERE email = 'alice.test@example.org';")), qint64(0));
        QCOMPARE(scalarCount(*dstDb, QStringLiteral("SELECT COUNT(*) FROM users WHERE mobile = '13800001111';")), qint64(0));
        QCOMPARE(scalarCount(*dstDb, QStringLiteral("SELECT COUNT(*) FROM users WHERE id_card = '110101199001011234';")), qint64(0));
        QCOMPARE(scalarCount(*dstDb, QStringLiteral("SELECT COUNT(*) FROM users WHERE bank_card = '6222020200012345678';")), qint64(0));

        // Cross-table JOIN on masked email AND masked phone MUST still match!
        QCOMPARE(scalarCount(*dstDb, QStringLiteral(
            "SELECT COUNT(*) FROM orders o "
            "JOIN users u ON o.user_email = u.email AND o.shipping_phone = u.mobile;")),
            qint64(1));
    }
};

QTEST_MAIN(ReferentialSubsetTest)
#include "referential_subset_test.moc"
