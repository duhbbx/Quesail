package app.quesail.jdbc;

import java.io.*;
import java.lang.reflect.*;
import java.nio.charset.StandardCharsets;
import java.util.*;

/** Zero-compile-dependency reflection bridge for Jaybird 6 Services/Events/Trace APIs. */
final class FirebirdServices {
    private static final int MAX_LOG_BYTES = 1024 * 1024;
    private static final int MAX_TRACE_BYTES = 512 * 1024;

    static final int ACTION_BACKUP = 1;
    static final int ACTION_RESTORE = 2;
    static final int ACTION_SWEEP = 3;
    static final int ACTION_VALIDATE = 4;
    static final int ACTION_STATISTICS = 5;
    static final int ACTION_CREATE_DB = 6;
    static final int ACTION_MAINTENANCE_MODE = 7;
    static final int ACTION_LISTEN_EVENTS = 8;
    static final int ACTION_CAPTURE_TRACE = 9;

    private FirebirdServices() {}

    private static final class BoundedOutputStream extends OutputStream {
        private final ByteArrayOutputStream buf = new ByteArrayOutputStream();
        private final int limit;
        private boolean truncated;

        BoundedOutputStream(int limit) { this.limit = limit; }

        @Override
        public synchronized void write(int b) {
            if (buf.size() < limit) buf.write(b);
            else truncated = true;
        }

        @Override
        public synchronized void write(byte[] b, int off, int len) {
            int avail = limit - buf.size();
            if (avail <= 0) { truncated = true; return; }
            if (len > avail) { buf.write(b, off, avail); truncated = true; }
            else buf.write(b, off, len);
        }

        synchronized String text() {
            String s = buf.toString(StandardCharsets.UTF_8);
            return truncated ? (s + "\n[输出已截断]") : s;
        }

        synchronized int size() { return buf.size(); }
    }

    private static void invoke(Object target, String name, Class<?>[] types, Object... args) throws Exception {
        Method m = target.getClass().getMethod(name, types);
        try {
            m.invoke(target, args);
        } catch (InvocationTargetException e) {
            Throwable cause = e.getCause();
            if (cause instanceof Exception ex) throw ex;
            throw e;
        }
    }

    private static Object invokeRet(Object target, String name, Class<?>[] types, Object... args) throws Exception {
        Method m = target.getClass().getMethod(name, types);
        try {
            return m.invoke(target, args);
        } catch (InvocationTargetException e) {
            Throwable cause = e.getCause();
            if (cause instanceof Exception ex) throw ex;
            throw e;
        }
    }

    private static int intConst(ClassLoader loader, String className, String field) throws Exception {
        Class<?> cls = Class.forName(className, true, loader);
        return cls.getField(field).getInt(null);
    }

    private static void configureService(Object svc, String host, int port, String database,
                                         String user, String password, OutputStream logger) throws Exception {
        invoke(svc, "setHost", new Class<?>[]{String.class}, host);
        invoke(svc, "setPort", new Class<?>[]{int.class}, port);
        invoke(svc, "setUser", new Class<?>[]{String.class}, user);
        invoke(svc, "setPassword", new Class<?>[]{String.class}, password);
        if (database != null && !database.isEmpty())
            invoke(svc, "setDatabase", new Class<?>[]{String.class}, database);
        if (logger != null)
            invoke(svc, "setLogger", new Class<?>[]{OutputStream.class}, logger);
    }

    private static String jsonEscape(String s) {
        if (s == null) return "";
        StringBuilder sb = new StringBuilder(s.length() + 8);
        for (int i = 0; i < s.length(); ++i) {
            char ch = s.charAt(i);
            switch (ch) {
                case '\\' -> sb.append("\\\\");
                case '"' -> sb.append("\\\"");
                case '\n' -> sb.append("\\n");
                case '\r' -> sb.append("\\r");
                case '\t' -> sb.append("\\t");
                default -> {
                    if (ch < 0x20) sb.append(String.format("\\u%04x", (int) ch));
                    else sb.append(ch);
                }
            }
        }
        return sb.toString();
    }

    static String execute(ClassLoader loader, int action, String host, int port, String database,
                          String user, String password, String arg1, String arg2,
                          int flag1, int flag2, int timeoutMs) throws Exception {
        Thread thread = Thread.currentThread();
        ClassLoader prev = thread.getContextClassLoader();
        thread.setContextClassLoader(loader);
        try {
            return switch (action) {
                case ACTION_BACKUP -> backup(loader, host, port, database, user, password, arg1, flag1);
                case ACTION_RESTORE -> restore(loader, host, port, user, password, arg1, arg2, flag1, flag2);
                case ACTION_SWEEP -> sweep(loader, host, port, database, user, password);
                case ACTION_VALIDATE -> validate(loader, host, port, database, user, password, flag1);
                case ACTION_STATISTICS -> statistics(loader, host, port, database, user, password, flag1);
                case ACTION_CREATE_DB -> createDatabase(loader, host, port, database, user, password, arg2, flag1);
                case ACTION_MAINTENANCE_MODE -> maintenanceMode(loader, host, port, database, user, password, flag1, flag2);
                case ACTION_LISTEN_EVENTS -> listenEvents(loader, host, port, database, user, password, arg1, flag1, timeoutMs);
                case ACTION_CAPTURE_TRACE -> captureTrace(loader, host, port, database, user, password, arg1, timeoutMs);
                default -> throw new IOException("未知 Firebird 服务操作：" + action);
            };
        } finally {
            thread.setContextClassLoader(prev);
        }
    }

    private static String backup(ClassLoader loader, String host, int port, String database,
                                 String user, String password, String outputFile, int options) throws Exception {
        if (outputFile == null || outputFile.isEmpty())
            throw new IOException("请指定 Firebird 备份输出文件路径");
        Class<?> cls = Class.forName("org.firebirdsql.management.FBStreamingBackupManager", true, loader);
        Object mgr = cls.getDeclaredConstructor().newInstance();
        BoundedOutputStream log = new BoundedOutputStream(MAX_LOG_BYTES);
        configureService(mgr, host, port, database, user, password, log);
        invoke(mgr, "setVerbose", new Class<?>[]{boolean.class}, true);
        try (FileOutputStream fos = new FileOutputStream(outputFile)) {
            invoke(mgr, "setBackupOutputStream", new Class<?>[]{OutputStream.class}, fos);
            invoke(mgr, "backupDatabase", new Class<?>[]{int.class}, options);
            fos.flush();
        }
        String text = log.text().trim();
        return text.isEmpty() ? "OK" : text;
    }

    private static String restore(ClassLoader loader, String host, int port, String user, String password,
                                  String inputFile, String targetDatabase, int replaceFlag, int pageSize) throws Exception {
        if (inputFile == null || inputFile.isEmpty())
            throw new IOException("请指定 Firebird .fbk 备份文件路径");
        if (targetDatabase == null || targetDatabase.isEmpty())
            throw new IOException("请指定恢复目标数据库路径");
        Class<?> cls = Class.forName("org.firebirdsql.management.FBStreamingBackupManager", true, loader);
        Object mgr = cls.getDeclaredConstructor().newInstance();
        BoundedOutputStream log = new BoundedOutputStream(MAX_LOG_BYTES);
        configureService(mgr, host, port, targetDatabase, user, password, log);
        invoke(mgr, "setVerbose", new Class<?>[]{boolean.class}, true);
        invoke(mgr, "setRestoreReplace", new Class<?>[]{boolean.class}, replaceFlag != 0);
        if (pageSize > 0)
            invoke(mgr, "setRestorePageSize", new Class<?>[]{int.class}, pageSize);
        try (FileInputStream fis = new FileInputStream(inputFile)) {
            invoke(mgr, "setRestoreInputStream", new Class<?>[]{InputStream.class}, fis);
            invoke(mgr, "restoreDatabase", new Class<?>[]{int.class}, 0);
        }
        String text = log.text().trim();
        return text.isEmpty() ? "OK" : text;
    }

    private static String sweep(ClassLoader loader, String host, int port, String database,
                                String user, String password) throws Exception {
        Class<?> cls = Class.forName("org.firebirdsql.management.FBMaintenanceManager", true, loader);
        Object mgr = cls.getDeclaredConstructor().newInstance();
        BoundedOutputStream log = new BoundedOutputStream(MAX_LOG_BYTES);
        configureService(mgr, host, port, database, user, password, log);
        invoke(mgr, "sweepDatabase", new Class<?>[]{});
        String text = log.text().trim();
        return text.isEmpty() ? "OK" : text;
    }

    private static String validate(ClassLoader loader, String host, int port, String database,
                                   String user, String password, int readOnlyCheck) throws Exception {
        Class<?> cls = Class.forName("org.firebirdsql.management.FBMaintenanceManager", true, loader);
        Object mgr = cls.getDeclaredConstructor().newInstance();
        BoundedOutputStream log = new BoundedOutputStream(MAX_LOG_BYTES);
        configureService(mgr, host, port, database, user, password, log);
        int flags = readOnlyCheck != 0
            ? intConst(loader, "org.firebirdsql.management.MaintenanceManager", "VALIDATE_READ_ONLY")
            : intConst(loader, "org.firebirdsql.management.MaintenanceManager", "VALIDATE_FULL");
        invoke(mgr, "validateDatabase", new Class<?>[]{int.class}, flags);
        String text = log.text().trim();
        return text.isEmpty() ? "OK" : text;
    }

    private static String statistics(ClassLoader loader, String host, int port, String database,
                                     String user, String password, int options) throws Exception {
        Class<?> cls = Class.forName("org.firebirdsql.management.FBStatisticsManager", true, loader);
        Object mgr = cls.getDeclaredConstructor().newInstance();
        BoundedOutputStream log = new BoundedOutputStream(MAX_LOG_BYTES);
        configureService(mgr, host, port, database, user, password, log);
        if (options <= 0) {
            options = intConst(loader, "org.firebirdsql.management.StatisticsManager", "DATA_TABLE_STATISTICS")
                    | intConst(loader, "org.firebirdsql.management.StatisticsManager", "INDEX_STATISTICS")
                    | intConst(loader, "org.firebirdsql.management.StatisticsManager", "RECORD_VERSION_STATISTICS");
        }
        invoke(mgr, "getDatabaseStatistics", new Class<?>[]{int.class}, options);
        return log.text();
    }

    private static String createDatabase(ClassLoader loader, String host, int port, String database,
                                         String user, String password, String charset, int pageSize) throws Exception {
        if (database == null || database.isEmpty())
            throw new IOException("请指定要创建的 Firebird 数据库路径");
        Class<?> cls = Class.forName("org.firebirdsql.management.FBManager", true, loader);
        Object mgr = cls.getDeclaredConstructor().newInstance();
        invoke(mgr, "setType", new Class<?>[]{String.class}, "PURE_JAVA");
        invoke(mgr, "setServer", new Class<?>[]{String.class}, host);
        invoke(mgr, "setPort", new Class<?>[]{int.class}, port);
        invoke(mgr, "setDefaultCharacterSet", new Class<?>[]{String.class},
               (charset == null || charset.isEmpty()) ? "UTF8" : charset);
        invoke(mgr, "setPageSize", new Class<?>[]{int.class}, pageSize > 0 ? pageSize : 8192);
        invoke(mgr, "start", new Class<?>[]{});
        try {
            invoke(mgr, "createDatabase", new Class<?>[]{String.class, String.class, String.class},
                   database, user, password);
        } finally {
            try { invoke(mgr, "stop", new Class<?>[]{}); } catch (Exception ignored) {}
        }
        return "OK";
    }

    private static String maintenanceMode(ClassLoader loader, String host, int port, String database,
                                          String user, String password, int mode, int value) throws Exception {
        Class<?> cls = Class.forName("org.firebirdsql.management.FBMaintenanceManager", true, loader);
        Object mgr = cls.getDeclaredConstructor().newInstance();
        BoundedOutputStream log = new BoundedOutputStream(MAX_LOG_BYTES);
        configureService(mgr, host, port, database, user, password, log);
        switch (mode) {
            case 1 -> invoke(mgr, "bringDatabaseOnline", new Class<?>[]{});
            case 2 -> invoke(mgr, "shutdownDatabase", new Class<?>[]{int.class, int.class},
                             intConst(loader, "org.firebirdsql.management.MaintenanceManager", "SHUTDOWN_FORCE"), 5);
            case 3 -> invoke(mgr, "setForcedWrites", new Class<?>[]{boolean.class}, value != 0);
            case 4 -> invoke(mgr, "setDatabaseAccessMode", new Class<?>[]{int.class},
                             value != 0
                                 ? intConst(loader, "org.firebirdsql.management.MaintenanceManager", "ACCESS_MODE_READ_ONLY")
                                 : intConst(loader, "org.firebirdsql.management.MaintenanceManager", "ACCESS_MODE_READ_WRITE"));
            default -> throw new IOException("不支持的 Firebird 维护模式：" + mode);
        }
        String text = log.text().trim();
        return text.isEmpty() ? "OK" : text;
    }

    private static String listenEvents(ClassLoader loader, String host, int port, String database,
                                       String user, String password, String eventList,
                                       int maxEvents, int timeoutMs) throws Exception {
        String[] raw = (eventList == null ? "" : eventList).split("[,;\\r\\n]+");
        List<String> names = new ArrayList<>();
        for (String item : raw) {
            String trimmed = item.trim();
            if (!trimmed.isEmpty() && !names.contains(trimmed)) names.add(trimmed);
            if (names.size() >= 64) break;
        }
        if (names.isEmpty()) throw new IOException("请至少指定一个 Firebird 事件名称");

        Class<?> mgrCls = Class.forName("org.firebirdsql.event.FBEventManager", true, loader);
        Class<?> listenerCls = Class.forName("org.firebirdsql.event.EventListener", true, loader);
        Class<?> dbEventCls = Class.forName("org.firebirdsql.event.DatabaseEvent", true, loader);
        java.lang.reflect.Method getEventName = dbEventCls.getMethod("getEventName");
        java.lang.reflect.Method getEventCount = dbEventCls.getMethod("getEventCount");
        Object mgr = mgrCls.getDeclaredConstructor().newInstance();
        invoke(mgr, "setServerName", new Class<?>[]{String.class}, host);
        invoke(mgr, "setPortNumber", new Class<?>[]{int.class}, port);
        invoke(mgr, "setUser", new Class<?>[]{String.class}, user);
        invoke(mgr, "setPassword", new Class<?>[]{String.class}, password);
        invoke(mgr, "setDatabaseName", new Class<?>[]{String.class}, database);

        List<String> events = Collections.synchronizedList(new ArrayList<>());
        Object lock = new Object();
        int cap = maxEvents > 0 ? Math.min(maxEvents, 500) : 200;
        Object listener = Proxy.newProxyInstance(loader, new Class<?>[]{listenerCls}, (proxy, method, args) -> {
            String mName = method.getName();
            if ("hashCode".equals(mName)) return System.identityHashCode(proxy);
            if ("equals".equals(mName)) return proxy == (args != null && args.length == 1 ? args[0] : null);
            if ("toString".equals(mName)) return "QuesailFirebirdEventListener";
            if ("eventOccurred".equals(mName) && args != null && args.length == 1 && args[0] != null) {
                String evName = String.valueOf(getEventName.invoke(args[0]));
                Object cnt = getEventCount.invoke(args[0]);
                long ts = System.currentTimeMillis();
                synchronized (lock) {
                    if (events.size() < cap) {
                        events.add("{\"name\":\"" + jsonEscape(evName) + "\",\"count\":" + cnt + ",\"timeMs\":" + ts + "}");
                        if (events.size() >= cap) lock.notifyAll();
                    }
                }
            }
            return null;
        });

        long boundedMs = Math.min(Math.max(timeoutMs, 200), 15000);
        invoke(mgr, "connect", new Class<?>[]{});
        try {
            for (String n : names) invoke(mgr, "addEventListener", new Class<?>[]{String.class, listenerCls}, n, listener);
            long deadline = System.currentTimeMillis() + boundedMs;
            synchronized (lock) {
                while (events.size() < cap) {
                    long remain = deadline - System.currentTimeMillis();
                    if (remain <= 0) break;
                    lock.wait(remain);
                }
            }
        } finally {
            for (String n : names) {
                try { invoke(mgr, "removeEventListener", new Class<?>[]{String.class, listenerCls}, n, listener); }
                catch (Exception ignored) {}
            }
            try { invoke(mgr, "disconnect", new Class<?>[]{}); } catch (Exception ignored) {}
        }
        return "[" + String.join(",", events) + "]";
    }

    private static String captureTrace(ClassLoader loader, String host, int port, String database,
                                       String user, String password, String configOverride, int timeoutMs) throws Exception {
        Class<?> cls = Class.forName("org.firebirdsql.management.FBTraceManager", true, loader);
        Object mgr = cls.getDeclaredConstructor().newInstance();
        BoundedOutputStream log = new BoundedOutputStream(MAX_TRACE_BYTES);
        configureService(mgr, host, port, database, user, password, log);
        String config = (configOverride != null && !configOverride.trim().isEmpty())
            ? configOverride
            : "database\n{\n  enabled = true\n  log_statement_finish = true\n  log_transactions = true\n  log_errors = true\n  time_threshold = 0\n  max_sql_length = 4096\n}\n";
        String sessionName = "quesail_trace_" + System.currentTimeMillis();
        long boundedMs = Math.min(Math.max(timeoutMs, 500), 15000);
        Thread worker = new Thread(() -> {
            Thread.currentThread().setContextClassLoader(loader);
            try {
                invoke(mgr, "startTraceSession", new Class<?>[]{String.class, String.class}, sessionName, config);
            } catch (Exception ignored) {}
        }, "quesail-fb-trace");
        worker.setDaemon(true);
        worker.start();
        try {
            long deadline = System.currentTimeMillis() + boundedMs;
            while (System.currentTimeMillis() < deadline && log.size() < MAX_TRACE_BYTES) {
                Thread.sleep(Math.min(150, Math.max(10, deadline - System.currentTimeMillis())));
            }
        } finally {
            try {
                Object sid = invokeRet(mgr, "getSessionId", new Class<?>[]{String.class}, sessionName);
                if (sid instanceof Integer id && id > 0)
                    invoke(mgr, "stopTraceSession", new Class<?>[]{int.class}, id);
            } catch (Exception ignored) {}
            worker.join(1500);
        }
        return log.text();
    }
}
