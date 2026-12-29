package app.quesail.jdbc;

import java.io.DataOutputStream;
import java.io.IOException;
import java.io.InterruptedIOException;
import java.nio.charset.StandardCharsets;
import java.sql.CallableStatement;
import java.sql.Connection;
import java.sql.SQLException;
import java.sql.SQLWarning;
import java.sql.Statement;
import java.sql.Types;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

/** Bounded collector for JDBC SQLWarnings and server-side DBMS_OUTPUT buffers. */
final class ServerOutputCollector {
    static final int MAX_MESSAGES = 500;
    static final int MAX_TOTAL_BYTES = 256 * 1024;
    static final int MAX_LINE_CHARS = 4096;

    @FunctionalInterface
    interface CancelCheck {
        void check() throws InterruptedIOException;
    }

    static final class SessionState {
        private static final int UNTRIED = 0;
        private static final int ENABLED = 1;
        private static final int UNAVAILABLE = 2;

        final String driverClass;
        final String url;
        final String product;
        int dbmsOutputState = UNTRIED;

        SessionState(String driverClass, String url, String product) {
            this.driverClass = driverClass == null ? "" : driverClass;
            this.url = url == null ? "" : url;
            this.product = product == null ? "" : product;
        }

        boolean supportsDbmsOutput() {
            String dc = driverClass.toLowerCase(Locale.ROOT);
            String u = url.toLowerCase(Locale.ROOT);
            String p = product.toLowerCase(Locale.ROOT);
            return dc.startsWith("oracle.jdbc.") || u.startsWith("jdbc:oracle:") || p.contains("oracle")
                || dc.equals("dm.jdbc.driver.dmdriver") || u.startsWith("jdbc:dm:")
                || dc.equals("com.yashandb.jdbc.driver") || u.startsWith("jdbc:yasdb:")
                || dc.equals("com.oceanbase.jdbc.driver") || u.startsWith("jdbc:oceanbase:")
                || dc.equals("com.ibm.db2.jcc.db2driver") || u.startsWith("jdbc:db2:")
                || dc.equals("csii.sundb.jdbc.sundbdriver")
                || dc.equals("sunje.goldilocks.jdbc.goldilocksdriver")
                || dc.equals("com.oscar.driver")
                || dc.equals("com.kingbase8.driver") || u.startsWith("jdbc:kingbase8:")
                || dc.contains("opengauss") || dc.contains("gaussdb") || dc.contains("gauss200");
        }

        boolean isPgDerived() {
            String dc = driverClass.toLowerCase(Locale.ROOT);
            String u = url.toLowerCase(Locale.ROOT);
            String p = product.toLowerCase(Locale.ROOT);
            return dc.contains("postgresql") || dc.contains("kingbase") || dc.contains("opengauss")
                || dc.contains("gaussdb") || dc.contains("gauss200") || dc.contains("uxdb")
                || u.startsWith("jdbc:postgresql:") || u.startsWith("jdbc:kingbase8:")
                || u.startsWith("jdbc:opengauss:") || u.startsWith("jdbc:gaussdb:")
                || u.startsWith("jdbc:uxdb:")
                || p.equals("postgresql");
        }
    }

    static final class OutputBuffer {
        final List<String> messages = new ArrayList<>();
        int totalBytes = 0;
        boolean truncated = false;

        void append(String raw, boolean allowEmpty) {
            if (raw == null) {
                if (!allowEmpty) return;
                raw = "";
            }
            String text = raw.replace("\r\n", "\n").replace('\r', '\n');
            while (text.endsWith("\n")) {
                text = text.substring(0, text.length() - 1);
            }
            if (!allowEmpty && text.trim().isEmpty()) {
                return;
            }
            if (text.length() > MAX_LINE_CHARS) {
                int end = MAX_LINE_CHARS - 1;
                if (end > 0 && Character.isHighSurrogate(text.charAt(end - 1))) {
                    --end;
                }
                text = text.substring(0, end) + "…";
            }
            if (messages.size() >= MAX_MESSAGES) {
                truncated = true;
                return;
            }
            int cost = text.length() * 2 + 32;
            if (totalBytes + cost > MAX_TOTAL_BYTES) {
                truncated = true;
                return;
            }
            totalBytes += cost;
            messages.add(text);
        }
    }

    private ServerOutputCollector() {}

    private static boolean isAutoCommitSafe(Connection connection) {
        try {
            return connection.getAutoCommit();
        } catch (SQLException ignored) {
            return false;
        }
    }

    static void ensureDbmsOutputEnabled(Connection connection, SessionState state) {
        if (state == null || state.dbmsOutputState != SessionState.UNTRIED || !state.supportsDbmsOutput()) {
            return;
        }
        if (state.isPgDerived() && !isAutoCommitSafe(connection)) {
            return;
        }
        for (String call : new String[]{"{CALL DBMS_OUTPUT.ENABLE(1000000)}", "{CALL DBMS_OUTPUT.ENABLE(20000)}"}) {
            try (CallableStatement cs = connection.prepareCall(call)) {
                cs.execute();
                state.dbmsOutputState = SessionState.ENABLED;
                return;
            } catch (SQLException ignored) {
                // Try smaller buffer fallback or mark unavailable below.
            } catch (Throwable ignored) {
                state.dbmsOutputState = SessionState.UNAVAILABLE;
                return;
            }
        }
        state.dbmsOutputState = SessionState.UNAVAILABLE;
    }

    static void collectWarnings(Statement statement, OutputBuffer buffer) {
        if (statement == null || buffer == null) return;
        try {
            for (SQLWarning w = statement.getWarnings(); w != null; w = w.getNextWarning()) {
                buffer.append(w.getMessage(), false);
                if (buffer.truncated) break;
            }
            statement.clearWarnings();
        } catch (SQLException | AbstractMethodError | UnsupportedOperationException ignored) {
        }
    }

    static void collectConnectionWarnings(Connection connection, OutputBuffer buffer) {
        if (connection == null || buffer == null) return;
        try {
            for (SQLWarning w = connection.getWarnings(); w != null; w = w.getNextWarning()) {
                buffer.append(w.getMessage(), false);
                if (buffer.truncated) break;
            }
            connection.clearWarnings();
        } catch (SQLException | AbstractMethodError | UnsupportedOperationException ignored) {
        }
    }

    static void drainDbmsOutput(CancelCheck cancelCheck, Connection connection, SessionState state, OutputBuffer buffer)
        throws InterruptedIOException {
        if (state == null || state.dbmsOutputState != SessionState.ENABLED || buffer == null) {
            return;
        }
        if (state.isPgDerived() && !isAutoCommitSafe(connection)) {
            return;
        }
        try (CallableStatement cs = connection.prepareCall("{CALL DBMS_OUTPUT.GET_LINE(?, ?)}")) {
            cs.registerOutParameter(1, Types.VARCHAR);
            cs.registerOutParameter(2, Types.INTEGER);
            for (int i = 0; i <= MAX_MESSAGES; ++i) {
                cancelCheck.check();
                cs.execute();
                int status = cs.getInt(2);
                if (cs.wasNull() || status != 0) {
                    break;
                }
                if (i == MAX_MESSAGES) {
                    buffer.truncated = true;
                    break;
                }
                buffer.append(cs.getString(1), true);
                if (buffer.truncated) {
                    break;
                }
            }
        } catch (InterruptedIOException cancelled) {
            throw cancelled;
        } catch (SQLException ignored) {
            if (state.isPgDerived()) {
                state.dbmsOutputState = SessionState.UNAVAILABLE;
            }
        } catch (Throwable ignored) {
        }
    }

    static void write(DataOutputStream out, OutputBuffer buffer) throws IOException {
        if (buffer == null) {
            out.writeInt(0);
            out.writeBoolean(false);
            return;
        }
        out.writeInt(buffer.messages.size());
        for (String message : buffer.messages) {
            byte[] bytes = (message == null ? "" : message).getBytes(StandardCharsets.UTF_16BE);
            out.writeInt(bytes.length);
            out.write(bytes);
        }
        out.writeBoolean(buffer.truncated);
    }
}
