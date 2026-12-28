// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "data_transfer_batch_meta.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/database.hpp"
#include "quesail/er_model.hpp"

#include <QStringList>
#include <QTest>
#include <QVariant>
#include <functional>

using namespace quesail;

namespace {

QueryResult makeResult(const QStringList &columns, const QVector<QVector<QVariant>> &rows) {
    QueryResult res;
    res.columns = columns;
    res.rows = rows;
    return res;
}

struct MockErDb final : Database {
    QString version;
    QStringList queries;
    int metadataCalls = 0;
    std::function<QueryResult(const QString &)> handler;

    QString serverVersion() override { return version; }
    QStringList tables() override { return {}; }
    QueryResult execute(const QString &sql, QueryLimits, const Cancellation &) override {
        queries.push_back(sql);
        if (handler)
            return handler(sql);
        return {};
    }
    QueryResult executeBound(const QString &sql, const QVector<QVariant> &,
                             QueryLimits lim, const Cancellation &cancel) override {
        return execute(sql, lim, cancel);
    }
    QueryResult jdbcMetadata(JdbcMetadata, const QString &, const QString &,
                             QueryLimits, const Cancellation &) override {
        ++metadataCalls;
        return {};
    }
};

} // namespace

class ErReverseDamengBatchTest final : public QObject {
    Q_OBJECT

private slots:
    void damengErReverseUsesBatchedQueries() {
        MockErDb db;
        db.version = QStringLiteral("8.1");
        constexpr int kTables = 15;
        db.handler = [&](const QString &sql) {
            if (sql.contains(QStringLiteral("FROM SYS.ALL_OBJECTS t"))) {
                QVector<QVector<QVariant>> rows;
                for (int i = 0; i < kTables; ++i)
                    rows.push_back({QStringLiteral("T_%1").arg(i), 0, QVariant(), QStringLiteral("表%1").arg(i)});
                return makeResult(QStringList{QStringLiteral("N"), QStringLiteral("V"), QStringLiteral("B"), QStringLiteral("C")}, rows);
            }
            if (sql.contains(QStringLiteral("FROM SYS.ALL_TAB_COLUMNS a"))) {
                QVector<QVector<QVariant>> rows;
                for (int i = 0; i < kTables; ++i) {
                    const QString t = QStringLiteral("T_%1").arg(i);
                    rows.push_back({t, QStringLiteral("ID"), QStringLiteral("INT"), 0, QVariant(), 1, QString{}, QString{}, 0, QString{}, QString{}, QStringLiteral("PK_%1").arg(i)});
                    rows.push_back({t, QStringLiteral("NAME"), QStringLiteral("VARCHAR(64)"), 1, QVariant(), QVariant(), QString{}, QString{}, 0, QString{}, QString{}, QString{}});
                }
                return makeResult(QStringList{QStringLiteral("T")}, rows);
            }
            if (sql.contains(QStringLiteral("FROM SYS.VSYSCOLUMNCOMMENTS"))) {
                return makeResult(QStringList{QStringLiteral("T"), QStringLiteral("C"), QStringLiteral("M")}, {
                    {QStringLiteral("T_0"), QStringLiteral("ID"), QStringLiteral("主键编号")},
                });
            }
            if (sql.contains(QStringLiteral("BITAND(c.INFO2,1)=1"))) {
                return makeResult(QStringList{QStringLiteral("T"), QStringLiteral("C")}, {
                    {QStringLiteral("T_0"), QStringLiteral("ID")},
                });
            }
            if (sql.contains(QStringLiteral("AND c.CONSTRAINT_TYPE='R'"))) {
                return makeResult(QStringList{QStringLiteral("T")}, {
                    {QStringLiteral("T_1"), QStringLiteral("FK_T1_T0"), QStringLiteral("ID"), QStringLiteral("SYSDBA"),
                     QStringLiteral("T_0"), QStringLiteral("ID"), QStringLiteral("CASCADE"), QStringLiteral("NO ACTION"), 1, 0, 0},
                });
            }
            if (sql.contains(QStringLiteral("FROM SYS.ALL_INDEXES i"))) {
                return makeResult(QStringList{QStringLiteral("T")}, {
                    {QStringLiteral("T_0"), QStringLiteral("IDX_T0_NAME"), 0, 0, QStringLiteral("NAME"), 0, 0, QString{}},
                });
            }
            if (sql.contains(QStringLiteral("AND CONSTRAINT_TYPE='C'"))) {
                return makeResult(QStringList{QStringLiteral("T")}, {
                    {QStringLiteral("T_0"), QStringLiteral("SYS_C001"), QStringLiteral("\"ID\" IS NOT NULL"), 1, QStringLiteral("GENERATED NAME")},
                    {QStringLiteral("T_0"), QStringLiteral("CK_POS"), QStringLiteral("ID > 0"), 1, QStringLiteral("USER NAME")},
                });
            }
            return makeResult(QStringList{}, {});
        };

        ConnectionProfile p;
        p.driver = DatabaseKind::Dameng;
        er::ImportOptions opts;
        opts.schema = QStringLiteral("SYSDBA");
        opts.includeViews = false;

        const auto res = er::reverse(db, p, opts, cancellation());
        QCOMPARE(db.metadataCalls, 0);
        QCOMPARE(int(res.project.entities.size()), kTables);
        QVERIFY(int(db.queries.size()) <= 8);

        const auto &t0 = res.project.entities[0].table;
        QCOMPARE(t0.node.object, QStringLiteral("T_0"));
        QCOMPARE(t0.comment, QStringLiteral("表0"));
        QCOMPARE(int(t0.columns.size()), 2);
        QCOMPARE(t0.columns[0].primaryKey, 1);
        QVERIFY(t0.columns[0].autoIncrement);
        QCOMPARE(t0.columns[0].comment, QStringLiteral("主键编号"));

        int checkCount = 0;
        int indexCount = 0;
        for (const auto &obj : t0.objects) {
            if (obj.kind == TableObjectKind::Check) {
                ++checkCount;
                QCOMPARE(obj.name, QStringLiteral("CK_POS"));
            } else if (obj.kind == TableObjectKind::Index) {
                ++indexCount;
                QCOMPARE(obj.name, QStringLiteral("IDX_T0_NAME"));
            }
        }
        QCOMPARE(checkCount, 1);
        QCOMPARE(indexCount, 1);

        const auto &t1 = res.project.entities[1].table;
        bool foundFk = false;
        for (const auto &obj : t1.objects) {
            if (obj.kind == TableObjectKind::ForeignKey && obj.name == QStringLiteral("FK_T1_T0"))
                foundFk = (obj.referenceTable == QStringLiteral("T_0"));
        }
        QVERIFY(foundFk);
    }

    void damengErReverseFallbackWhenVSysCommentsDenied() {
        MockErDb db;
        db.version = QStringLiteral("8.1");
        db.handler = [&](const QString &sql) {
            if (sql.contains(QStringLiteral("FROM SYS.ALL_OBJECTS t"))) {
                return makeResult(QStringList{QStringLiteral("N")}, {
                    {QStringLiteral("USERS"), 0, QVariant(), QStringLiteral("用户")},
                });
            }
            if (sql.contains(QStringLiteral("FROM SYS.ALL_TAB_COLUMNS a"))) {
                return makeResult(QStringList{QStringLiteral("T")}, {
                    {QStringLiteral("USERS"), QStringLiteral("ID"), QStringLiteral("INT"), 0, QVariant(), 1, QString{}, QString{}, 0, QStringLiteral("来自ALL_COL_COMMENTS"), QString{}, QStringLiteral("PK_U")},
                });
            }
            if (sql.contains(QStringLiteral("VSYSCOLUMNCOMMENTS")) || sql.contains(QStringLiteral("SYS.SYSCOLUMNS"))) {
                QueryResult err;
                err.error = QStringLiteral("permission denied");
                return err;
            }
            return makeResult(QStringList{}, {});
        };

        ConnectionProfile p;
        p.driver = DatabaseKind::Dameng;
        er::ImportOptions opts;
        opts.schema = QStringLiteral("SYSDBA");
        opts.includeViews = false;

        const auto res = er::reverse(db, p, opts, cancellation());
        QCOMPARE(int(res.project.entities.size()), 1);
        QCOMPARE(res.project.entities[0].table.columns[0].comment, QStringLiteral("来自ALL_COL_COMMENTS"));
    }

    void dataTransferPrefetchUsesErReverseBatch() {
        MockErDb db;
        db.version = QStringLiteral("8.1");
        QVector<CatalogNode> targets;
        for (int i = 0; i < 8; ++i) {
            CatalogNode n;
            n.kind = QStringLiteral("table");
            n.schema = QStringLiteral("SYSDBA");
            n.object = n.name = QStringLiteral("T_%1").arg(i);
            targets.push_back(n);
        }
        db.handler = [&](const QString &sql) {
            if (sql.contains(QStringLiteral("FROM SYS.ALL_OBJECTS t"))) {
                QVector<QVector<QVariant>> rows;
                for (int i = 0; i < 8; ++i)
                    rows.push_back({QStringLiteral("T_%1").arg(i), 0, QVariant(), QString{}});
                return makeResult(QStringList{QStringLiteral("N")}, rows);
            }
            if (sql.contains(QStringLiteral("FROM SYS.ALL_TAB_COLUMNS a"))) {
                QVector<QVector<QVariant>> rows;
                for (int i = 0; i < 8; ++i)
                    rows.push_back({QStringLiteral("T_%1").arg(i), QStringLiteral("ID"), QStringLiteral("INT"), 0, QVariant(), 1, QString{}, QString{}, 0, QString{}, QString{}, QStringLiteral("PK")});
                return makeResult(QStringList{QStringLiteral("T")}, rows);
            }
            return makeResult(QStringList{}, {});
        };

        ConnectionProfile p;
        p.driver = DatabaseKind::Dameng;
        QStringList warnings;
        const auto defs = readTransferSourceTables(db, p, QStringLiteral("SYSDBA"), targets, cancellation(), warnings);
        QCOMPARE(int(defs.size()), 8);
        QCOMPARE(db.metadataCalls, 0);
        QVERIFY(warnings.isEmpty());
        QVERIFY(int(db.queries.size()) <= 8);
    }
};

QTEST_MAIN(ErReverseDamengBatchTest)
#include "er_reverse_dameng_batch_test.moc"
