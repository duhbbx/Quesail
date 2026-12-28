// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/query_service.hpp"
#include "quesail/server_output_helpers.hpp"
#include "quesail/types.hpp"
#include "../src/drivers/jdbc_output_helpers.hpp"

#include <QBuffer>
#include <QDataStream>
#include <QtTest>

class ServerOutputTest final : public QObject {
    Q_OBJECT

private slots:
    void queryLimitsDefaultCollectServerOutputIsFalse() {
        quesail::QueryLimits def;
        QCOMPARE(def.collectServerOutput, false);
        quesail::QueryLimits positional{100, 4096, 1024};
        QCOMPARE(positional.maxRows, 100);
        QCOMPARE(positional.rejectInvalidTextEncoding, false);
        QCOMPARE(positional.collectServerOutput, false);
    }

    void bufferNormalizesAndPreservesIndentation() {
        quesail::ServerMessageBuffer buf;
        QVERIFY(buf.append(QStringLiteral("[LOG] FUN_CALC_WITH_LOG 开始执行\r\n")));
        QVERIFY(buf.append(QStringLiteral("  indented line\r\n\r\n")));
        QVERIFY(buf.append(QStringLiteral("   "))); // skipped when allowEmpty=false
        QVERIFY(buf.append(QStringLiteral(""), true)); // kept when allowEmpty=true
        QCOMPARE(buf.messages.size(), 3);
        QCOMPARE(buf.messages.at(0), QStringLiteral("[LOG] FUN_CALC_WITH_LOG 开始执行"));
        QCOMPARE(buf.messages.at(1), QStringLiteral("  indented line"));
        QCOMPARE(buf.messages.at(2), QString{});
        QVERIFY(!buf.truncated);
    }

    void bufferCapsLineLengthCountAndBytes() {
        quesail::ServerMessageBuffer longLineBuf;
        QVERIFY(longLineBuf.append(QString(quesail::kMaxServerMessageChars + 200, QLatin1Char('x'))));
        QCOMPARE(longLineBuf.messages.size(), 1);
        QCOMPARE(longLineBuf.messages.at(0).size(), quesail::kMaxServerMessageChars);
        QVERIFY(longLineBuf.messages.at(0).endsWith(QChar(0x2026)));

        quesail::ServerMessageBuffer countBuf;
        for (int i = 0; i < quesail::kMaxServerMessages; ++i)
            QVERIFY(countBuf.append(QStringLiteral("line %1").arg(i)));
        QVERIFY(!countBuf.truncated);
        QVERIFY(!countBuf.append(QStringLiteral("overflow")));
        QVERIFY(countBuf.truncated);
        QCOMPARE(countBuf.messages.size(), quesail::kMaxServerMessages);

        quesail::ServerMessageBuffer byteBuf;
        const QString big(4000, QLatin1Char('a'));
        int inserted = 0;
        while (byteBuf.append(big))
            ++inserted;
        QVERIFY(inserted > 0);
        QVERIFY(inserted < quesail::kMaxServerMessages);
        QVERIFY(byteBuf.truncated);

        quesail::QueryResult result;
        byteBuf.applyTo(result);
        QCOMPARE(result.serverMessages.size(), inserted);
        QVERIFY(result.serverMessagesTruncated);
    }

    void stripSqlServerOdbcPrefixPreservesUserBrackets() {
        QCOMPARE(
            quesail::stripSqlServerOdbcPrefix(
                QStringLiteral("[Microsoft][ODBC Driver 18 for SQL Server][SQL Server][LOG] hello")),
            QStringLiteral("[LOG] hello"));
        QCOMPARE(
            quesail::stripSqlServerOdbcPrefix(
                QStringLiteral("[Microsoft][ODBC Driver 17 for SQL Server][SQL Server] Print message")),
            QStringLiteral("Print message"));
        QCOMPARE(
            quesail::stripSqlServerOdbcPrefix(QStringLiteral("[LOG] FUN_CALC_WITH_LOG 执行结束")),
            QStringLiteral("[LOG] FUN_CALC_WITH_LOG 执行结束"));
        QCOMPARE(
            quesail::stripSqlServerOdbcPrefix(QStringLiteral("[ERROR] 发生异常")),
            QStringLiteral("[ERROR] 发生异常"));
    }

    void formatPostgresNoticeAndMySqlWarning() {
        QCOMPARE(
            quesail::formatPostgresNotice(QStringLiteral("notice"), QStringLiteral("hello"),
                                          QStringLiteral("d1"), QStringLiteral("h1")),
            QStringLiteral("NOTICE: hello\nDETAIL: d1\nHINT: h1"));
        QCOMPARE(
            quesail::formatMySqlWarning(QStringLiteral("Warning"), QStringLiteral("1265"),
                                        QStringLiteral("Data truncated")),
            QStringLiteral("Warning (1265): Data truncated"));
    }

    void readJdbcServerMessagesDecodesValidAndRejectsInvalid() {
        QByteArray bytes;
        {
            QDataStream out(&bytes, QIODevice::WriteOnly);
            out.setVersion(QDataStream::Qt_5_15);
            out << qint32(2)
                << QStringLiteral("[LOG] start")
                << QStringLiteral("[LOG] end")
                << true;
        }
        QDataStream in(bytes);
        in.setVersion(QDataStream::Qt_5_15);
        quesail::QueryResult res;
        quesail::detail::readJdbcServerMessages(in, res);
        QCOMPARE(res.serverMessages, (QStringList{QStringLiteral("[LOG] start"), QStringLiteral("[LOG] end")}));
        QVERIFY(res.serverMessagesTruncated);
        QVERIFY(in.atEnd());

        QByteArray bad;
        {
            QDataStream out(&bad, QIODevice::WriteOnly);
            out.setVersion(QDataStream::Qt_5_15);
            out << qint32(quesail::kMaxServerMessages + 100);
        }
        QDataStream badIn(bad);
        badIn.setVersion(QDataStream::Qt_5_15);
        quesail::QueryResult badRes;
        bool threw = false;
        try {
            quesail::detail::readJdbcServerMessages(badIn, badRes);
        } catch (const std::exception&) {
            threw = true;
        }
        QVERIFY(threw);
    }

    void statementProgressCarriesServerMessages() {
        quesail::StatementExecutionProgress progress;
        progress.serverMessages = QStringList{QStringLiteral("[LOG] ok")};
        progress.serverMessagesTruncated = true;
        QCOMPARE(progress.serverMessages.size(), 1);
        QVERIFY(progress.serverMessagesTruncated);
    }
};

QTEST_MAIN(ServerOutputTest)
#include "server_output_test.moc"
