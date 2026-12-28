// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql_param_template.hpp"

#include <QTemporaryDir>
#include <QtTest>

class SqlParamTemplateTest final : public QObject {
    Q_OBJECT

private slots:
    void scansMixedPlaceholdersSkippingStringsCommentsAndPgCasts() {
        const QString sql = QStringLiteral(
            "-- ignored :comment_param\n"
            "/* ignored {{block_param}} ${block_dollar} */\n"
            "SELECT ':not_a_param', '{{not_mustache}}', '${not_dollar}',\n"
            "       created_at::date, $$:dollar_quoted$$\n"
            "FROM orders\n"
            "WHERE customer_id = :user_id\n"
            "  AND ordered_at >= {{start_date}}\n"
            "  AND tenant_code = ${tenant}\n"
            "  AND backup_user_id = :user_id\n"
            "  AND note = '{{snippet:header}}';");

        const auto params = quesail::scanTemplateSqlParameters(sql);
        QCOMPARE(params.size(), 3);

        QCOMPARE(params.at(0).name, QStringLiteral("user_id"));
        QCOMPARE(params.at(0).syntax, quesail::SqlParamSyntax::Colon);
        QCOMPARE(params.at(0).inferredType, quesail::QueryParameterType::Integer);
        QCOMPARE(params.at(0).occurrenceCount, 2);

        QCOMPARE(params.at(1).name, QStringLiteral("start_date"));
        QCOMPARE(params.at(1).syntax, quesail::SqlParamSyntax::Mustache);
        QCOMPARE(params.at(1).inferredType, quesail::QueryParameterType::Date);
        QCOMPARE(params.at(1).occurrenceCount, 1);

        QCOMPARE(params.at(2).name, QStringLiteral("tenant"));
        QCOMPARE(params.at(2).syntax, quesail::SqlParamSyntax::DollarBrace);
        QCOMPARE(params.at(2).inferredType, quesail::QueryParameterType::Text);
    }

    void rendersEscapedLiteralsNullAndRawExpressions() {
        const QString sql = QStringLiteral(
            "SELECT * FROM orders WHERE id = :id AND name = {{name}} AND deleted_at IS :del AND order_col = ${ord}");
        QHash<QString, QVariant> values;
        values.insert(QStringLiteral("id"), 42);
        values.insert(QStringLiteral("name"), QStringLiteral("O'Reilly"));
        values.insert(QStringLiteral("del"), QVariant());
        values.insert(QStringLiteral("ord"), QStringLiteral("created_at DESC"));

        QHash<QString, quesail::QueryParameterType> types;
        types.insert(QStringLiteral("id"), quesail::QueryParameterType::Integer);
        types.insert(QStringLiteral("name"), quesail::QueryParameterType::Text);
        types.insert(QStringLiteral("del"), quesail::QueryParameterType::Timestamp);
        types.insert(QStringLiteral("ord"), quesail::QueryParameterType::Text);

        QSet<QString> raws;
        raws.insert(QStringLiteral("ord"));

        const QString rendered = quesail::renderTemplateSqlParameters(
            quesail::DatabaseKind::PostgreSQL, sql, values, types, raws);
        QCOMPARE(rendered, QStringLiteral(
            "SELECT * FROM orders WHERE id = 42 AND name = 'O''Reilly' AND deleted_at IS NULL AND order_col = created_at DESC"));
    }

    void historyStorePersistsDeduplicatesAndSkipsSensitiveParams() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        quesail::SqlParamHistoryStore store(tmp.filePath(QStringLiteral("history.ini")));

        store.recordEntry(QStringLiteral("tenant"), {QStringLiteral("acme"), quesail::QueryParameterType::Text, false, false});
        store.recordEntry(QStringLiteral("tenant"), {QStringLiteral("globex"), quesail::QueryParameterType::Text, false, false});
        store.recordEntry(QStringLiteral("tenant"), {QStringLiteral("acme"), quesail::QueryParameterType::Text, false, false});

        const auto recents = store.recentEntries(QStringLiteral("tenant"));
        QCOMPARE(recents.size(), 2);
        QCOMPARE(recents.at(0).value, QStringLiteral("acme"));
        QCOMPARE(recents.at(1).value, QStringLiteral("globex"));

        // Sensitive parameter names must NEVER be persisted
        QVERIFY(quesail::isSensitiveSqlParamName(QStringLiteral("db_password")));
        QVERIFY(quesail::isSensitiveSqlParamName(QStringLiteral("api_token")));
        store.recordEntry(QStringLiteral("db_password"), {QStringLiteral("hunter2"), quesail::QueryParameterType::Text, false, false});
        QVERIFY(store.recentEntries(QStringLiteral("db_password")).isEmpty());

        store.clearAll();
        QVERIFY(store.recentEntries(QStringLiteral("tenant")).isEmpty());
    }
};

QTEST_MAIN(SqlParamTemplateTest)
#include "sql_param_template_test.moc"
