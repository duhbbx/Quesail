// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/query_service.hpp"
#include "quesail/server_output_helpers.hpp"
#include "quesail/types.hpp"
#include "../src/drivers/jdbc_output_helpers.hpp"

#include <QBuffer>
#include <QCoreApplication>
#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>

class ServerOutputTest final : public QObject {
    Q_OBJECT

private:
    static QString locateBridgeJar() {
        const QString base = QCoreApplication::applicationDirPath();
        for (const QString& candidate : QStringList{base + QStringLiteral("/../Resources/jdbc"),
                                                    base + QStringLiteral("/jdbc"),
                                                    base + QStringLiteral("/../jdbc")}) {
            const QString jarPath = candidate + QStringLiteral("/quesail-jdbc-bridge.jar");
            if (QFileInfo::exists(jarPath))
                return QFileInfo(jarPath).absoluteFilePath();
        }
        return {};
    }

    static QString locateJdkTool(const QString& name, const QString& javaBin) {
        if (!javaBin.isEmpty()) {
            const QString sibling = QFileInfo(javaBin).absolutePath() + QLatin1Char('/') + name
#ifdef Q_OS_WIN
                + QStringLiteral(".exe")
#endif
                ;
            if (QFileInfo(sibling).isExecutable())
                return sibling;
        }
        return QStandardPaths::findExecutable(name);
    }

    static bool runProcess(const QString& program, const QStringList& args, const QString& workDir,
                           QByteArray* stdOut = nullptr, QByteArray* stdErr = nullptr) {
        QProcess proc;
        proc.setWorkingDirectory(workDir);
        proc.start(program, args);
        if (!proc.waitForStarted(5000))
            return false;
        if (!proc.waitForFinished(30000)) {
            proc.kill();
            proc.waitForFinished(3000);
            return false;
        }
        if (stdOut) *stdOut = proc.readAllStandardOutput();
        if (stdErr) *stdErr = proc.readAllStandardError();
        return proc.exitStatus() == QProcess::NormalExit && proc.exitCode() == 0;
    }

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

    void jdbcServerOutputCollectorHandlesDamengPrintMsgAndFallbacks() {
        const QString bridgeJar = locateBridgeJar();
        if (bridgeJar.isEmpty())
            QSKIP("JDBC bridge jar unavailable in test build directory");
        const QString javaBin = QStandardPaths::findExecutable(QStringLiteral("java"));
        const QString javac = locateJdkTool(QStringLiteral("javac"), javaBin);
        if (javaBin.isEmpty() || javac.isEmpty())
            QSKIP("JDK java/javac unavailable");

        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString srcDir = tempDir.path() + QStringLiteral("/src/app/quesail/jdbc");
        const QString clsDir = tempDir.path() + QStringLiteral("/classes");
        QVERIFY(QDir().mkpath(srcDir));
        QVERIFY(QDir().mkpath(clsDir));

        const QByteArray javaSource = R"JAVA(
package app.quesail.jdbc;

import java.lang.reflect.Proxy;
import java.sql.CallableStatement;
import java.sql.Connection;
import java.sql.SQLException;
import java.sql.Statement;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Deque;
import java.util.List;

public class DamengOutputHarness {
    public interface DamengLikeStatement extends Statement {
        String getPrintMsg() throws SQLException;
    }

    private static void assertTrue(boolean cond, String msg) {
        if (!cond) throw new AssertionError(msg);
    }

    private static void assertEq(Object actual, Object expected, String msg) {
        if (actual == null ? expected != null : !actual.equals(expected)) {
            throw new AssertionError(msg + ": expected=<" + expected + "> actual=<" + actual + ">");
        }
    }

    private static DamengLikeStatement mockPrintStmt(String msg) {
        return (DamengLikeStatement) Proxy.newProxyInstance(
            DamengLikeStatement.class.getClassLoader(),
            new Class<?>[]{DamengLikeStatement.class},
            (proxy, method, args) -> {
                switch (method.getName()) {
                    case "getPrintMsg": return msg;
                    case "close": return null;
                    case "isWrapperFor": return Boolean.FALSE;
                    case "unwrap": throw new SQLException("not wrapper");
                    default: return null;
                }
            });
    }

    private static CallableStatement mockGetLineStmt(Deque<String> lines, int[] state) {
        return (CallableStatement) Proxy.newProxyInstance(
            CallableStatement.class.getClassLoader(),
            new Class<?>[]{CallableStatement.class},
            (proxy, method, args) -> {
                switch (method.getName()) {
                    case "registerOutParameter":
                    case "close":
                        return null;
                    case "execute":
                        if (lines.isEmpty()) {
                            state[0] = 1;
                            return Boolean.FALSE;
                        }
                        state[0] = 0;
                        return Boolean.FALSE;
                    case "getInt":
                        return state[0];
                    case "wasNull":
                        return Boolean.FALSE;
                    case "getString":
                        return lines.isEmpty() ? null : lines.pollFirst();
                    default:
                        return null;
                }
            });
    }

    private static Connection mockConnection(
        List<String> stmtSqls,
        List<String> callSqls,
        String acceptStmtSql,
        String acceptCallSql,
        Deque<String> lines,
        int[] lineState
    ) {
        return (Connection) Proxy.newProxyInstance(
            Connection.class.getClassLoader(),
            new Class<?>[]{Connection.class},
            (proxy, method, args) -> {
                switch (method.getName()) {
                    case "getAutoCommit":
                        return Boolean.TRUE;
                    case "createStatement":
                        return Proxy.newProxyInstance(
                            Statement.class.getClassLoader(),
                            new Class<?>[]{Statement.class},
                            (sp, sm, sa) -> {
                                if ("execute".equals(sm.getName())) {
                                    String sql = (String) sa[0];
                                    stmtSqls.add(sql);
                                    if (!sql.equals(acceptStmtSql)) {
                                        throw new SQLException("rejected stmt: " + sql);
                                    }
                                    return Boolean.FALSE;
                                }
                                return null;
                            });
                    case "prepareCall": {
                        String sql = (String) args[0];
                        callSqls.add(sql);
                        if (acceptCallSql == null || !sql.equals(acceptCallSql)) {
                            throw new SQLException("rejected call: " + sql);
                        }
                        return mockGetLineStmt(lines, lineState);
                    }
                    default:
                        return null;
                }
            });
    }

    public static void main(String[] args) throws Exception {
        // 1. Dameng detection
        ServerOutputCollector.SessionState dm =
            new ServerOutputCollector.SessionState("dm.jdbc.driver.DmDriver", "jdbc:dm://127.0.0.1:5236", "DM DBMS");
        assertTrue(dm.isDameng(), "dm.isDameng()");
        assertTrue(dm.supportsDbmsOutput(), "dm.supportsDbmsOutput()");

        // 2. ensureDbmsOutputEnabled prefers BEGIN DBMS_OUTPUT.ENABLE(1000000); END; and rejects {CALL ...}
        List<String> enableStmtSqls = new ArrayList<>();
        List<String> enableCallSqls = new ArrayList<>();
        Connection dmConn = mockConnection(
            enableStmtSqls, enableCallSqls,
            "BEGIN DBMS_OUTPUT.ENABLE(1000000); END;",
            null,
            new ArrayDeque<>(), new int[]{1});
        ServerOutputCollector.ensureDbmsOutputEnabled(dmConn, dm);
        assertEq(dm.dbmsOutputState, 1, "dm enabled state");
        assertEq(enableStmtSqls.size(), 1, "single stmt attempt");
        assertEq(enableStmtSqls.get(0), "BEGIN DBMS_OUTPUT.ENABLE(1000000); END;", "dameng enable SQL");
        assertEq(enableCallSqls.size(), 0, "no CALL attempt needed for dameng");

        // 3. collectDamengPrintMsg formatting, empty/null, and bounds
        ServerOutputCollector.OutputBuffer b1 = new ServerOutputCollector.OutputBuffer();
        assertTrue(ServerOutputCollector.collectDamengPrintMsg(mockPrintStmt("Y\n"), dm, b1), "collect Y");
        assertEq(b1.messages, List.of("Y"), "single line Y");

        ServerOutputCollector.OutputBuffer b2 = new ServerOutputCollector.OutputBuffer();
        assertTrue(ServerOutputCollector.collectDamengPrintMsg(mockPrintStmt("A\r\n\r\nB\r\n"), dm, b2), "collect multiline");
        assertEq(b2.messages, List.of("A", "", "B"), "preserve blank line");

        ServerOutputCollector.OutputBuffer b3 = new ServerOutputCollector.OutputBuffer();
        assertTrue(!ServerOutputCollector.collectDamengPrintMsg(mockPrintStmt(""), dm, b3), "empty returns false");
        assertTrue(!ServerOutputCollector.collectDamengPrintMsg(mockPrintStmt(null), dm, b3), "null returns false");
        assertEq(b3.messages.size(), 0, "no empty/null appended");

        StringBuilder many = new StringBuilder();
        for (int i = 0; i < ServerOutputCollector.MAX_MESSAGES + 5; ++i) {
            many.append("L").append(i).append('\n');
        }
        ServerOutputCollector.OutputBuffer bMany = new ServerOutputCollector.OutputBuffer();
        assertTrue(ServerOutputCollector.collectDamengPrintMsg(mockPrintStmt(many.toString()), dm, bMany), "collect many");
        assertEq(bMany.messages.size(), ServerOutputCollector.MAX_MESSAGES, "capped MAX_MESSAGES");
        assertTrue(bMany.truncated, "truncated on MAX_MESSAGES");

        String longLine = "x".repeat(ServerOutputCollector.MAX_LINE_CHARS + 100) + "\n";
        ServerOutputCollector.OutputBuffer bLong = new ServerOutputCollector.OutputBuffer();
        assertTrue(ServerOutputCollector.collectDamengPrintMsg(mockPrintStmt(longLine), dm, bLong), "collect long line");
        assertEq(bLong.messages.size(), 1, "one long line");
        assertEq(bLong.messages.get(0).length(), ServerOutputCollector.MAX_LINE_CHARS, "capped MAX_LINE_CHARS");
        assertTrue(bLong.messages.get(0).endsWith("…"), "ellipsis suffix");

        // 4. drainDbmsOutput falls back from {CALL ...} to BEGIN ... END; and caches it on SessionState
        List<String> drainStmtSqls = new ArrayList<>();
        List<String> drainCallSqls = new ArrayList<>();
        Deque<String> lines = new ArrayDeque<>(List.of("line1", "line2"));
        int[] lineState = new int[]{0};
        Connection fallbackConn = mockConnection(
            drainStmtSqls, drainCallSqls,
            "",
            "BEGIN DBMS_OUTPUT.GET_LINE(?, ?); END;",
            lines, lineState);
        ServerOutputCollector.OutputBuffer bDrain = new ServerOutputCollector.OutputBuffer();
        ServerOutputCollector.drainDbmsOutput(() -> {}, fallbackConn, dm, bDrain);
        assertEq(bDrain.messages, List.of("line1", "line2"), "drained fallback lines");
        assertEq(dm.getLineCall, "BEGIN DBMS_OUTPUT.GET_LINE(?, ?); END;", "cached getLineCall");
        assertEq(drainCallSqls,
            List.of("{CALL DBMS_OUTPUT.GET_LINE(?, ?)}", "BEGIN DBMS_OUTPUT.GET_LINE(?, ?); END;"),
            "fallback sequence");

        // Second drain reuses cached getLineCall without retrying {CALL ...}
        drainCallSqls.clear();
        lines.addLast("line3");
        ServerOutputCollector.OutputBuffer bDrain2 = new ServerOutputCollector.OutputBuffer();
        ServerOutputCollector.drainDbmsOutput(() -> {}, fallbackConn, dm, bDrain2);
        assertEq(bDrain2.messages, List.of("line3"), "second drain line");
        assertEq(drainCallSqls, List.of("BEGIN DBMS_OUTPUT.GET_LINE(?, ?); END;"), "cached call reused");
    }
}
)JAVA";

        const QString srcFile = srcDir + QStringLiteral("/DamengOutputHarness.java");
        QFile file(srcFile);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QCOMPARE(file.write(javaSource), javaSource.size());
        file.close();

        QByteArray out;
        QByteArray err;
        const bool compiled = runProcess(
            javac,
            QStringList{QStringLiteral("--release"), QStringLiteral("17"),
                        QStringLiteral("-encoding"), QStringLiteral("UTF-8"),
                        QStringLiteral("-cp"), bridgeJar,
                        QStringLiteral("-d"), clsDir, srcFile},
            tempDir.path(), &out, &err);
        QVERIFY2(compiled, err.constData());

#ifdef Q_OS_WIN
        const QString cpSep = QStringLiteral(";");
#else
        const QString cpSep = QStringLiteral(":");
#endif
        const QString runCp = clsDir + cpSep + bridgeJar;
        const bool ran = runProcess(
            javaBin,
            QStringList{QStringLiteral("-cp"), runCp, QStringLiteral("app.quesail.jdbc.DamengOutputHarness")},
            tempDir.path(), &out, &err);
        QVERIFY2(ran, (out + "\n" + err).constData());
    }
};

QTEST_MAIN(ServerOutputTest)
#include "server_output_test.moc"
