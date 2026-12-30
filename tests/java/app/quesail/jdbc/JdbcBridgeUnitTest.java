// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
package app.quesail.jdbc;

import dm.jdbc.driver.DmdbConnection;
import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.IOException;
import java.io.InterruptedIOException;
import java.lang.reflect.Proxy;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.sql.CallableStatement;
import java.sql.Connection;
import java.sql.Driver;
import java.sql.SQLException;
import java.sql.SQLWarning;
import java.sql.Statement;
import java.sql.Types;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.jar.JarEntry;
import java.util.jar.JarOutputStream;

/** Zero-dependency pure-JDK unit tests for JDBC Bridge helpers. */
public final class JdbcBridgeUnitTest {
    private static int passed = 0;

    @FunctionalInterface
    private interface TestCase {
        void run() throws Exception;
    }

    public interface PrintMsgStatement extends Statement {
        String getPrintMsg();
    }

    private JdbcBridgeUnitTest() {}

    public static void main(String[] args) throws Exception {
        // GaussDriverResolver
        runTest("GaussDriverResolver.isGaussFamilyDriverClass", JdbcBridgeUnitTest::testIsGaussFamilyDriverClass);
        runTest("GaussDriverResolver.isCompatibleGaussCandidate", JdbcBridgeUnitTest::testIsCompatibleGaussCandidate);
        runTest("GaussDriverResolver.candidateDriverClasses", JdbcBridgeUnitTest::testCandidateDriverClasses);
        runTest("GaussDriverResolver.adaptUrl", JdbcBridgeUnitTest::testAdaptUrl);
        runTest("GaussDriverResolver.resolve", JdbcBridgeUnitTest::testResolve);

        // ServerOutputCollector
        runTest("ServerOutputCollector.outputBufferBasics", JdbcBridgeUnitTest::testOutputBufferBasics);
        runTest("ServerOutputCollector.outputBufferTruncation", JdbcBridgeUnitTest::testOutputBufferTruncation);
        runTest("ServerOutputCollector.multiLineSplitting", JdbcBridgeUnitTest::testMultiLineSplitting);
        runTest("ServerOutputCollector.collectWarnings", JdbcBridgeUnitTest::testCollectWarnings);
        runTest("ServerOutputCollector.collectConnectionWarnings", JdbcBridgeUnitTest::testCollectConnectionWarnings);
        runTest("ServerOutputCollector.ensureDbmsOutputEnabled", JdbcBridgeUnitTest::testEnsureDbmsOutputEnabled);
        runTest("ServerOutputCollector.drainDbmsOutput", JdbcBridgeUnitTest::testDrainDbmsOutput);
        runTest("ServerOutputCollector.wireWrite", JdbcBridgeUnitTest::testWireWrite);

        // DamengTls
        runTest("DamengTls.verifyModes", JdbcBridgeUnitTest::testDamengTlsVerifyModes);
        runTest("DamengTls.verifyFailurePaths", JdbcBridgeUnitTest::testDamengTlsVerifyFailurePaths);

        System.out.println("PASSED " + passed + " tests");
    }

    private static void runTest(String name, TestCase test) throws Exception {
        test.run();
        passed++;
        System.out.println("OK " + name);
    }

    private static void assertTrue(boolean condition, String message) {
        if (!condition) {
            throw new AssertionError(message);
        }
    }

    private static void assertFalse(boolean condition, String message) {
        assertTrue(!condition, message);
    }

    private static void assertEquals(Object expected, Object actual, String message) {
        if (expected == null ? actual != null : !expected.equals(actual)) {
            throw new AssertionError(message + ": expected=<" + expected + "> actual=<" + actual + ">");
        }
    }

    private static void assertThrows(Class<? extends Throwable> expected, RunnableWithException action, String msg) {
        try {
            action.run();
        } catch (Throwable t) {
            if (expected.isInstance(t)) {
                return;
            }
            throw new AssertionError(msg + ": expected " + expected.getName() + " but got " + t, t);
        }
        throw new AssertionError(msg + ": expected " + expected.getName() + " but nothing was thrown");
    }

    @FunctionalInterface
    private interface RunnableWithException {
        void run() throws Exception;
    }

    private static Driver stubDriver(Set<String> acceptedPrefixes, boolean throwOnReject) {
        return (Driver) Proxy.newProxyInstance(
            JdbcBridgeUnitTest.class.getClassLoader(),
            new Class<?>[]{Driver.class},
            (proxy, method, args) -> {
                String name = method.getName();
                if ("acceptsURL".equals(name)) {
                    String url = (String) args[0];
                    if (url != null) {
                        for (String prefix : acceptedPrefixes) {
                            if (url.startsWith(prefix)) {
                                return true;
                            }
                        }
                    }
                    if (throwOnReject) {
                        throw new SQLException("rejected url: " + url);
                    }
                    return false;
                }
                if ("getMajorVersion".equals(name) || "getMinorVersion".equals(name)) {
                    return 0;
                }
                if ("jdbcCompliant".equals(name)) {
                    return false;
                }
                if ("toString".equals(name)) {
                    return "StubDriver" + acceptedPrefixes;
                }
                if ("equals".equals(name)) {
                    return proxy == args[0];
                }
                if ("hashCode".equals(name)) {
                    return System.identityHashCode(proxy);
                }
                return null;
            }
        );
    }

    private static Path createServiceJar(Path dir, String content) throws IOException {
        Path jar = dir.resolve("drivers.jar");
        try (JarOutputStream jos = new JarOutputStream(Files.newOutputStream(jar))) {
            JarEntry entry = new JarEntry("META-INF/services/java.sql.Driver");
            jos.putNextEntry(entry);
            jos.write(content.getBytes(StandardCharsets.UTF_8));
            jos.closeEntry();
        }
        return jar;
    }

    // -----------------------------------------------------------------------
    // GaussDriverResolver tests
    // -----------------------------------------------------------------------

    private static void testIsGaussFamilyDriverClass() {
        assertTrue(GaussDriverResolver.isGaussFamilyDriverClass("com.huawei.gaussdb.jdbc.Driver"), "gaussdb");
        assertTrue(GaussDriverResolver.isGaussFamilyDriverClass("com.huawei.opengauss.jdbc.Driver"), "huawei opengauss");
        assertTrue(GaussDriverResolver.isGaussFamilyDriverClass("com.huawei.gauss200.jdbc.Driver"), "gauss200");
        assertTrue(GaussDriverResolver.isGaussFamilyDriverClass("org.opengauss.Driver"), "org.opengauss");

        assertFalse(GaussDriverResolver.isGaussFamilyDriverClass("org.postgresql.Driver"), "postgresql not request family");
        assertFalse(GaussDriverResolver.isGaussFamilyDriverClass("com.mysql.cj.jdbc.Driver"), "mysql");
        assertFalse(GaussDriverResolver.isGaussFamilyDriverClass(""), "empty");
        assertFalse(GaussDriverResolver.isGaussFamilyDriverClass(null), "null");
    }

    private static void testIsCompatibleGaussCandidate() {
        assertTrue(GaussDriverResolver.isCompatibleGaussCandidate("com.huawei.gaussdb.jdbc.Driver"), "gaussdb");
        assertTrue(GaussDriverResolver.isCompatibleGaussCandidate("org.opengauss.Driver"), "opengauss");
        assertTrue(GaussDriverResolver.isCompatibleGaussCandidate("org.postgresql.Driver"), "postgresql");
        assertTrue(GaussDriverResolver.isCompatibleGaussCandidate("io.vendor.CustomGaussDriver"), "custom gauss");
        assertTrue(GaussDriverResolver.isCompatibleGaussCandidate("com.example.PostgreSQLShadedDriver"), "custom pg");

        assertFalse(GaussDriverResolver.isCompatibleGaussCandidate("com.mysql.cj.jdbc.Driver"), "mysql");
        assertFalse(GaussDriverResolver.isCompatibleGaussCandidate("oracle.jdbc.OracleDriver"), "oracle");
        assertFalse(GaussDriverResolver.isCompatibleGaussCandidate(""), "empty");
        assertFalse(GaussDriverResolver.isCompatibleGaussCandidate(null), "null");
    }

    private static void testCandidateDriverClasses() throws IOException {
        List<String> noJar = GaussDriverResolver.candidateDriverClasses(null, "com.huawei.gaussdb.jdbc.Driver");
        assertFalse(noJar.contains("com.huawei.gaussdb.jdbc.Driver"), "requested removed");
        assertEquals(
            List.of(
                "com.huawei.opengauss.jdbc.Driver",
                "com.huawei.gauss200.jdbc.Driver",
                "org.opengauss.Driver",
                "org.postgresql.Driver"
            ),
            noJar,
            "fallback order without jar"
        );

        Path tempDir = Files.createTempDirectory("quesail-gauss-jar-");
        try {
            Path jar = createServiceJar(
                tempDir,
                "# service descriptor\n"
                    + "\n"
                    + "com.mysql.cj.jdbc.Driver\n"
                    + "com.example.CustomGaussDriver # inline comment\n"
                    + "com.huawei.gaussdb.jdbc.Driver\n"
                    + "org.opengauss.Driver\n"
            );
            List<String> fromJar = GaussDriverResolver.candidateDriverClasses(jar, "com.huawei.gaussdb.jdbc.Driver");
            assertEquals("com.example.CustomGaussDriver", fromJar.get(0), "custom gauss from service descriptor first");
            assertEquals("org.opengauss.Driver", fromJar.get(1), "service descriptor entry preserved in order");
            assertFalse(fromJar.contains("com.mysql.cj.jdbc.Driver"), "incompatible driver filtered out");
            assertFalse(fromJar.contains("com.huawei.gaussdb.jdbc.Driver"), "requested driver excluded");
            assertTrue(fromJar.contains("org.postgresql.Driver"), "fallback appended");

            List<String> missingJar = GaussDriverResolver.candidateDriverClasses(
                tempDir.resolve("missing.jar"),
                "org.opengauss.Driver"
            );
            assertFalse(missingJar.contains("org.opengauss.Driver"), "missing jar still excludes requested");
            assertTrue(missingJar.contains("org.postgresql.Driver"), "missing jar still returns fallbacks");
        } finally {
            deleteRecursively(tempDir);
        }
    }

    private static void testAdaptUrl() {
        Driver openGaussOnly = stubDriver(Set.of("jdbc:opengauss:"), false);
        Driver gaussDbOnly = stubDriver(Set.of("jdbc:gaussdb:"), false);
        Driver pgOnly = stubDriver(Set.of("jdbc:postgresql:"), false);
        Driver throwingDriver = stubDriver(Set.of(), true);

        assertEquals(null, GaussDriverResolver.adaptUrl(openGaussOnly, "org.opengauss.Driver", null, false), "null url");
        assertEquals(
            "jdbc:opengauss://h:5432/db",
            GaussDriverResolver.adaptUrl(null, "org.opengauss.Driver", "jdbc:opengauss://h:5432/db", false),
            "null driver"
        );
        assertEquals(
            "jdbc:opengauss://h:5432/db?sslmode=require&foo=1",
            GaussDriverResolver.adaptUrl(
                openGaussOnly,
                "org.opengauss.Driver",
                "jdbc:gaussdb://h:5432/db?sslmode=require&foo=1",
                true
            ),
            "gaussdb -> opengauss preserves query"
        );
        assertEquals(
            "jdbc:postgresql://h:5432/db?currentSchema=public&targetServerType=master",
            GaussDriverResolver.adaptUrl(
                pgOnly,
                "org.postgresql.Driver",
                "jdbc:opengauss://h:5432/db?currentSchema=public&targetServerType=master",
                true
            ),
            "opengauss -> postgresql preserves query"
        );
        assertEquals(
            "jdbc:gaussdb://h:5432/db?applicationName=quesail",
            GaussDriverResolver.adaptUrl(
                gaussDbOnly,
                "com.huawei.gaussdb.jdbc.Driver",
                "JDBC:POSTGRESQL://h:5432/db?applicationName=quesail",
                true
            ),
            "case-insensitive prefix -> gaussdb preserves query"
        );
        assertEquals(
            "jdbc:mysql://h:3306/db",
            GaussDriverResolver.adaptUrl(openGaussOnly, "org.opengauss.Driver", "jdbc:mysql://h:3306/db", true),
            "non-gauss url unchanged"
        );
        assertEquals(
            "jdbc:gaussdb://h:5432/db?a=b",
            GaussDriverResolver.adaptUrl(
                throwingDriver,
                "org.opengauss.Driver",
                "jdbc:gaussdb://h:5432/db?a=b",
                false
            ),
            "unchanged driver keeps original url on failure"
        );
        assertEquals(
            "jdbc:opengauss://h:5432/db?a=b",
            GaussDriverResolver.adaptUrl(
                throwingDriver,
                "org.opengauss.Driver",
                "jdbc:gaussdb://h:5432/db?a=b",
                true
            ),
            "changed opengauss driver defaults to opengauss prefix"
        );
        assertEquals(
            "jdbc:postgresql://h:5432/db?a=b",
            GaussDriverResolver.adaptUrl(
                throwingDriver,
                "org.postgresql.Driver",
                "jdbc:gaussdb://h:5432/db?a=b",
                true
            ),
            "changed postgresql driver defaults to postgresql prefix"
        );
        assertEquals(
            "jdbc:gaussdb://h:5432/db?a=b",
            GaussDriverResolver.adaptUrl(
                throwingDriver,
                "com.huawei.gauss200.jdbc.Driver",
                "jdbc:opengauss://h:5432/db?a=b",
                true
            ),
            "changed gauss200 driver defaults to gaussdb prefix"
        );
    }

    private static void testResolve() throws Exception {
        Driver openGaussDriver = stubDriver(Set.of("jdbc:opengauss:"), false);
        Driver pgDriver = stubDriver(Set.of("jdbc:postgresql:"), false);
        Driver mysqlDriver = stubDriver(Set.of("jdbc:mysql:"), false);

        // Direct hit adapts URL for Gauss family.
        GaussDriverResolver.Resolved<Driver> direct = GaussDriverResolver.resolve(
            null,
            "org.opengauss.Driver",
            "jdbc:gaussdb://db:5432/app?ssl=true",
            cls -> {
                if ("org.opengauss.Driver".equals(cls)) return openGaussDriver;
                throw new ClassNotFoundException(cls);
            },
            d -> d
        );
        assertEquals("org.opengauss.Driver", direct.driverClass(), "direct driver class");
        assertEquals("jdbc:opengauss://db:5432/app?ssl=true", direct.url(), "direct adapted url");

        // Fallback resolves compatible candidate from jar/built-in list.
        GaussDriverResolver.Resolved<Driver> fallback = GaussDriverResolver.resolve(
            null,
            "com.huawei.gaussdb.jdbc.Driver",
            "jdbc:gaussdb://db:5432/app?connectTimeout=5",
            cls -> {
                if ("org.postgresql.Driver".equals(cls)) return pgDriver;
                throw new ClassNotFoundException(cls);
            },
            d -> d
        );
        assertEquals("org.postgresql.Driver", fallback.driverClass(), "fallback driver class");
        assertEquals("jdbc:postgresql://db:5432/app?connectTimeout=5", fallback.url(), "fallback adapted url");

        // Non-Gauss driver bypasses fallback and URL adaptation.
        GaussDriverResolver.Resolved<Driver> nonGauss = GaussDriverResolver.resolve(
            null,
            "com.mysql.cj.jdbc.Driver",
            "jdbc:gaussdb://db:3306/app",
            cls -> mysqlDriver,
            d -> d
        );
        assertEquals("jdbc:gaussdb://db:3306/app", nonGauss.url(), "non-gauss url untouched");

        assertThrows(
            ClassNotFoundException.class,
            () -> GaussDriverResolver.<Driver>resolve(
                null,
                "com.mysql.cj.jdbc.Driver",
                "jdbc:mysql://db:3306/app",
                cls -> {
                    throw new ClassNotFoundException(cls);
                },
                d -> d
            ),
            "non-gauss missing class rethrows"
        );

        assertThrows(
            ClassNotFoundException.class,
            () -> GaussDriverResolver.<Driver>resolve(
                null,
                "com.huawei.gaussdb.jdbc.Driver",
                "jdbc:gaussdb://db:5432/app",
                cls -> {
                    throw new ClassNotFoundException("missing:" + cls);
                },
                d -> d
            ),
            "all gauss candidates missing rethrows initial error"
        );
    }

    // -----------------------------------------------------------------------
    // ServerOutputCollector tests
    // -----------------------------------------------------------------------

    private static void testOutputBufferBasics() {
        ServerOutputCollector.OutputBuffer buf = new ServerOutputCollector.OutputBuffer();
        buf.append(null, false);
        buf.append("   \r\n", false);
        buf.append("hello\r\n\n", false);
        buf.append(null, true);
        buf.append("a\rb\r\nc", false);
        assertEquals(List.of("hello", "", "a\nb\nc"), buf.messages, "normalization and allowEmpty");
        assertFalse(buf.truncated, "not truncated");
    }

    private static void testOutputBufferTruncation() {
        // MAX_LINE_CHARS truncation + high-surrogate safety
        ServerOutputCollector.OutputBuffer lineBuf = new ServerOutputCollector.OutputBuffer();
        String overlong = "x".repeat(ServerOutputCollector.MAX_LINE_CHARS + 100);
        lineBuf.append(overlong, false);
        assertEquals(1, lineBuf.messages.size(), "one truncated line");
        String clipped = lineBuf.messages.get(0);
        assertEquals(ServerOutputCollector.MAX_LINE_CHARS, clipped.length(), "line clipped to MAX_LINE_CHARS");
        assertTrue(clipped.endsWith("…"), "line ends with ellipsis");

        // Place a surrogate pair right across MAX_LINE_CHARS - 1 boundary.
        String emoji = "\uD83D\uDE00";
        String withSurrogate = "a".repeat(ServerOutputCollector.MAX_LINE_CHARS - 2) + emoji + "end";
        lineBuf.append(withSurrogate, false);
        String clippedSurrogate = lineBuf.messages.get(1);
        assertEquals(ServerOutputCollector.MAX_LINE_CHARS - 1, clippedSurrogate.length(), "lone high surrogate dropped");
        assertTrue(clippedSurrogate.endsWith("…"), "surrogate clipped ends with ellipsis");
        assertFalse(
            Character.isHighSurrogate(clippedSurrogate.charAt(clippedSurrogate.length() - 2)),
            "no trailing lone high surrogate"
        );

        // MAX_MESSAGES truncation
        ServerOutputCollector.OutputBuffer countBuf = new ServerOutputCollector.OutputBuffer();
        for (int i = 0; i < ServerOutputCollector.MAX_MESSAGES + 5; i++) {
            countBuf.append("m" + i, false);
        }
        assertEquals(ServerOutputCollector.MAX_MESSAGES, countBuf.messages.size(), "capped at MAX_MESSAGES");
        assertTrue(countBuf.truncated, "truncated flag set at MAX_MESSAGES");

        // MAX_TOTAL_BYTES truncation
        ServerOutputCollector.OutputBuffer byteBuf = new ServerOutputCollector.OutputBuffer();
        String chunk = "b".repeat(4000);
        for (int i = 0; i < 100; i++) {
            byteBuf.append(chunk, false);
        }
        assertTrue(byteBuf.truncated, "truncated flag set at MAX_TOTAL_BYTES");
        assertTrue(byteBuf.totalBytes <= ServerOutputCollector.MAX_TOTAL_BYTES, "totalBytes bounded");
        assertTrue(byteBuf.messages.size() < ServerOutputCollector.MAX_MESSAGES, "stopped before MAX_MESSAGES");
    }

    private static void testMultiLineSplitting() {
        ServerOutputCollector.SessionState dmState = new ServerOutputCollector.SessionState(
            "dm.jdbc.driver.DmDriver",
            "jdbc:dm://localhost:5236",
            "DM DBMS"
        );
        ServerOutputCollector.SessionState pgState = new ServerOutputCollector.SessionState(
            "org.postgresql.Driver",
            "jdbc:postgresql://localhost:5432/db",
            "PostgreSQL"
        );
        PrintMsgStatement stmt = (PrintMsgStatement) Proxy.newProxyInstance(
            JdbcBridgeUnitTest.class.getClassLoader(),
            new Class<?>[]{PrintMsgStatement.class},
            (proxy, method, args) -> {
                if ("getPrintMsg".equals(method.getName())) {
                    return "line1\r\n\nline3\rline4\n";
                }
                return null;
            }
        );

        ServerOutputCollector.OutputBuffer buf = new ServerOutputCollector.OutputBuffer();
        assertFalse(ServerOutputCollector.collectDamengPrintMsg(stmt, pgState, buf), "non-dameng ignored");
        assertTrue(buf.messages.isEmpty(), "no messages from non-dameng");

        assertTrue(ServerOutputCollector.collectDamengPrintMsg(stmt, dmState, buf), "dameng print msg collected");
        assertEquals(List.of("line1", "", "line3", "line4"), buf.messages, "multi-line split preserves blank line");
    }

    private static void testCollectWarnings() {
        SQLWarning w1 = new SQLWarning("first warning\n");
        SQLWarning w2 = new SQLWarning("   ");
        SQLWarning w3 = new SQLWarning("third warning");
        w1.setNextWarning(w2);
        w2.setNextWarning(w3);

        AtomicBoolean cleared = new AtomicBoolean(false);
        Statement stmt = (Statement) Proxy.newProxyInstance(
            JdbcBridgeUnitTest.class.getClassLoader(),
            new Class<?>[]{Statement.class},
            (proxy, method, args) -> {
                switch (method.getName()) {
                    case "getWarnings":
                        return w1;
                    case "clearWarnings":
                        cleared.set(true);
                        return null;
                    default:
                        return null;
                }
            }
        );

        ServerOutputCollector.OutputBuffer buf = new ServerOutputCollector.OutputBuffer();
        ServerOutputCollector.collectWarnings(stmt, buf);
        assertEquals(List.of("first warning", "third warning"), buf.messages, "statement warnings collected");
        assertTrue(cleared.get(), "statement clearWarnings called");

        // Null / SQLException safety
        ServerOutputCollector.collectWarnings(null, buf);
        ServerOutputCollector.collectWarnings(stmt, null);
        Statement failingStmt = (Statement) Proxy.newProxyInstance(
            JdbcBridgeUnitTest.class.getClassLoader(),
            new Class<?>[]{Statement.class},
            (proxy, method, args) -> {
                if ("getWarnings".equals(method.getName())) {
                    throw new SQLException("unsupported");
                }
                return null;
            }
        );
        ServerOutputCollector.collectWarnings(failingStmt, buf);
        assertEquals(2, buf.messages.size(), "SQLException swallowed safely");
    }

    private static void testCollectConnectionWarnings() {
        SQLWarning w1 = new SQLWarning("conn notice 1");
        SQLWarning w2 = new SQLWarning("conn notice 2");
        w1.setNextWarning(w2);

        AtomicBoolean cleared = new AtomicBoolean(false);
        Connection conn = (Connection) Proxy.newProxyInstance(
            JdbcBridgeUnitTest.class.getClassLoader(),
            new Class<?>[]{Connection.class},
            (proxy, method, args) -> {
                switch (method.getName()) {
                    case "getWarnings":
                        return w1;
                    case "clearWarnings":
                        cleared.set(true);
                        return null;
                    default:
                        return null;
                }
            }
        );

        ServerOutputCollector.OutputBuffer buf = new ServerOutputCollector.OutputBuffer();
        ServerOutputCollector.collectConnectionWarnings(conn, buf);
        assertEquals(List.of("conn notice 1", "conn notice 2"), buf.messages, "connection warnings collected");
        assertTrue(cleared.get(), "connection clearWarnings called");

        // Stop when buffer is already truncated.
        ServerOutputCollector.OutputBuffer truncBuf = new ServerOutputCollector.OutputBuffer();
        for (int i = 0; i < ServerOutputCollector.MAX_MESSAGES + 1; i++) {
            truncBuf.append("x" + i, false);
        }
        ServerOutputCollector.collectConnectionWarnings(conn, truncBuf);
        assertEquals(ServerOutputCollector.MAX_MESSAGES, truncBuf.messages.size(), "respects truncated buffer");
    }

    private static void testEnsureDbmsOutputEnabled() {
        // 1. Unsupported engine does nothing.
        List<String> mysqlCalls = new ArrayList<>();
        Connection mysqlConn = recordingConnection(true, sql -> {
            mysqlCalls.add(sql);
            return true;
        });
        ServerOutputCollector.SessionState mysqlState = new ServerOutputCollector.SessionState(
            "com.mysql.cj.jdbc.Driver",
            "jdbc:mysql://localhost/test",
            "MySQL"
        );
        ServerOutputCollector.ensureDbmsOutputEnabled(mysqlConn, mysqlState);
        assertTrue(mysqlCalls.isEmpty(), "mysql should not attempt DBMS_OUTPUT.ENABLE");

        // 2. Oracle succeeds via CallableStatement and is idempotent.
        List<String> oracleCalls = new ArrayList<>();
        Connection oracleConn = recordingConnection(true, sql -> {
            oracleCalls.add(sql);
            return true;
        });
        ServerOutputCollector.SessionState oracleState = new ServerOutputCollector.SessionState(
            "oracle.jdbc.OracleDriver",
            "jdbc:oracle:thin:@//localhost/ORCL",
            "Oracle"
        );
        ServerOutputCollector.ensureDbmsOutputEnabled(oracleConn, oracleState);
        ServerOutputCollector.ensureDbmsOutputEnabled(oracleConn, oracleState);
        assertEquals(List.of("CALL:{CALL DBMS_OUTPUT.ENABLE(1000000)}"), oracleCalls, "oracle enables once");

        // 3. Dameng falls back from Statement.execute to CallableStatement.
        List<String> dmCalls = new ArrayList<>();
        Connection dmConn = recordingConnection(true, sql -> {
            dmCalls.add(sql);
            if (sql.startsWith("STMT:")) {
                throw new SQLException("syntax rejected");
            }
            return true;
        });
        ServerOutputCollector.SessionState dmState = new ServerOutputCollector.SessionState(
            "dm.jdbc.driver.DmDriver",
            "jdbc:dm://localhost:5236",
            "DM DBMS"
        );
        ServerOutputCollector.ensureDbmsOutputEnabled(dmConn, dmState);
        assertEquals(
            List.of(
                "STMT:BEGIN DBMS_OUTPUT.ENABLE(1000000); END;",
                "CALL:{CALL DBMS_OUTPUT.ENABLE(1000000)}"
            ),
            dmCalls,
            "dameng fallback order"
        );

        // 4. PG-derived skips when autoCommit=false, succeeds when autoCommit=true.
        List<String> pgCalls = new ArrayList<>();
        Connection pgNoAutoCommit = recordingConnection(false, sql -> {
            pgCalls.add(sql);
            return true;
        });
        ServerOutputCollector.SessionState pgState = new ServerOutputCollector.SessionState(
            "org.opengauss.Driver",
            "jdbc:opengauss://localhost:5432/db",
            "openGauss"
        );
        ServerOutputCollector.ensureDbmsOutputEnabled(pgNoAutoCommit, pgState);
        assertTrue(pgCalls.isEmpty(), "pg-derived skips enable when autoCommit=false");
        Connection pgAutoCommit = recordingConnection(true, sql -> {
            pgCalls.add(sql);
            return true;
        });
        ServerOutputCollector.ensureDbmsOutputEnabled(pgAutoCommit, pgState);
        assertEquals(List.of("CALL:{CALL DBMS_OUTPUT.ENABLE(1000000)}"), pgCalls, "pg-derived enables on autoCommit");

        // 5. All candidates failing marks unavailable permanently.
        AtomicInteger attempts = new AtomicInteger();
        Connection failingConn = recordingConnection(true, sql -> {
            attempts.incrementAndGet();
            throw new SQLException("no dbms_output");
        });
        ServerOutputCollector.SessionState failState = new ServerOutputCollector.SessionState(
            "oracle.jdbc.OracleDriver",
            "jdbc:oracle:thin:@//localhost/ORCL",
            "Oracle"
        );
        ServerOutputCollector.ensureDbmsOutputEnabled(failingConn, failState);
        int firstAttempts = attempts.get();
        assertTrue(firstAttempts > 0, "tried candidates");
        ServerOutputCollector.ensureDbmsOutputEnabled(failingConn, failState);
        assertEquals(firstAttempts, attempts.get(), "does not retry after marked unavailable");
    }

    private static void testDrainDbmsOutput() throws Exception {
        // Basic drain: 2 lines (including empty) then status=1.
        List<String[]> rows = Arrays.asList(
            new String[]{"hello dbms", "0"},
            new String[]{"", "0"},
            new String[]{null, "1"}
        );
        ServerOutputCollector.SessionState state = new ServerOutputCollector.SessionState(
            "oracle.jdbc.OracleDriver",
            "jdbc:oracle:thin:@//localhost/ORCL",
            "Oracle"
        );
        List<String> calls = new ArrayList<>();
        Connection conn = dbmsOutputConnection(true, rows, calls, Set.of());
        ServerOutputCollector.ensureDbmsOutputEnabled(recordingConnection(true, sql -> true), state);
        calls.clear();

        ServerOutputCollector.OutputBuffer buf = new ServerOutputCollector.OutputBuffer();
        ServerOutputCollector.drainDbmsOutput(() -> {}, conn, state, buf);
        assertEquals(List.of("hello dbms", ""), buf.messages, "drained lines with empty line");
        assertFalse(buf.truncated, "not truncated");
        assertEquals("{CALL DBMS_OUTPUT.GET_LINE(?, ?)}", state.getLineCall, "getLineCall cached");

        // Fallback to PL/SQL block when callable fails before draining any line.
        List<String> fallbackCalls = new ArrayList<>();
        Connection fallbackConn = dbmsOutputConnection(
            true,
            Arrays.asList(new String[]{"from block", "0"}, new String[]{null, "1"}),
            fallbackCalls,
            Set.of("{CALL DBMS_OUTPUT.GET_LINE(?, ?)}")
        );
        ServerOutputCollector.SessionState fallbackState = new ServerOutputCollector.SessionState(
            "oracle.jdbc.OracleDriver",
            "jdbc:oracle:thin:@//localhost/ORCL",
            "Oracle"
        );
        ServerOutputCollector.ensureDbmsOutputEnabled(recordingConnection(true, sql -> true), fallbackState);
        ServerOutputCollector.OutputBuffer fallbackBuf = new ServerOutputCollector.OutputBuffer();
        ServerOutputCollector.drainDbmsOutput(() -> {}, fallbackConn, fallbackState, fallbackBuf);
        assertEquals(List.of("from block"), fallbackBuf.messages, "fallback drained from BEGIN block");
        assertEquals("BEGIN DBMS_OUTPUT.GET_LINE(?, ?); END;", fallbackState.getLineCall, "fallback cached");

        // CancelCheck throws InterruptedIOException.
        assertThrows(
            InterruptedIOException.class,
            () -> ServerOutputCollector.drainDbmsOutput(
                () -> {
                    throw new InterruptedIOException("cancelled");
                },
                conn,
                state,
                new ServerOutputCollector.OutputBuffer()
            ),
            "cancel check propagates InterruptedIOException"
        );

        // PG-derived skips drain when autoCommit=false.
        ServerOutputCollector.SessionState pgState = new ServerOutputCollector.SessionState(
            "org.opengauss.Driver",
            "jdbc:opengauss://localhost:5432/db",
            "openGauss"
        );
        ServerOutputCollector.ensureDbmsOutputEnabled(recordingConnection(true, sql -> true), pgState);
        List<String> pgCalls = new ArrayList<>();
        Connection pgNoAutoCommit = dbmsOutputConnection(false, rows, pgCalls, Set.of());
        ServerOutputCollector.drainDbmsOutput(() -> {}, pgNoAutoCommit, pgState, new ServerOutputCollector.OutputBuffer());
        assertTrue(pgCalls.isEmpty(), "pg-derived skips drain when autoCommit=false");
    }

    private static void testWireWrite() throws IOException {
        // Null buffer
        ByteArrayOutputStream nullOut = new ByteArrayOutputStream();
        try (DataOutputStream dos = new DataOutputStream(nullOut)) {
            ServerOutputCollector.write(dos, null);
        }
        try (DataInputStream dis = new DataInputStream(new ByteArrayInputStream(nullOut.toByteArray()))) {
            assertEquals(0, dis.readInt(), "null buffer count");
            assertFalse(dis.readBoolean(), "null buffer truncated");
            assertEquals(0, dis.available(), "no trailing bytes");
        }

        // Populated buffer with ASCII + Unicode + truncated flag
        ServerOutputCollector.OutputBuffer buf = new ServerOutputCollector.OutputBuffer();
        buf.append("ok", false);
        buf.append("达梦输出🚀", false);
        buf.truncated = true;

        ByteArrayOutputStream out = new ByteArrayOutputStream();
        try (DataOutputStream dos = new DataOutputStream(out)) {
            ServerOutputCollector.write(dos, buf);
        }
        try (DataInputStream dis = new DataInputStream(new ByteArrayInputStream(out.toByteArray()))) {
            assertEquals(2, dis.readInt(), "message count");
            for (String expected : List.of("ok", "达梦输出🚀")) {
                int len = dis.readInt();
                byte[] bytes = dis.readNBytes(len);
                assertEquals(expected, new String(bytes, StandardCharsets.UTF_16BE), "UTF-16BE payload");
            }
            assertTrue(dis.readBoolean(), "truncated flag encoded");
            assertEquals(0, dis.available(), "no trailing bytes");
        }
    }

    @FunctionalInterface
    private interface SqlHandler {
        boolean handle(String taggedSql) throws SQLException;
    }

    private static Connection recordingConnection(boolean autoCommit, SqlHandler handler) {
        return (Connection) Proxy.newProxyInstance(
            JdbcBridgeUnitTest.class.getClassLoader(),
            new Class<?>[]{Connection.class},
            (proxy, method, args) -> {
                switch (method.getName()) {
                    case "getAutoCommit":
                        return autoCommit;
                    case "prepareCall": {
                        String sql = (String) args[0];
                        return Proxy.newProxyInstance(
                            JdbcBridgeUnitTest.class.getClassLoader(),
                            new Class<?>[]{CallableStatement.class},
                            (csProxy, csMethod, csArgs) -> {
                                if ("execute".equals(csMethod.getName())) {
                                    return handler.handle("CALL:" + sql);
                                }
                                return null;
                            }
                        );
                    }
                    case "createStatement":
                        return Proxy.newProxyInstance(
                            JdbcBridgeUnitTest.class.getClassLoader(),
                            new Class<?>[]{Statement.class},
                            (stProxy, stMethod, stArgs) -> {
                                if ("execute".equals(stMethod.getName())) {
                                    return handler.handle("STMT:" + stArgs[0]);
                                }
                                return null;
                            }
                        );
                    default:
                        return null;
                }
            }
        );
    }

    private static Connection dbmsOutputConnection(
        boolean autoCommit,
        List<String[]> rows,
        List<String> calls,
        Set<String> failingCalls
    ) {
        return (Connection) Proxy.newProxyInstance(
            JdbcBridgeUnitTest.class.getClassLoader(),
            new Class<?>[]{Connection.class},
            (proxy, method, args) -> {
                switch (method.getName()) {
                    case "getAutoCommit":
                        return autoCommit;
                    case "prepareCall": {
                        String sql = (String) args[0];
                        calls.add(sql);
                        AtomicInteger idx = new AtomicInteger(-1);
                        Map<Integer, Integer> registeredTypes = new HashMap<>();
                        return Proxy.newProxyInstance(
                            JdbcBridgeUnitTest.class.getClassLoader(),
                            new Class<?>[]{CallableStatement.class},
                            (csProxy, csMethod, csArgs) -> {
                                switch (csMethod.getName()) {
                                    case "registerOutParameter":
                                        registeredTypes.put((Integer) csArgs[0], (Integer) csArgs[1]);
                                        return null;
                                    case "execute":
                                        if (failingCalls.contains(sql)) {
                                            throw new SQLException("call rejected: " + sql);
                                        }
                                        assertEquals(Types.VARCHAR, registeredTypes.get(1), "param 1 type");
                                        assertEquals(Types.INTEGER, registeredTypes.get(2), "param 2 type");
                                        idx.incrementAndGet();
                                        return true;
                                    case "getString": {
                                        int i = idx.get();
                                        return i < rows.size() ? rows.get(i)[0] : null;
                                    }
                                    case "getInt": {
                                        int i = idx.get();
                                        return i < rows.size() ? Integer.parseInt(rows.get(i)[1]) : 1;
                                    }
                                    case "wasNull":
                                        return false;
                                    default:
                                        return null;
                                }
                            }
                        );
                    }
                    default:
                        return null;
                }
            }
        );
    }

    // -----------------------------------------------------------------------
    // DamengTls tests
    // -----------------------------------------------------------------------

    private static Connection dmTlsConnection(int sslEncrypt, SQLException unwrapError, ClassLoader loader) {
        return (Connection) Proxy.newProxyInstance(
            loader,
            new Class<?>[]{Connection.class},
            (proxy, method, args) -> {
                if ("unwrap".equals(method.getName())) {
                    if (unwrapError != null) {
                        throw unwrapError;
                    }
                    return new DmdbConnection(sslEncrypt);
                }
                if ("isWrapperFor".equals(method.getName())) {
                    return unwrapError == null && args[0] == DmdbConnection.class;
                }
                return null;
            }
        );
    }

    private static void testDamengTlsVerifyModes() throws Exception {
        ClassLoader loader = JdbcBridgeUnitTest.class.getClassLoader();
        DamengTls.verify(dmTlsConnection(1, null, loader)); // MUTUAL_TLS
        DamengTls.verify(dmTlsConnection(5, null, loader)); // SERVER_AUTHENTICATED_TLS

        assertThrows(
            DamengTls.VerificationException.class,
            () -> DamengTls.verify(dmTlsConnection(0, null, loader)),
            "unencrypted mode 0 must throw VerificationException"
        );
        assertThrows(
            DamengTls.VerificationException.class,
            () -> DamengTls.verify(dmTlsConnection(2, null, loader)),
            "non-cert encryption mode 2 must throw VerificationException"
        );
    }

    private static void testDamengTlsVerifyFailurePaths() {
        ClassLoader loader = JdbcBridgeUnitTest.class.getClassLoader();
        assertThrows(
            DamengTls.VerificationException.class,
            () -> DamengTls.verify(dmTlsConnection(1, new SQLException("cannot unwrap"), loader)),
            "unwrap SQLException must throw VerificationException"
        );
        // Platform class loader cannot see test stub dm.jdbc.driver.DmdbConnection.
        assertThrows(
            DamengTls.VerificationException.class,
            () -> DamengTls.verify(dmTlsConnection(1, null, ClassLoader.getPlatformClassLoader())),
            "missing DmdbConnection class must throw VerificationException"
        );
    }

    private static void deleteRecursively(Path root) throws IOException {
        if (!Files.exists(root)) return;
        try (var stream = Files.walk(root)) {
            stream.sorted((a, b) -> b.compareTo(a)).forEach(p -> {
                try {
                    Files.deleteIfExists(p);
                } catch (IOException ignored) {
                }
            });
        }
    }
}
