// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "collector.hpp"
#include "jdbc_bridge.hpp"
#include "quesail/sql.hpp"

#include <QTest>
#include <cstdint>
#include <stdexcept>
#include <string_view>

using namespace quesail;

namespace {

template <typename Fn>
bool throwsRuntimeError(const Fn& fn) {
    try {
        fn();
        return false;
    } catch (const std::runtime_error&) {
        return true;
    }
}

void verifyBothAccept(const QString& sqlText, sql::Dialect dialect, bool definitionMode) {
    try {
        validateJdbcStatement(sqlText, dialect, definitionMode);
    } catch (const std::exception& e) {
        QFAIL(qPrintable(QStringLiteral("validateJdbcStatement rejected valid batch: %1").arg(QString::fromUtf8(e.what()))));
    }
    try {
        native::validate(sqlText, dialect, definitionMode);
    } catch (const std::exception& e) {
        QFAIL(qPrintable(QStringLiteral("native::validate rejected valid batch: %1").arg(QString::fromUtf8(e.what()))));
    }
}

void verifyBothReject(const QString& sqlText, sql::Dialect dialect, bool definitionMode) {
    QVERIFY2(throwsRuntimeError([&] { validateJdbcStatement(sqlText, dialect, definitionMode); }),
             "validateJdbcStatement should reject this input");
    QVERIFY2(throwsRuntimeError([&] { native::validate(sqlText, dialect, definitionMode); }),
             "native::validate should reject this input");
}

} // namespace

class JdbcSqlServerBatchValidationTest final : public QObject {
    Q_OBJECT

private slots:
    void ifObjectIdDropTableBatchMatchesOdbc() {
        const QString script = QStringLiteral(
            "/* ============================================================\n"
            "   第一部分：基础依赖表结构（SQL Server / T-SQL）\n"
            "   建表顺序：ESOMASTER -> ESOITEM / EINVOICE -> EINVOICEITEM / EINVOICEPAYLIST\n"
            "   为保证可重复执行，先按反向依赖删表\n"
            "   ============================================================ */\n"
            "\n"
            "IF OBJECT_ID('dbo.EINVOICEPAYLIST', 'U') IS NOT NULL DROP TABLE dbo.EINVOICEPAYLIST;\n"
            "IF OBJECT_ID('dbo.EINVOICEITEM',    'U') IS NOT NULL DROP TABLE dbo.EINVOICEITEM;\n"
            "IF OBJECT_ID('dbo.EINVOICE',        'U') IS NOT NULL DROP TABLE dbo.EINVOICE;\n"
            "IF OBJECT_ID('dbo.ESOITEM',         'U') IS NOT NULL DROP TABLE dbo.ESOITEM;\n"
            "IF OBJECT_ID('dbo.ESOMASTER',       'U') IS NOT NULL DROP TABLE dbo.ESOMASTER;");
        const QByteArray utf8 = script.toUtf8();
        const std::string_view source(utf8.constData(), std::size_t(utf8.size()));
        const auto spans = sql::splitStatements(source, sql::Dialect::SQLServer);
        QCOMPARE(int(spans.size()), 1);
        QVERIFY(spans.front().compound);

        verifyBothAccept(script, sql::Dialect::SQLServer, true);
        verifyBothReject(script, sql::Dialect::SQLServer, false);
    }

    void declareVariableWithMultipleSelectsMatchesOdbc() {
        const QString script = QStringLiteral(
            "DECLARE @so_num VARCHAR(50) = '07SO2608280001';\n"
            "\n"
            "SELECT * FROM esomaster WHERE SO_NUM = @so_num;\n"
            "\n"
            "SELECT * FROM esoitem WHERE SO_NUM = @so_num;\n"
            "\n"
            "SELECT * FROM einvoice WHERE LINK_SO_NUM = @so_num;\n"
            "\n"
            "SELECT * FROM einvoiceitem\n"
            "WHERE INVOICE_NUM = (\n"
            "    SELECT INVOICE_NUM FROM einvoice WHERE LINK_SO_NUM = @so_num\n"
            ");\n"
            "\n"
            "SELECT * FROM einvoicepaylist\n"
            "WHERE INVOICE_NUM = (\n"
            "    SELECT INVOICE_NUM FROM einvoice WHERE LINK_SO_NUM = @so_num\n"
            ");");
        const QByteArray utf8 = script.toUtf8();
        const std::string_view source(utf8.constData(), std::size_t(utf8.size()));
        const auto spans = sql::splitStatements(source, sql::Dialect::SQLServer);
        QCOMPARE(int(spans.size()), 1);
        QVERIFY(spans.front().compound);

        verifyBothAccept(script, sql::Dialect::SQLServer, true);
        verifyBothReject(script, sql::Dialect::SQLServer, false);
    }

    void multiBatchSeparatedByGoRequiresSplitting() {
        const QString multiBatch = QStringLiteral(
            "DECLARE @so_num VARCHAR(50) = 'A';\n"
            "SELECT * FROM esomaster WHERE SO_NUM = @so_num;\n"
            "GO\n"
            "IF OBJECT_ID('dbo.tmp_t', 'U') IS NOT NULL DROP TABLE dbo.tmp_t;\n"
            "SELECT 1;");
        verifyBothReject(multiBatch, sql::Dialect::SQLServer, true);
        verifyBothReject(multiBatch, sql::Dialect::SQLServer, false);

        const QByteArray utf8 = multiBatch.toUtf8();
        const std::string_view source(utf8.constData(), std::size_t(utf8.size()));
        const auto spans = sql::splitStatements(source, sql::Dialect::SQLServer);
        QCOMPARE(int(spans.size()), 2);
        for (int i = 0; i < int(spans.size()); ++i) {
            QVERIFY(spans[std::size_t(i)].compound);
            const auto part = sql::statementSource(source, spans[std::size_t(i)], sql::Dialect::SQLServer);
            const QString partText = QString::fromUtf8(part.data(), int(part.size()));
            verifyBothAccept(partText, sql::Dialect::SQLServer, true);
        }
    }

    void plainMultiStatementStillRejected() {
        const QString sqlText = QStringLiteral("SELECT 1; SELECT 2;");
        verifyBothReject(sqlText, sql::Dialect::SQLServer, false);
        verifyBothReject(sqlText, sql::Dialect::SQLServer, true);
        verifyBothReject(sqlText, sql::Dialect::PostgreSQL, false);
        verifyBothReject(sqlText, sql::Dialect::PostgreSQL, true);
    }

    void trailingGoRejectedWhenUnsplit() {
        const QString sqlText = QStringLiteral(
            "IF OBJECT_ID('dbo.tmp_t', 'U') IS NOT NULL DROP TABLE dbo.tmp_t;\n"
            "GO\n");
        verifyBothReject(sqlText, sql::Dialect::SQLServer, true);
    }

    void nonSqlServerDialectsNotExempted() {
        const QString ifBatch = QStringLiteral(
            "IF EXISTS (SELECT 1) THEN SELECT 1; END IF;\n"
            "SELECT 2;");
        QVERIFY(!native::isSqlServerCompoundBatch(ifBatch.toStdString(), sql::Dialect::PostgreSQL));
        QVERIFY(!native::isSqlServerCompoundBatch(ifBatch.toStdString(), sql::Dialect::MySQL));
        verifyBothReject(ifBatch, sql::Dialect::PostgreSQL, true);
        verifyBothReject(ifBatch, sql::Dialect::MySQL, true);
    }
};

QTEST_MAIN(JdbcSqlServerBatchValidationTest)
#include "jdbc_sqlserver_batch_validation_test.moc"
