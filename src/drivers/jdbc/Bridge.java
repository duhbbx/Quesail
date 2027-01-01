package app.quesail.jdbc;

import java.io.*;
import java.lang.management.*;
import java.math.BigDecimal;
import java.net.Authenticator;
import java.net.InetAddress;
import java.net.PasswordAuthentication;
import java.net.ServerSocket;
import java.net.Socket;
import java.net.URL;
import java.net.URLClassLoader;
import java.nio.charset.StandardCharsets;
import java.nio.file.Path;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.nio.file.attribute.PosixFilePermissions;
import java.security.MessageDigest;
import java.security.SecureRandom;
import java.sql.*;
import java.util.*;
import java.util.concurrent.*;
import java.util.concurrent.atomic.AtomicInteger;

/** Binary JDBC bridge. DataInputStream matches Qt's big-endian QDataStream 5.15. */
public final class Bridge {
    private static final int MAX_FRAME = 64 * 1024 * 1024;
    private static final int MAX_COLUMNS = 4096;
    private static final int CANCEL = 0, OPEN = 1, CLOSE = 2, QUERY = 3, AUTO_COMMIT = 4;
    private static final int COMMIT = 5, ROLLBACK = 6, TABLES = 7, METADATA = 8, DAMENG_PLAN_TEXT = 9, IRIS_SOURCE = 10;
    private static final int DB2_SCHEMA_DDL = 11, DB2_DROP_SCHEMA = 12, ROUTINE_CALL = 13, YASHAN_DEBUG = 14,
        DB2_TABLE_DDL = 15, SET_SCHEMA = 16, PAGE = 17, SERIALIZABLE = 18, QUERY_WARNINGS = 19,
        MEMORY_INFO = 20, TRIGGER_GC = 21, EXECUTE_BATCH = 22, EXECUTE_PREPARED_BATCH = 23,
        FIREBIRD_PREPARED_PLAN = 24, FIREBIRD_SERVICE = 25,
        QUERY_WITH_OUTPUT = 26, ROUTINE_CALL_WITH_OUTPUT = 27, COPY_IN = 28;
    private static final int OK = 0, ERROR = 1, DISCONNECTED = 2, CANCELLED = 3;
    private static final DataOutputStream output = new DataOutputStream(
        new BufferedOutputStream(new FileOutputStream(FileDescriptor.out)));
    private static final Map<Integer, Session> sessions = new ConcurrentHashMap<>();
    private static final AtomicInteger nextSession = new AtomicInteger(1);
    private static final AtomicInteger activeClients = new AtomicInteger(0);
    private static volatile long lastIdleAtMs = System.currentTimeMillis();
    private static final ExecutorService workers = pool(8, 64);
    private static final ExecutorService cancellations = pool(2, 64);

    private record DriverKey(Path jar, String name) {}
    private record LoadedDriver(Driver driver, URLClassLoader loader) {}
    private static final class Session {
        private final Connection connection;
        private final ClassLoader loader;
        private final YashanDebug debug;
        private final ServerOutputCollector.SessionState outputState;

        Session(Connection connection, ClassLoader loader, String driverClass, String url, String product) {
            this.connection = connection;
            this.loader = loader;
            this.debug = new YashanDebug();
            this.outputState = new ServerOutputCollector.SessionState(driverClass, url, product);
        }

        Connection connection() { return connection; }
        ClassLoader loader() { return loader; }
        YashanDebug debug() { return debug; }
        ServerOutputCollector.SessionState outputState() { return outputState; }
    }
    private static final class ConnectionIdentityException extends SQLException {
        ConnectionIdentityException(String message) { super(message); }
    }
    private static final Map<DriverKey, LoadedDriver> drivers = new HashMap<>();

    private static synchronized LoadedDriver loadDriver(DriverKey key) throws Exception {
        LoadedDriver loaded = drivers.get(key);
        if (loaded != null) return loaded;
        if (drivers.size() >= 64) throw new IOException("已达到 JDBC 驱动加载数量上限");
        var urls = new ArrayList<URL>();
        urls.add(key.jar().toUri().toURL());
        if (key.name().startsWith("org.apache.derby.")) {
            // The network client deserializes SYSALIASES.ALIASINFO using the
            // matching engine classes supplied in the official Derby lib directory.
            for (String dependency : List.of("derby.jar", "derbyshared.jar", "derbytools.jar")) {
                Path path = key.jar().getParent().resolve(dependency);
                if (!path.equals(key.jar()) && Files.isRegularFile(path)) urls.add(path.toUri().toURL());
            }
        }
        if (key.name().equals("com.intersys.jdbc.CacheDriver")) {
            // Newer Caché installations ship the object binding beside the SQL driver.
            Path companion = key.jar().getParent().resolve("cache-db-2.0.0.jar");
            if (!companion.equals(key.jar()) && Files.isRegularFile(companion))
                urls.add(companion.toUri().toURL());
        }
        URLClassLoader loader = new URLClassLoader(urls.toArray(URL[]::new), Bridge.class.getClassLoader());
        try {
            if ("org.h2.Driver".equals(key.name())) System.setProperty("h2.bindAddress", "127.0.0.1");
            Driver driver = (Driver) Class.forName(key.name(), true, loader).getDeclaredConstructor().newInstance();
            loaded = new LoadedDriver(driver, loader);
            drivers.put(key, loaded);
            return loaded;
        } catch (Exception | LinkageError error) {
            loader.close();
            throw error;
        }
    }

    private static final class ClientChannel {
        final DataOutputStream out;
        final boolean sharedMode;
        final Set<Integer> ownedSessions = ConcurrentHashMap.newKeySet();
        final Map<Integer, Request> clientRequests = new ConcurrentHashMap<>();
        volatile boolean closed;

        ClientChannel(DataOutputStream out, boolean sharedMode) {
            this.out = out;
            this.sharedMode = sharedMode;
        }

        synchronized void respond(int id, int status, Bytes response) throws IOException {
            if (closed) throw new IOException("JDBC 客户端通道已关闭");
            if (response.size() + 5 > MAX_FRAME) {
                status = ERROR;
                response = errorText("JDBC 返回内容超过大小上限");
            }
            out.writeInt(response.size() + 5);
            out.writeInt(id);
            out.writeByte(status);
            response.writeTo(out);
            out.flush();
        }
    }

    private static synchronized List<String> loadedDriverNames() {
        var names = new ArrayList<String>(drivers.size());
        for (DriverKey key : drivers.keySet()) names.add(key.name());
        Collections.sort(names);
        return names;
    }

    private static final class Request {
        final ClientChannel client;
        final int id;
        final int session;
        volatile boolean cancelled;
        volatile Statement statement;

        Request(ClientChannel client, int id, int session) {
            this.client = client;
            this.id = id;
            this.session = session;
        }

        void checkCancelled() throws InterruptedIOException {
            if (cancelled) throw new InterruptedIOException();
        }

        void cancel() {
            cancelled = true;
            Statement current = statement;
            if (current != null) {
                try {
                    cancellations.execute(() -> {
                        try { current.cancel(); } catch (SQLException ignored) {}
                    });
                } catch (RejectedExecutionException ignored) {
                    // The client still has a deadline if the driver does not cancel.
                }
            }
        }
    }

    private static ExecutorService pool(int threads, int queue) {
        return new ThreadPoolExecutor(threads, threads, 0L, TimeUnit.SECONDS,
            new ArrayBlockingQueue<>(queue), task -> {
                Thread thread = new Thread(task);
                thread.setDaemon(true);
                return thread;
            });
    }

    public static void main(String[] args) throws IOException {
        // A vendor driver writing to System.out must never corrupt protocol frames.
        System.setOut(System.err);
        if (args.length >= 2 && "--serve".equals(args[0])) {
            long idleSeconds = 60;
            if (args.length >= 3) {
                try { idleSeconds = Math.max(5L, Long.parseLong(args[2])); } catch (NumberFormatException ignored) {}
            }
            runServer(Path.of(args[1]), idleSeconds);
            return;
        }
        try {
            serveClient(System.in, new ClientChannel(output, false));
        } finally {
            workers.shutdownNow();
            cancellations.shutdownNow();
        }
    }

    private static void serveClient(InputStream rawIn, ClientChannel client) {
        try (DataInputStream in = new DataInputStream(new BufferedInputStream(rawIn))) {
            while (!client.closed) {
                int size;
                try { size = in.readInt(); } catch (EOFException end) { break; }
                if (size < 9 || size > MAX_FRAME) break;
                byte[] frame = in.readNBytes(size);
                if (frame.length != size) break;
                try (DataInputStream data = new DataInputStream(new ByteArrayInputStream(frame))) {
                    int id = data.readInt();
                    int operation = data.readUnsignedByte();
                    int session = data.readInt();
                    if (operation == CANCEL) {
                        Request request = client.clientRequests.get(id);
                        if (request != null && request.session == session) request.cancel();
                    } else {
                        Request request = new Request(client, id, session);
                        client.clientRequests.put(id, request);
                        try {
                            workers.execute(() -> handle(request, operation, data));
                        } catch (RejectedExecutionException busy) {
                            client.clientRequests.remove(id);
                            client.respond(id, ERROR, errorText("JDBC 操作队列已满"));
                        }
                    }
                }
            }
        } catch (IOException ignored) {
        } finally {
            client.closed = true;
            for (Request pending : client.clientRequests.values()) pending.cancel();
            client.clientRequests.clear();
            for (Integer sessionId : new ArrayList<>(client.ownedSessions)) {
                client.ownedSessions.remove(sessionId);
                Session session = sessions.remove(sessionId);
                if (session != null) closeSessionQuietly(session);
            }
            lastIdleAtMs = System.currentTimeMillis();
        }
    }

    private static void closeSessionQuietly(Session session) {
        Thread thread = Thread.currentThread();
        ClassLoader previous = thread.getContextClassLoader();
        try {
            thread.setContextClassLoader(session.loader());
            try (Connection connection = session.connection()) {
                try {
                    session.debug().close();
                } finally {
                    try {
                        if (!connection.getAutoCommit()) connection.rollback();
                    } catch (SQLException ignored) {}
                }
            }
        } catch (Exception ignored) {
        } finally {
            thread.setContextClassLoader(previous);
        }
    }

    private static void runServer(Path descriptorPath, long idleSeconds) throws IOException {
        byte[] rawToken = new byte[32];
        new SecureRandom().nextBytes(rawToken);
        StringBuilder hex = new StringBuilder(64);
        for (byte b : rawToken) hex.append(String.format("%02x", b));
        String token = hex.toString();
        byte[] tokenBytes = token.getBytes(StandardCharsets.UTF_8);

        ServerSocket server = new ServerSocket(0, 50, InetAddress.getLoopbackAddress());
        int port = server.getLocalPort();
        long pid = ProcessHandle.current().pid();
        Path parent = descriptorPath.toAbsolutePath().getParent();
        if (parent != null) Files.createDirectories(parent);
        Path temp = descriptorPath.resolveSibling(descriptorPath.getFileName() + ".tmp-" + pid);
        String json = String.format(Locale.ROOT,
            "{\"pid\":%d,\"port\":%d,\"token\":\"%s\",\"protocol\":1}\n", pid, port, token);
        Files.writeString(temp, json, StandardCharsets.UTF_8);
        try {
            Files.setPosixFilePermissions(temp, PosixFilePermissions.fromString("rw-------"));
        } catch (UnsupportedOperationException ignored) {}
        try {
            Files.move(temp, descriptorPath, StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
        } catch (IOException fallback) {
            Files.move(temp, descriptorPath, StandardCopyOption.REPLACE_EXISTING);
        }
        lastIdleAtMs = System.currentTimeMillis();

        Thread watchdog = new Thread(() -> {
            while (!server.isClosed()) {
                try { Thread.sleep(2000); } catch (InterruptedException e) { break; }
                if (activeClients.get() == 0 && sessions.isEmpty() &&
                    System.currentTimeMillis() - lastIdleAtMs >= idleSeconds * 1000L) {
                    cleanupDescriptor(descriptorPath, token);
                    try { server.close(); } catch (IOException ignored) {}
                    break;
                }
            }
        }, "quesail-jdbc-watchdog");
        watchdog.setDaemon(true);
        watchdog.start();

        try {
            while (!server.isClosed()) {
                Socket socket;
                try { socket = server.accept(); } catch (IOException e) { break; }
                Thread clientThread = new Thread(() -> handleSocketClient(socket, tokenBytes), "quesail-jdbc-client");
                clientThread.setDaemon(true);
                clientThread.start();
            }
        } finally {
            cleanupDescriptor(descriptorPath, token);
            workers.shutdownNow();
            cancellations.shutdownNow();
        }
    }

    private static void cleanupDescriptor(Path descriptorPath, String token) {
        try {
            if (Files.isRegularFile(descriptorPath)) {
                String current = Files.readString(descriptorPath, StandardCharsets.UTF_8);
                if (current.contains("\"token\":\"" + token + "\""))
                    Files.deleteIfExists(descriptorPath);
            }
        } catch (IOException ignored) {}
    }

    private static void handleSocketClient(Socket socket, byte[] expectedToken) {
        try (socket) {
            socket.setTcpNoDelay(true);
            socket.setSoTimeout(5000);
            DataInputStream authIn = new DataInputStream(socket.getInputStream());
            byte[] magic = authIn.readNBytes(4);
            if (magic.length != 4 || magic[0] != 'Q' || magic[1] != 'S' || magic[2] != 'J' || magic[3] != '1')
                return;
            String provided = readText(authIn);
            if (!MessageDigest.isEqual(provided.getBytes(StandardCharsets.UTF_8), expectedToken))
                return;
            socket.setSoTimeout(0);
            DataOutputStream out = new DataOutputStream(new BufferedOutputStream(socket.getOutputStream()));
            out.write('O');
            out.write('K');
            out.flush();
            activeClients.incrementAndGet();
            lastIdleAtMs = System.currentTimeMillis();
            try {
                serveClient(authIn, new ClientChannel(out, true));
            } finally {
                activeClients.decrementAndGet();
                lastIdleAtMs = System.currentTimeMillis();
            }
        } catch (IOException ignored) {}
    }

    private static void writeMemoryInfo(Bytes response, boolean sharedMode) throws IOException {
        response.data.writeLong(ProcessHandle.current().pid());
        response.data.writeBoolean(sharedMode);
        response.data.writeInt(activeClients.get());
        response.data.writeInt(sessions.size());
        List<String> loaded = loadedDriverNames();
        response.data.writeInt(loaded.size());
        for (String name : loaded) writeText(response.data, name);
        RuntimeMXBean runtime = ManagementFactory.getRuntimeMXBean();
        response.data.writeLong(runtime.getUptime());
        ThreadMXBean threads = ManagementFactory.getThreadMXBean();
        response.data.writeInt(threads.getThreadCount());
        writeText(response.data, System.getProperty("java.version", ""));
        MemoryMXBean memory = ManagementFactory.getMemoryMXBean();
        MemoryUsage heap = memory.getHeapMemoryUsage();
        response.data.writeLong(heap.getUsed());
        response.data.writeLong(heap.getCommitted());
        response.data.writeLong(heap.getMax());
        MemoryUsage nonHeap = memory.getNonHeapMemoryUsage();
        response.data.writeLong(nonHeap.getUsed());
        response.data.writeLong(nonHeap.getCommitted());
        response.data.writeLong(nonHeap.getMax());
        List<MemoryPoolMXBean> pools = ManagementFactory.getMemoryPoolMXBeans();
        response.data.writeInt(pools.size());
        for (MemoryPoolMXBean pool : pools) {
            writeText(response.data, pool.getName());
            response.data.writeBoolean(pool.getType() == MemoryType.HEAP);
            MemoryUsage usage = pool.getUsage();
            response.data.writeLong(usage != null ? usage.getUsed() : 0L);
            response.data.writeLong(usage != null ? usage.getCommitted() : 0L);
            response.data.writeLong(usage != null ? usage.getMax() : -1L);
        }
        List<GarbageCollectorMXBean> gcs = ManagementFactory.getGarbageCollectorMXBeans();
        response.data.writeInt(gcs.size());
        for (GarbageCollectorMXBean gc : gcs) {
            writeText(response.data, gc.getName());
            response.data.writeLong(gc.getCollectionCount());
            response.data.writeLong(gc.getCollectionTime());
        }
    }

    private static void handle(Request request, int operation, DataInputStream data) {
        int status = OK;
        Bytes response = new Bytes();
        try {
            request.checkCancelled();
            if (operation == OPEN) {
                int sessionId = open(data, response);
                request.client.ownedSessions.add(sessionId);
            } else if (operation == MEMORY_INFO) {
                writeMemoryInfo(response, request.client.sharedMode);
            } else if (operation == TRIGGER_GC) {
                System.gc();
                writeMemoryInfo(response, request.client.sharedMode);
            } else if (operation == FIREBIRD_SERVICE) {
                Path jar = Path.of(readText(data)).toRealPath();
                int action = data.readInt();
                String host = readText(data);
                int port = data.readInt();
                String database = readText(data);
                String user = readText(data);
                String password = readText(data);
                String arg1 = readText(data);
                String arg2 = readText(data);
                int flag1 = data.readInt();
                int flag2 = data.readInt();
                int timeoutMs = data.readInt();
                LoadedDriver loaded = loadDriver(new DriverKey(jar, "org.firebirdsql.jdbc.FBDriver"));
                String result = FirebirdServices.execute(loaded.loader(), action, host, port, database,
                    user, password, arg1, arg2, flag1, flag2, timeoutMs);
                writeText(response.data, result);
            } else {
                if (!request.client.ownedSessions.contains(request.session))
                    throw new SQLException("JDBC 会话不存在或无权访问", "08003");
                Session session = sessions.get(request.session);
                if (session == null) throw new SQLException("JDBC 会话不存在", "08003");
                synchronized (session) {
                    request.checkCancelled();
                    Connection connection = session.connection();
                    Thread thread = Thread.currentThread();
                    ClassLoader previous = thread.getContextClassLoader();
                    try {
                        thread.setContextClassLoader(session.loader());
                        switch (operation) {
                            case CLOSE -> {
                                request.client.ownedSessions.remove(request.session);
                                sessions.remove(request.session);
                                try (connection) {
                                    try {
                                        session.debug().close();
                                    } finally {
                                        if (!connection.getAutoCommit()) connection.rollback();
                                    }
                                }
                                lastIdleAtMs = System.currentTimeMillis();
                            }
                            case QUERY, DAMENG_PLAN_TEXT, PAGE, QUERY_WARNINGS, QUERY_WITH_OUTPUT ->
                                query(request, session, data, response, operation == DAMENG_PLAN_TEXT,
                                    operation == PAGE, operation == QUERY_WARNINGS, operation == QUERY_WITH_OUTPUT);
                            case FIREBIRD_PREPARED_PLAN -> firebirdPreparedPlan(request, connection, data, response);
                            case EXECUTE_BATCH -> executeBatch(request, connection, data, response);
                            case EXECUTE_PREPARED_BATCH -> executePreparedBatch(request, connection, data, response);
                            case COPY_IN -> copyIn(request, connection, data, response);
                            case AUTO_COMMIT -> connection.setAutoCommit(data.readBoolean());
                            case COMMIT -> connection.commit();
                            case ROLLBACK -> connection.rollback();
                            case SET_SCHEMA -> connection.setSchema(readText(data));
                            case SERIALIZABLE -> {
                                if (!connection.getAutoCommit() || !connection.getMetaData().supportsTransactions() ||
                                    !connection.getMetaData().supportsTransactionIsolationLevel(Connection.TRANSACTION_SERIALIZABLE))
                                    throw new SQLException("JDBC 驱动未提供可串行化事务。");
                                connection.setTransactionIsolation(Connection.TRANSACTION_SERIALIZABLE);
                                if (connection.getTransactionIsolation() != Connection.TRANSACTION_SERIALIZABLE)
                                    throw new SQLException("JDBC 驱动未确认事务隔离级别。");
                            }
                            case TABLES -> tables(connection, response);
                            case METADATA -> metadata(request, connection, data, response);
                            case IRIS_SOURCE -> irisSource(request, connection, data, response);
                            case DB2_SCHEMA_DDL, DB2_TABLE_DDL ->
                                db2Ddl(request, connection, data, response, operation == DB2_TABLE_DDL);
                            case DB2_DROP_SCHEMA -> db2DropSchema(request, connection, data, response);
                            case ROUTINE_CALL, ROUTINE_CALL_WITH_OUTPUT ->
                                routineCall(request, session, data, response, operation == ROUTINE_CALL_WITH_OUTPUT);
                            case YASHAN_DEBUG -> yashanDebug(request, session, data, response);
                            default -> throw new IOException("未知 JDBC 操作");
                        }
                    } finally {
                        thread.setContextClassLoader(previous);
                    }
                }
            }
            if (request.cancelled) status = CANCELLED;
        } catch (Exception | LinkageError error) {
            if (request.cancelled) {
                status = CANCELLED;
            } else {
                boolean disconnected = error instanceof SQLException sql && sql.getSQLState() != null
                    && sql.getSQLState().startsWith("08");
                status = disconnected ? DISCONNECTED : ERROR;
                try {
                    // Connection errors can quote driver properties. Keep credentials out of diagnostics.
                    response = errorText(operation == OPEN && !(error instanceof DamengTls.VerificationException) && !(error instanceof ConnectionIdentityException)
                        ? "无法打开 JDBC 连接（" + error.getClass().getSimpleName() + sqlCode(error) + "）"
                        : error.getMessage() == null ? error.getClass().getSimpleName() : error.getMessage());
                } catch (IOException impossible) {
                    return;
                }
            }
        } finally {
            request.client.clientRequests.remove(request.id);
        }
        try {
            request.client.respond(request.id, status, status == CANCELLED ? new Bytes() : response);
        } catch (IOException lostParent) {
            if (!request.client.sharedMode) System.exit(1);
        }
    }

    private static String sqlCode(Throwable error) {
        if (error instanceof SQLException sql) return "，代码 " + sql.getErrorCode();
        return "";
    }

    private static void yashanDebug(Request request, Session session, DataInputStream in, Bytes response) throws Exception {
        int action = in.readUnsignedByte();
        String invocation = readText(in);
        long objectId = in.readLong();
        int subprogram = in.readInt(), version = in.readInt(), count = in.readInt();
        if (action > 7 || count < 0 || count > 512 || invocation.length() > 256 * 1024)
            throw new IOException("JDBC 调试请求无效");
        var lines = new TreeSet<Integer>();
        for (int i = 0; i < count; ++i) {
            int line = in.readInt();
            if (line < 1 || line > 1000000) throw new IOException("断点行号无效");
            lines.add(line);
        }
        var debug = session.debug();
        try {
            if (action == 0) debug.inspect(session.connection(), session.loader());
            else if (action == 1) {
                debug.prepare(session.connection(), session.loader(), invocation, objectId, subprogram, version);
                request.statement = debug.statement();
                request.checkCancelled();
                debug.start(lines);
            } else {
                request.statement = debug.statement();
                request.checkCancelled();
                if (action == 7) debug.close();
                else debug.advance(action, lines);
            }
            request.checkCancelled();
            var state = debug.state();
            response.data.writeBoolean(state.active());
            response.data.writeLong(state.objectId());
            response.data.writeInt(state.subprogram());
            response.data.writeInt(state.line());
            response.data.writeInt(state.frames().size());
            for (var frame : state.frames()) {
                writeText(response.data, frame.scope());
                writeText(response.data, frame.method());
                response.data.writeInt(frame.line());
                response.data.writeInt(frame.block());
            }
            response.data.writeInt(state.variables().size());
            for (var variable : state.variables()) {
                writeText(response.data, variable.name());
                writeText(response.data, variable.type());
                writeText(response.data, variable.value());
                response.data.writeBoolean(variable.isNull());
            }
        } finally {
            request.statement = null;
        }
    }

    private static int open(DataInputStream in, Bytes response) throws Exception {
        Path jar = Path.of(readText(in)).toRealPath();
        String driverClass = readText(in), url = readText(in);
        Properties properties = new Properties();
        int count = in.readInt();
        if (count < 0 || count > 256) throw new IOException("JDBC 连接属性数量无效");
        for (int i = 0; i < count; ++i) properties.setProperty(readText(in), readText(in));
        String proxyUser = (String) properties.remove("__quesail.proxyUser");
        String proxyPassword = (String) properties.remove("__quesail.proxyPassword");
        if ((proxyUser != null && !proxyUser.isEmpty()) || (proxyPassword != null && !proxyPassword.isEmpty())) {
            final String authUser = proxyUser != null ? proxyUser : "";
            final char[] authPass = proxyPassword != null ? proxyPassword.toCharArray() : new char[0];
            System.setProperty("jdk.http.auth.tunneling.disabledSchemes", "");
            Authenticator.setDefault(new Authenticator() {
                @Override
                protected PasswordAuthentication getPasswordAuthentication() {
                    if (getRequestorType() == RequestorType.PROXY)
                        return new PasswordAuthentication(authUser, authPass);
                    return null;
                }
            });
        }
        int verification = in.readUnsignedByte();
        String expectedProduct = readText(in);
        boolean accessReadOnly = verification == 2 && driverClass.equals("net.ucanaccess.jdbc.UcanaccessDriver");
        boolean accessWritable = verification == 6 && driverClass.equals("net.ucanaccess.jdbc.UcanaccessDriver");
        boolean neo4jReadOnly = verification == 3 && driverClass.equals("org.neo4j.jdbc.Neo4jDriver");
        boolean spanner = (verification == 4 || verification == 5) && driverClass.equals("com.google.cloud.spanner.jdbc.JdbcDriver");
        boolean damengTls = (verification == DamengTls.VERIFY_MODE || verification == 8) && driverClass.equals("dm.jdbc.driver.DmDriver");
        boolean damengReadOnly = (verification == 7 || verification == 8) && driverClass.equals("dm.jdbc.driver.DmDriver");
        if (verification != 0 && !damengTls && !damengReadOnly && !accessReadOnly && !accessWritable && !neo4jReadOnly && !spanner)
            throw new IOException("未知 JDBC 传输校验模式");
        var resolved = GaussDriverResolver.resolve(
            jar, driverClass, url,
            candidate -> loadDriver(new DriverKey(jar, candidate)),
            LoadedDriver::driver);
        LoadedDriver loaded = resolved.loaded();
        driverClass = resolved.driverClass();
        url = resolved.url();
        Connection connection = null;
        try {
            Thread thread = Thread.currentThread();
            ClassLoader previous = thread.getContextClassLoader();
            try {
                thread.setContextClassLoader(loaded.loader());
                connection = loaded.driver().connect(url, properties);
            } finally {
                thread.setContextClassLoader(previous);
            }
            if (connection == null) throw new SQLException("JDBC 驱动不支持连接地址");
            if (damengTls) DamengTls.verify(connection);
            if (accessReadOnly || neo4jReadOnly || damengReadOnly) {
                connection.setReadOnly(true);
                if (damengReadOnly && !connection.isReadOnly())
                    throw new SQLException("达梦只读会话未生效，请使用服务器只读账号。");
            }
            if (accessWritable && connection.isReadOnly())
                throw new SQLException("当前 Access 文件格式或权限只允许读取。");
            if (!connection.getAutoCommit()) connection.setAutoCommit(true);
            DatabaseMetaData metadata = connection.getMetaData();
            String product = metadata.getDatabaseProductName();
            boolean cache = expectedProduct.equals("Caché") &&
                ("InterSystems Caché".equalsIgnoreCase(product) || "Cache".equalsIgnoreCase(product));
            if (!expectedProduct.isEmpty() && !expectedProduct.equalsIgnoreCase(product) && !cache)
                throw new SQLException("目标服务是 " + cap(product, 128) + "，请核对连接类型");
            String version = metadata.getDatabaseProductVersion();
            if (spanner) {
                Class<?> api = Class.forName("com.google.cloud.spanner.jdbc.CloudSpannerJdbcConnection",true,loaded.loader());
                String dialect = api.getMethod("getDialect").invoke(connection.unwrap(api)).toString();
                if (!(verification == 4 ? dialect.equals("GOOGLE_STANDARD_SQL") : dialect.equals("POSTGRESQL")))
                    throw new ConnectionIdentityException("目标 Spanner 数据库方言与连接配置不符，请检查 GoogleSQL 或 PostgreSQL 连接类型");
                version = verification == 4 ? "Cloud Spanner GoogleSQL" : "Cloud Spanner PostgreSQL";
            }
            int id = nextSession.getAndIncrement();
            response.data.writeInt(id);
            writeText(response.data, version);
            writeText(response.data, cap(product, 128));
            sessions.put(id, new Session(connection, loaded.loader(), driverClass, url, cap(product, 128)));
            return id;
        } catch (Exception | LinkageError error) {
            if (connection != null) try { connection.close(); } catch (SQLException ignored) {}
            throw error;
        }
    }

    private static String exactPattern(DatabaseMetaData metadata, String name) throws SQLException {
        if (name.isEmpty()) return null;
        String escape = metadata.getSearchStringEscape();
        if (escape == null || escape.isEmpty()) {
            if (name.contains("%") || name.contains("_"))
                throw new SQLException("驱动未提供元数据匹配转义");
            return name;
        }
        return name.replace(escape, escape + escape).replace("%", escape + "%").replace("_", escape + "_");
    }

    private static void db2Ddl(Request request, Connection connection, DataInputStream input,
                               Bytes response, boolean singleTable) throws Exception {
        String schema = readText(input);
        String table = singleTable ? readText(input) : "";
        if (schema.isBlank() || schema.getBytes(StandardCharsets.UTF_8).length > 128 ||
            schema.indexOf('"') >= 0 || schema.indexOf('\\') >= 0 || schema.chars().anyMatch(Character::isISOControl))
            throw new IOException("Db2 结构导出不支持此 Schema 名称。");
        if (singleTable && (table.isBlank() || table.getBytes(StandardCharsets.UTF_8).length > 128 ||
            table.indexOf('"') >= 0 || table.indexOf('\\') >= 0 || table.chars().anyMatch(Character::isISOControl)))
            throw new IOException("Db2 结构导出不支持此表名称。");
        final String tableIdentitySql = "SELECT CHAR(TABLEID)||':'||CHAR(TBSPACEID)||':'||CHAR(CREATE_TIME) " +
            "FROM SYSCAT.TABLES WHERE TABSCHEMA=? AND TABNAME=? AND TYPE='T'";
        final String tableIdentity = singleTable ?
            db2CatalogValue(request,connection,tableIdentitySql,schema,table) : null;
        if (singleTable && tableIdentity == null) throw new SQLException("找不到选定的 Db2 用户表。");
        final int maximumUnits = 12 * 1024 * 1024;
        try (PreparedStatement exists = connection.prepareStatement(
                "SELECT 1 FROM SYSCAT.SCHEMATA WHERE SCHEMANAME=?")) {
            exists.setString(1, schema);
            request.statement = exists;
            try (ResultSet rows = exists.executeQuery()) {
                if (!rows.next()) throw new SQLException("找不到选定的 Db2 Schema。");
            } finally {
                request.statement = null;
            }
        }
        request.checkCancelled();
        final String quoted = "\"" + schema + "\"";
        final StringBuilder script = new StringBuilder();
        if (!singleTable) script.append("CREATE SCHEMA ").append(quoted).append("@\n\n");
        final String tableOption = singleTable ? " -t " +
            (table.matches("[A-Z_][A-Z0-9_@$#]*") ? table : "\"\\\"" + table + "\\\"\"") : "";
        boolean targetSeen = false;
        int token = 0;
        try {
            try (CallableStatement generate = connection.prepareCall("CALL SYSPROC.DB2LK_GENERATE_DDL(?, ?)")) {
                generate.setString(1, "-e -td @ -z " + quoted + tableOption);
                generate.registerOutParameter(2, Types.INTEGER);
                // Interrupting generation before reading OP_TOKEN would leave staging rows without an owner.
                generate.execute();
                token = generate.getInt(2);
                if (generate.wasNull() || token <= 0) throw new SQLException("Db2 未返回有效的结构导出编号。");
            }
            request.checkCancelled();
            try (PreparedStatement select = connection.prepareStatement(
                    "SELECT SQL_OPERATION,OBJ_TYPE,OBJ_SCHEMA,OBJ_NAME,SQL_STMT FROM SYSTOOLS.DB2LOOK_INFO " +
                    "WHERE OP_TOKEN=? ORDER BY OP_SEQUENCE")) {
                select.setInt(1, token);
                request.statement = select;
                try (ResultSet rows = select.executeQuery()) {
                    char[] chunk = new char[4096];
                    while (rows.next()) {
                        request.checkCancelled();
                        boolean schemaDefinition = "CREATE".equals(rows.getString(1)) && "SCHEMA".equals(rows.getString(2));
                        if (!schema.equals(rows.getString(schemaDefinition ? 4 : 3)))
                            throw new SQLException("Db2 返回了 Schema 范围外的定义（" +
                                rows.getString(1) + " " + rows.getString(2) + "）。");
                        if (schemaDefinition) continue;
                        if (singleTable && "CREATE".equals(rows.getString(1)) && "TABLE".equals(rows.getString(2))) {
                            if (targetSeen || !table.equals(rows.getString(4)))
                                throw new SQLException("Db2 返回了目标范围外的建表语句。");
                            targetSeen = true;
                        }
                        try (Reader reader = rows.getCharacterStream(5)) {
                            if (reader == null) throw new SQLException("Db2 返回了空的对象定义。");
                            int count;
                            while ((count = reader.read(chunk)) >= 0) {
                                request.checkCancelled();
                                if (script.length() + count + 2 > maximumUnits)
                                    throw new IOException("Db2 结构 SQL 超过导出上限。");
                                script.append(chunk, 0, count);
                            }
                        }
                        script.append("\n\n");
                    }
                } finally {
                    request.statement = null;
                }
            }
        } finally {
            if (token > 0) {
                try (CallableStatement clean = connection.prepareCall("CALL SYSPROC.DB2LK_CLEAN_TABLE(?)")) {
                    clean.setInt(1, token);
                    clean.setQueryTimeout(30);
                    clean.execute();
                }
            }
        }
        request.checkCancelled();
        if (singleTable && (!targetSeen ||
            !tableIdentity.equals(db2CatalogValue(request,connection,tableIdentitySql,schema,table))))
            throw new SQLException("未能确认 Db2 导出的表结构与选定对象一致。");
        writeText(response.data, script.toString());
    }

    private static String quoteDb2Name(String name) {
        return "\"" + name.replace("\"", "\"\"") + "\"";
    }

    private static String db2CatalogValue(Request request, Connection connection, String sql,
                                          String... values) throws SQLException, InterruptedIOException {
        request.checkCancelled();
        try (PreparedStatement statement = connection.prepareStatement(sql)) {
            for (int i = 0; i < values.length; ++i) statement.setString(i + 1, values[i]);
            request.statement = statement;
            try (ResultSet rows = statement.executeQuery()) {
                return rows.next() ? rows.getString(1) : null;
            } finally {
                request.statement = null;
            }
        }
    }

    private static void checkDb2DropDependencies(Request request, Connection connection, String schema)
                                                 throws SQLException, InterruptedIOException {
        // The target and dependency reads run at repeatable read in the same transaction.
        final String[][] references = {
            {"TABDEP", "TABSCHEMA", "TABNAME", "BSCHEMA", ""},
            {"ROUTINEDEP", "ROUTINESCHEMA", "SPECIFICNAME", "BSCHEMA", ""},
            {"TRIGDEP", "TRIGSCHEMA", "TRIGNAME", "BSCHEMA", ""},
            {"PACKAGEDEP", "PKGSCHEMA", "PKGNAME", "BSCHEMA", ""},
            {"VARIABLEDEP", "VARSCHEMA", "VARNAME", "BSCHEMA", ""},
            {"INDEXDEP", "INDSCHEMA", "INDNAME", "BSCHEMA", ""},
            {"CONSTDEP", "TABSCHEMA", "CONSTNAME", "BSCHEMA", ""},
            {"CONTROLDEP", "DSCHEMA", "DNAME", "BSCHEMA", ""},
            {"DATATYPEDEP", "TYPESCHEMA", "TYPENAME", "BSCHEMA", ""},
            {"SEQUENCES", "SEQSCHEMA", "SEQNAME", "BASE_SEQSCHEMA", ""},
            {"REFERENCES", "TABSCHEMA", "TABNAME", "REFTABSCHEMA", ""},
            {"TRIGGERS", "TRIGSCHEMA", "TRIGNAME", "TABSCHEMA", ""},
            // Db2-owned enforcement indexes belong to the target table's constraints.
            {"INDEXES", "INDSCHEMA", "INDNAME", "TABSCHEMA", " AND NOT (INDSCHEMA='SYSIBM' AND SYSTEM_REQUIRED<>0)"},
            {"TABLES", "TABSCHEMA", "TABNAME", "BASE_TABSCHEMA", " AND TYPE='A'"}
        };
        for (String[] lookup : references) {
            final String owner = lookup[1];
            final String object = db2CatalogValue(request, connection,
                "SELECT RTRIM(" + owner + ") || '.' || RTRIM(" + lookup[2] + ") FROM SYSCAT." + lookup[0] +
                " WHERE " + lookup[3] + "=? AND " + owner + "<>?" + lookup[4] +
                " FETCH FIRST 1 ROW ONLY WITH RR", schema, schema);
            if (object != null)
                throw new SQLException("其他 Schema 中存在依赖对象 " + object +
                    "（SYSCAT." + lookup[0] + "），已停止删除。");
        }
    }

    private static void db2DropSchema(Request request, Connection connection, DataInputStream input,
                                     Bytes response) throws Exception {
        final String schema = readText(input);
        final String folded = schema.toUpperCase(Locale.ROOT);
        if (schema.isBlank() || schema.getBytes(StandardCharsets.UTF_8).length > 128 ||
            schema.chars().anyMatch(Character::isISOControl) || folded.startsWith("SYS") ||
            Set.of("SQLJ", "NULLID").contains(folded))
            throw new IOException("请选择完整的 Db2 用户 Schema 名称。");
        if (!connection.getAutoCommit()) throw new SQLException("级联删除需要独立的 Db2 JDBC 会话。");

        final String schemaExists = "SELECT SCHEMANAME FROM SYSCAT.SCHEMATA WHERE SCHEMANAME=? WITH RR";
        final String tableExists = "SELECT TABNAME FROM SYSCAT.TABLES WHERE TABSCHEMA=? AND TABNAME=? WITH RR";
        final String errorTable = "QUESAIL_DROP_" + UUID.randomUUID().toString().replace("-", "").toUpperCase(Locale.ROOT);
        boolean applied = false, procedureStarted = false, partial = false;
        String error = "";
        connection.setAutoCommit(false);
        try {
            try (Statement settings = connection.createStatement()) { settings.execute("SET CURRENT LOCK TIMEOUT 8"); }
            if (!schema.equals(db2CatalogValue(request, connection, schemaExists, schema)))
                throw new SQLException("找不到目标 Db2 Schema，请刷新目录。");
            if (db2CatalogValue(request, connection,
                "SELECT TBSPACE FROM SYSCAT.TABLESPACES WHERE TBSPACE='SYSTOOLSPACE' WITH RR") == null)
                throw new SQLException("Db2 原生过程需要已配置的 SYSTOOLSPACE 表空间。");
            checkDb2DropDependencies(request, connection, schema);

            String errorSchema = db2CatalogValue(request, connection, "VALUES SESSION_USER");
            if (schema.equals(errorSchema) || db2CatalogValue(request, connection, schemaExists, errorSchema) == null)
                errorSchema = "SYSTOOLS";
            if (db2CatalogValue(request, connection, tableExists, errorSchema, errorTable) != null)
                throw new SQLException("诊断表名称已被使用，请重试。");
            request.checkCancelled();
            try (CallableStatement remove = connection.prepareCall("CALL SYSPROC.ADMIN_DROP_SCHEMA(?,?,?,?)")) {
                remove.setString(1, schema);
                remove.setNull(2, Types.VARCHAR);
                remove.setString(3, errorSchema);
                remove.setString(4, errorTable);
                remove.registerOutParameter(3, Types.VARCHAR);
                remove.registerOutParameter(4, Types.VARCHAR);
                request.statement = remove;
                procedureStarted = true;
                try {
                    remove.execute();
                } finally {
                    request.statement = null;
                }
                final String returnedSchema = remove.getString(3);
                final String returnedTable = remove.getString(4);
                if (returnedSchema != null || returnedTable != null) {
                    if (!errorSchema.equals(returnedSchema) || !errorTable.equals(returnedTable))
                        throw new SQLException("Db2 返回了范围外的诊断表标识，已停止操作。");
                    final String qualified = quoteDb2Name(errorSchema) + "." + quoteDb2Name(errorTable);
                    final String detail = db2CatalogValue(request, connection,
                        "SELECT RTRIM(OBJECT_TYPE) || ' ' || RTRIM(OBJECT_NAME) || ' ' || RTRIM(SQLSTATE) " +
                        "FROM " + qualified + " FETCH FIRST 1 ROW ONLY");
                    throw new SQLException("Db2 未能删除全部对象" + (detail == null ? "。" : "，首项失败 " + detail + "。"));
                }
            }
            if (db2CatalogValue(request, connection, schemaExists, schema) != null)
                throw new SQLException("目标 Schema 仍存在，请检查 Db2 返回的日志。");
            request.checkCancelled();
            connection.commit();
            applied = true;
        } catch (SQLException | InterruptedIOException failure) {
            error = failure.getMessage() == null ? "Db2 Schema 删除已停止。" : failure.getMessage();
            try {
                connection.rollback();
            } catch (SQLException rollback) {
                partial = procedureStarted;
                error += "\n未能确认 Db2 回滚结果，请刷新目录。";
            }
        }
        response.data.writeBoolean(applied);
        response.data.writeBoolean(partial);
        writeText(response.data, error);
    }

    private static void irisSource(Request request,Connection connection,DataInputStream input,Bytes response) throws Exception {
        int action=input.readUnsignedByte();String className=readText(input),member=readText(input),expected=readText(input),body=readText(input);
        request.checkCancelled();
        String product=(action==10 || action==11)?connection.getMetaData().getDatabaseProductName():"";
        var result=("Caché".equalsIgnoreCase(product) || "InterSystems Caché".equalsIgnoreCase(product) ||
                    "Cache".equalsIgnoreCase(product)) ?
            CacheMaintenance.execute(connection,action,className,member) :
            IrisSources.execute(connection,action,className,member,expected,body);
        String[] columns={"BODY","LANGUAGE","READ_ONLY","APPLIED","RESTORED","ERROR","WARNING"};
        String[] values={result.body(),result.language(),result.readOnly()?"1":"0",result.applied()?"1":"0",result.restored()?"1":"0",result.error(),result.warning()};
        response.data.writeInt(1);response.data.writeInt(columns.length);
        for(String column:columns){writeText(response.data,column);writeText(response.data,"VARCHAR");}
        response.data.writeInt(1);long bytes=1024;
        for(String value:values){new Cell(value,null,false).write(response.data);bytes+=value.length()*2L;}
        finish(response,0,bytes,false,false);
    }

    private static void phoenixTablePermissions(Request request, Connection connection, String schema, String table,
                                                int maxRows, int maxBytes, int maxCell, Bytes response) throws Exception {
        if (table.isEmpty() || table.indexOf(0) >= 0 || schema.indexOf(0) >= 0)
            throw new SQLException("Phoenix 表名无效");
        request.checkCancelled();
        ClassLoader loader = connection.getClass().getClassLoader();
        Class<?> phoenix = Class.forName("org.apache.phoenix.jdbc.PhoenixConnection", true, loader);
        String tenant = connection.getCatalog();
        if (!connection.isWrapperFor(phoenix) || (tenant != null && !tenant.isEmpty()))
            throw new SQLException("Phoenix 权限目录需要全局 HBase JDBC 客户端");
        Object current = connection.unwrap(phoenix);
        Class<?> runtime = Class.forName("org.apache.phoenix.util.PhoenixRuntime", true, loader);
        String fullName = schema.isEmpty() ? table : schema + "." + table;
        Object pTable = runtime.getMethod("getTableNoCache", Connection.class, String.class).invoke(null, current, fullName);
        Class<?> tableApi = Class.forName("org.apache.phoenix.schema.PTable", true, loader);
        Object physical = tableApi.getMethod("getPhysicalName").invoke(pTable);
        Class<?> pName = Class.forName("org.apache.phoenix.schema.PName", true, loader);
        String physicalName = (String) pName.getMethod("getString").invoke(physical);
        Class<?> tableName = Class.forName("org.apache.hadoop.hbase.TableName", true, loader);
        Object nativeName = tableName.getMethod("valueOf", String.class).invoke(null, physicalName);
        Class<?> permissionsRequest = Class.forName(
            "org.apache.hadoop.hbase.security.access.GetUserPermissionsRequest", true, loader);
        Object builder = permissionsRequest.getMethod("newBuilder", tableName).invoke(null, nativeName);
        Object permissionQuery = builder.getClass().getMethod("build").invoke(builder);
        Class<?> servicesApi = Class.forName("org.apache.phoenix.query.ConnectionQueryServices", true, loader);
        Object services = phoenix.getMethod("getQueryServices").invoke(current);
        Class<?> adminApi = Class.forName("org.apache.hadoop.hbase.client.Admin", true, loader);
        Class<?> permissionApi = Class.forName("org.apache.hadoop.hbase.security.access.Permission", true, loader);
        Class<?> userPermission = Class.forName("org.apache.hadoop.hbase.security.access.UserPermission", true, loader);
        Class<?> tablePermission = Class.forName("org.apache.hadoop.hbase.security.access.TablePermission", true, loader);
        String[] columns = {"GRANTEE", "PRIVILEGES", "FAMILY_HEX", "QUALIFIER_HEX"};
        List<String[]> rows = new ArrayList<>();
        long size = 256;
        boolean truncated = false;
        try (AutoCloseable admin = (AutoCloseable) servicesApi.getMethod("getAdmin").invoke(services)) {
            List<?> permissions = (List<?>) adminApi.getMethod("getUserPermissions", permissionsRequest).invoke(admin, permissionQuery);
            for (Object entry : permissions) {
                request.checkCancelled();
                Object permission = userPermission.getMethod("getPermission").invoke(entry);
                if (!tablePermission.isInstance(permission)) continue;
                String principal = (String) userPermission.getMethod("getUser").invoke(entry);
                StringJoiner actions = new StringJoiner(", ");
                for (Object action : (Object[]) permissionApi.getMethod("getActions").invoke(permission))
                    actions.add(((Enum<?>) action).name());
                byte[] family = (byte[]) tablePermission.getMethod("getFamily").invoke(permission);
                byte[] qualifier = (byte[]) tablePermission.getMethod("getQualifier").invoke(permission);
                String[] row = {principal, actions.toString(), family == null ? "" : HexFormat.of().formatHex(family),
                                qualifier == null ? "" : HexFormat.of().formatHex(qualifier)};
                long rowSize = 24;
                boolean clipped = false;
                for (String value : row) {
                    rowSize += value.length() * 2L;
                    clipped |= value.length() * 2L > maxCell;
                }
                if (clipped || rows.size() >= maxRows || size + rowSize > maxBytes) {
                    truncated = true;
                    break;
                }
                rows.add(row);
                size += rowSize;
            }
        }
        response.data.writeInt(1);
        response.data.writeInt(columns.length);
        for (String column : columns) {
            writeText(response.data, column);
            writeText(response.data, "VARCHAR");
        }
        response.data.writeInt(rows.size());
        for (String[] row : rows)
            for (String value : row)
                new Cell(value, null, false).write(response.data);
        finish(response, 0, size, truncated, false);
    }

    private static void metadata(Request request, Connection connection, DataInputStream input, Bytes response)
        throws Exception {
        int kind = input.readUnsignedByte();
        String schema = readText(input), object = readText(input);
        int maxRows = input.readInt(), maxBytes = input.readInt(), maxCell = input.readInt();
        if (maxRows < 1 || maxRows > 100000 || maxBytes < 128 || maxBytes > 48 * 1024 * 1024 ||
            maxCell < 1 || maxCell > 1048576)
            throw new IOException("JDBC 元数据结果限制无效");
        if (kind == 17) {
            phoenixTablePermissions(request, connection, schema, object, maxRows, maxBytes, maxCell, response);
            return;
        }
        if(kind==11) {
            ClassLoader loader=connection.getClass().getClassLoader();
            Class<?> api=Class.forName("com.google.cloud.spanner.jdbc.CloudSpannerJdbcConnection",true,loader);
            Object current=connection.unwrap(api),id=api.getMethod("getDatabaseId").invoke(current);
            String path=(String)id.getClass().getMethod("getName").invoke(id);
            String[] parts=path.split("/");
            if(parts.length!=6 || !parts[2].equals("instances") || !parts[4].equals("databases"))throw new SQLException("Spanner 当前数据库标识无效");
            Object spanner=api.getMethod("getSpanner").invoke(current);
            Class<?> spannerApi=Class.forName("com.google.cloud.spanner.Spanner",true,loader);
            Object admin=spannerApi.getMethod("getDatabaseAdminClient").invoke(spanner);
            Class<?> adminApi=Class.forName("com.google.cloud.spanner.DatabaseAdminClient",true,loader);
            @SuppressWarnings("unchecked")
            List<String> definitions=(List<String>)adminApi.getMethod("getDatabaseDdl",String.class,String.class).invoke(admin,parts[3],parts[5]);
            List<String> selected=new ArrayList<>();int cached=128;boolean clipped=false;
            for(String definition:definitions) {
                request.checkCancelled();
                if(selected.size()>=maxRows || definition.length()*2L>maxCell || cached+definition.length()*2L>maxBytes){clipped=true;break;}
                selected.add(definition);cached+=definition.length()*2;
            }
            response.data.writeInt(1);response.data.writeInt(1);writeText(response.data,"DDL");writeText(response.data,"VARCHAR");
            response.data.writeInt(selected.size());for(String definition:selected)new Cell(definition,null,false).write(response.data);
            finish(response,0,cached,clipped,false);return;
        }
        if (kind == 6 || kind == 8) {
            request.checkCancelled();
            boolean catalog = kind == 8;
            String current = catalog ? optionalMetadata(connection::getCatalog) : optionalMetadata(connection::getSchema);
            String name = cap(current, Math.min(maxCell / 2, Math.max(0, (maxBytes - 210) / 2)));
            response.data.writeInt(1);
            response.data.writeInt(1);
            writeText(response.data, catalog ? "TABLE_CAT" : "TABLE_SCHEM");
            writeText(response.data, "VARCHAR");
            response.data.writeInt(name.isEmpty() ? 0 : 1);
            if (!name.isEmpty()) new Cell(name, null, false).write(response.data);
            finish(response, 0, 196 + name.length() * 2, false, current != null && name.length() < current.length());
            return;
        }
        var metadata = connection.getMetaData();
        if (kind == 18 || kind == 30) {
            request.checkCancelled();
            boolean supported = metadata.supportsTransactions() && (kind == 18 ||
                (metadata.supportsDataDefinitionAndDataManipulationTransactions() &&
                 !metadata.dataDefinitionCausesTransactionCommit() &&
                 !metadata.dataDefinitionIgnoredInTransactions()));
            response.data.writeInt(1);
            response.data.writeInt(1);
            writeText(response.data, kind == 18 ? "TRANSACTION_SUPPORT" : "TRANSACTIONAL_DDL");
            writeText(response.data, "BOOLEAN");
            response.data.writeInt(1);
            new Cell(supported ? "true" : "false", null, false).write(response.data);
            finish(response, 0, 206, false, false);
            return;
        }
        if (kind == 19) {
            genericCapabilities(request, connection, metadata, maxBytes, maxCell, response);
            return;
        }
        var schemaPattern = exactPattern(metadata, schema);
        var objectPattern = exactPattern(metadata, object);
        if (kind >= 20 && kind <= 29) {
            genericMetadata(request, connection, metadata, kind, schema, schemaPattern, object, objectPattern,
                maxRows, maxBytes, maxCell, response);
            return;
        }
        // null catalog selects the current database on engines without catalogs.
        try (ResultSet rows = switch (kind) {
            case 0 -> metadata.getSchemas();
            case 1 -> metadata.getTables(null, schemaPattern, objectPattern, new String[]{"TABLE", "BASE TABLE", "VIEW", "MATERIALIZED VIEW"});
            case 2 -> metadata.getColumns(null, schemaPattern, objectPattern, null);
            case 3 -> metadata.getPrimaryKeys(null, schema, object);
            case 7 -> metadata.getExportedKeys(connection.getCatalog(), schema, object);
            case 4 -> metadata.getFunctions(null, schemaPattern, objectPattern);
            case 5 -> metadata.getProcedures(null, schemaPattern, objectPattern);
            case 9 -> metadata.getFunctionColumns(null, schemaPattern, objectPattern, null);
            case 10 -> metadata.getProcedureColumns(null, schemaPattern, objectPattern, null);
            case 12 -> metadata.getImportedKeys(connection.getCatalog(), schema, object);
            case 13 -> metadata.getIndexInfo(connection.getCatalog(), schema, object, false, false);
            case 14, 15, 16 -> AccessCatalog.metadata(connection, kind, object, maxRows);
            default -> throw new SQLException("未知 JDBC 元数据请求");
        }) {
            request.statement = rows.getStatement();
            response.data.writeInt(1);
            collect(request, rows, maxRows, maxBytes, maxCell).bytes().writeTo(response);
        } finally {
            request.statement = null;
        }
    }

    @FunctionalInterface
    private interface MetadataItem { String read() throws SQLException; }

    private static String optionalMetadata(MetadataItem field) throws SQLException {
        try { return field.read(); }
        catch (SQLFeatureNotSupportedException | AbstractMethodError unsupported) { return null; }
    }

    private static void genericCapabilities(Request request, Connection connection, DatabaseMetaData metadata,
                                            int maxBytes, int maxCell, Bytes response) throws SQLException, IOException {
        request.checkCancelled();
        String[] names = {"CURRENT_CATALOG", "CURRENT_SCHEMA", "IDENTIFIER_QUOTE", "CATALOG_SEPARATOR", "CATALOG_FIRST",
            "CATALOGS_IN_DML", "SCHEMAS_IN_DML", "SEARCH_ESCAPE", "PRODUCT_NAME", "PRODUCT_VERSION",
            "TRANSACTIONS", "SERIALIZABLE", "DRIVER_READ_ONLY"};
        String[] values = {
            optionalMetadata(connection::getCatalog), optionalMetadata(connection::getSchema),
            optionalMetadata(metadata::getIdentifierQuoteString), optionalMetadata(metadata::getCatalogSeparator),
            optionalMetadata(() -> String.valueOf(metadata.isCatalogAtStart())),
            optionalMetadata(() -> String.valueOf(metadata.supportsCatalogsInDataManipulation())),
            optionalMetadata(() -> String.valueOf(metadata.supportsSchemasInDataManipulation())),
            optionalMetadata(metadata::getSearchStringEscape), optionalMetadata(metadata::getDatabaseProductName),
            optionalMetadata(metadata::getDatabaseProductVersion),
            optionalMetadata(() -> String.valueOf(metadata.supportsTransactions())),
            optionalMetadata(() -> String.valueOf(metadata.supportsTransactionIsolationLevel(Connection.TRANSACTION_SERIALIZABLE))),
            optionalMetadata(() -> String.valueOf(connection.isReadOnly()))
        };
        long cached = 128;
        for (int i = 0; i < names.length; ++i) {
            cached += 48 + 2L * (names[i].length() + (values[i] == null ? 0 : values[i].length()));
            if (values[i] != null && values[i].length() * 2L > maxCell) throw new IOException("JDBC 驱动元数据过长。");
        }
        if (cached > maxBytes) throw new IOException("JDBC 驱动元数据超过缓存上限。");
        response.data.writeInt(1);
        response.data.writeInt(names.length);
        for (String name : names) {
            writeText(response.data, name);
            writeText(response.data, "VARCHAR");
        }
        response.data.writeInt(1);
        for (String value : values) new Cell(value, null, false).write(response.data);
        finish(response, 0, cached, false, false);
    }

    private static void genericMetadata(Request request, Connection connection, DatabaseMetaData metadata, int kind,
                                        String schema, String schemaPattern, String object, String objectPattern,
                                        int maxRows, int maxBytes, int maxCell, Bytes response) throws SQLException, IOException {
        String catalog = optionalMetadata(connection::getCatalog);
        try (ResultSet rows = switch (kind) {
            case 20 -> {
                ResultSet schemas;
                try { schemas = metadata.getSchemas(catalog, null); }
                catch (SQLFeatureNotSupportedException | AbstractMethodError unsupported) { schemas = metadata.getSchemas(); }
                yield schemas;
            }
            case 21 -> metadata.getTables(catalog, schemaPattern, objectPattern,
                new String[]{"TABLE", "BASE TABLE", "VIEW", "MATERIALIZED VIEW"});
            case 22 -> metadata.getColumns(catalog, schemaPattern, objectPattern, null);
            case 23 -> metadata.getPrimaryKeys(catalog, schema, object);
            case 24 -> metadata.getIndexInfo(catalog, schema, object, false, false);
            case 25 -> metadata.getImportedKeys(catalog, schema, object);
            case 26 -> metadata.getFunctions(catalog, schemaPattern, objectPattern);
            case 27 -> metadata.getProcedures(catalog, schemaPattern, objectPattern);
            case 28 -> metadata.getFunctionColumns(catalog, schemaPattern, objectPattern, null);
            case 29 -> metadata.getProcedureColumns(catalog, schemaPattern, objectPattern, null);
            default -> throw new IOException("未知通用 JDBC 元数据请求。");
        }) {
            if (rows == null) throw new SQLFeatureNotSupportedException("驱动未提供该 JDBC 元数据。");
            request.statement = rows.getStatement();
            response.data.writeInt(1);
            collect(request, rows, maxRows, maxBytes, maxCell).bytes().writeTo(response);
        } finally {
            request.statement = null;
        }
    }

    private static void writeBatchException(Request request, Bytes response, BatchUpdateException batchErr, int count)
            throws SQLException, IOException {
        if (request.cancelled) throw batchErr;
        String state = batchErr.getSQLState();
        if (state != null && state.startsWith("08")) throw batchErr;
        int[] uc = batchErr.getUpdateCounts();
        int failedIdx = -1;
        int succeeded = 0;
        if (uc != null) {
            for (int i = 0; i < uc.length; ++i) {
                if (uc[i] == Statement.EXECUTE_FAILED) {
                    failedIdx = i;
                    break;
                }
                ++succeeded;
            }
            if (failedIdx < 0 && uc.length < count)
                failedIdx = uc.length;
        }
        if (failedIdx < 0) failedIdx = 0;
        response.data.writeInt(succeeded);
        response.data.writeInt(failedIdx);
        String msg = batchErr.getMessage() == null ? batchErr.getClass().getSimpleName() : batchErr.getMessage();
        writeText(response.data, cap(msg, 8192));
    }

    private static void executeBatch(Request request, Connection connection, DataInputStream in, Bytes response)
            throws SQLException, IOException {
        int timeout = in.readInt();
        int count = in.readInt();
        if (count < 1 || count > 2048)
            throw new IOException("JDBC 批量语句数量超出上限");
        String[] sqls = new String[count];
        for (int i = 0; i < count; ++i)
            sqls[i] = readText(in);
        try (Statement statement = connection.createStatement()) {
            request.statement = statement;
            try {
                if (timeout > 0) {
                    try { statement.setQueryTimeout(timeout); }
                    catch (SQLFeatureNotSupportedException | AbstractMethodError unsupported) {}
                }
                for (String sql : sqls)
                    statement.addBatch(sql);
                request.checkCancelled();
                statement.executeBatch();
                response.data.writeInt(count);
                response.data.writeInt(-1);
                writeText(response.data, "");
            } catch (SQLFeatureNotSupportedException | AbstractMethodError | UnsupportedOperationException unsupported) {
                response.data.writeInt(0);
                response.data.writeInt(-2);
                writeText(response.data, "");
            } catch (BatchUpdateException batchErr) {
                writeBatchException(request, response, batchErr, count);
            } catch (SQLException sqlErr) {
                String state = sqlErr.getSQLState();
                if (request.cancelled || (state != null && state.startsWith("08"))) throw sqlErr;
                response.data.writeInt(0);
                response.data.writeInt(0);
                String msg = sqlErr.getMessage() == null ? sqlErr.getClass().getSimpleName() : sqlErr.getMessage();
                writeText(response.data, cap(msg, 8192));
            } finally {
                request.statement = null;
            }
        }
    }

    private static Object resolveCopyApi(Connection connection) {
        if (connection == null) return null;
        try {
            var m = connection.getClass().getMethod("getCopyAPI");
            Object api = m.invoke(connection);
            if (api != null) return api;
        } catch (Exception ignored) {}
        String[] candidateInterfaces = {
            "org.postgresql.PGConnection",
            "org.opengauss.PGConnection",
            "com.kingbase8.PGConnection",
            "com.huawei.gauss200.jdbc.PGConnection"
        };
        for (String name : candidateInterfaces) {
            try {
                Class<?> iface = Class.forName(name, false, connection.getClass().getClassLoader());
                Object unwrapped = connection.unwrap(iface);
                if (unwrapped != null) {
                    var m = iface.getMethod("getCopyAPI");
                    Object api = m.invoke(unwrapped);
                    if (api != null) return api;
                }
            } catch (Exception ignored) {}
        }
        return null;
    }

    private static void copyIn(Request request, Connection connection, DataInputStream in, Bytes response)
            throws SQLException, IOException {
        int timeout = in.readInt();
        String copySql = readText(in);
        int byteLen = in.readInt();
        if (byteLen < 0 || byteLen > 32 * 1024 * 1024)
            throw new IOException("JDBC COPY_IN 数据块超出上限");
        byte[] csvBytes = new byte[byteLen];
        in.readFully(csvBytes);
        Object copyApi = resolveCopyApi(connection);
        if (copyApi == null) {
            response.data.writeByte(0);
            response.data.writeLong(0L);
            writeText(response.data, "");
            return;
        }
        if (timeout > 0) {
            try { connection.setNetworkTimeout(Runnable::run, timeout * 1000); }
            catch (Throwable ignored) {}
        }
        try {
            request.checkCancelled();
            var copyInMethod = copyApi.getClass().getMethod("copyIn", String.class, InputStream.class);
            Object ret = copyInMethod.invoke(copyApi, copySql, new ByteArrayInputStream(csvBytes));
            long rows = (ret instanceof Number n) ? n.longValue() : 0L;
            response.data.writeByte(1);
            response.data.writeLong(rows);
            writeText(response.data, "");
        } catch (java.lang.reflect.InvocationTargetException ite) {
            Throwable cause = ite.getCause() != null ? ite.getCause() : ite;
            if (cause instanceof SQLException sqlErr) {
                String state = sqlErr.getSQLState();
                if (request.cancelled || (state != null && state.startsWith("08"))) throw sqlErr;
            }
            response.data.writeByte(1);
            response.data.writeLong(0L);
            String msg = cause.getMessage() == null ? cause.getClass().getSimpleName() : cause.getMessage();
            writeText(response.data, cap(msg, 8192));
        } catch (Exception err) {
            response.data.writeByte(1);
            response.data.writeLong(0L);
            String msg = err.getMessage() == null ? err.getClass().getSimpleName() : err.getMessage();
            writeText(response.data, cap(msg, 8192));
        }
    }

    private static void executePreparedBatch(Request request, Connection connection, DataInputStream in, Bytes response)
            throws SQLException, IOException {
        int timeout = in.readInt();
        String sql = readText(in);
        int paramCount = in.readInt();
        int rowCount = in.readInt();
        if (paramCount < 1 || paramCount > 1024 || rowCount < 1 || rowCount > 8192)
            throw new IOException("JDBC 预编译批量参数或行数超出上限");
        try (PreparedStatement statement = connection.prepareStatement(sql)) {
            request.statement = statement;
            try {
                if (timeout > 0) {
                    try { statement.setQueryTimeout(timeout); }
                    catch (SQLFeatureNotSupportedException | AbstractMethodError unsupported) {}
                }
                for (int r = 0; r < rowCount; ++r) {
                    for (int p = 1; p <= paramCount; ++p)
                        bind(statement, in, p);
                    statement.addBatch();
                }
                request.checkCancelled();
                statement.executeBatch();
                response.data.writeInt(rowCount);
                response.data.writeInt(-1);
                writeText(response.data, "");
            } catch (SQLFeatureNotSupportedException | AbstractMethodError | UnsupportedOperationException unsupported) {
                response.data.writeInt(0);
                response.data.writeInt(-2);
                writeText(response.data, "");
            } catch (BatchUpdateException batchErr) {
                writeBatchException(request, response, batchErr, rowCount);
            } catch (SQLException sqlErr) {
                String state = sqlErr.getSQLState();
                if (request.cancelled || (state != null && state.startsWith("08"))) throw sqlErr;
                response.data.writeInt(0);
                response.data.writeInt(0);
                String msg = sqlErr.getMessage() == null ? sqlErr.getClass().getSimpleName() : sqlErr.getMessage();
                writeText(response.data, cap(msg, 8192));
            } finally {
                request.statement = null;
            }
        }
    }

    private static void tables(Connection connection, Bytes response) throws SQLException, IOException {
        List<String> names = new ArrayList<>();
        try (ResultSet rows = connection.getMetaData().getTables(
            connection.getCatalog(), connection.getSchema(), "%", new String[]{"TABLE", "VIEW"})) {
            while (names.size() < 10000 && rows.next())
                names.add(cap(rows.getString("TABLE_NAME"), 512));
        }
        response.data.writeInt(names.size());
        for (String name : names) writeText(response.data, name);
    }

    private static void query(Request request, Session session, DataInputStream in,
                              Bytes response, boolean explainText, boolean page, boolean warnings, boolean collectOutput)
        throws SQLException, IOException {
        Connection connection = session.connection();
        String sql = readText(in);
        int maxRows = in.readInt(), maxBytes = in.readInt(), maxCell = in.readInt();
        int timeout = in.readInt(), parameterCount = in.readInt();
        int offset = page ? in.readInt() : 0;
        if (offset < 0 || offset > 1000000) throw new IOException("JDBC 分页位置超出上限。");
        if (maxRows < 1 || maxRows > 100000 || maxBytes < 128 || maxBytes > 48 * 1024 * 1024 ||
            maxCell < 1 || maxCell > 1048576 || parameterCount < 0 || parameterCount > 65535)
            throw new IOException("JDBC 结果限制或参数数量无效");
        if (warnings && (!connection.getAutoCommit() ||
            !"PostgreSQL".equalsIgnoreCase(connection.getMetaData().getDatabaseProductName())))
            throw new SQLException("跟踪例程需要独立的 PostgreSQL JDBC 会话。");
        ServerOutputCollector.OutputBuffer outputBuffer = collectOutput ? new ServerOutputCollector.OutputBuffer() : null;
        if (collectOutput && !page && !explainText) {
            ServerOutputCollector.ensureDbmsOutputEnabled(connection, session.outputState());
        }
        try (Statement statement = parameterCount == 0 ? connection.createStatement() : connection.prepareStatement(sql)) {
            request.statement = statement;
            String statementClass = statement.getClass().getName();
            // GBase 8s cannot advance after closing its sole statement result.
            boolean singleResult = statementClass.startsWith("org.apache.hive.jdbc.") ||
                statementClass.startsWith("org.neo4j.jdbc.") || statementClass.startsWith("com.gbasedbt.");
            if (page) {
                final int fetchLimit = offset + maxRows + 1;
                // Some vendor drivers expose the method but do not implement the hint.
                try { statement.setMaxRows(fetchLimit); }
                catch (SQLFeatureNotSupportedException | AbstractMethodError unsupported) {}
                try { statement.setFetchSize(Math.min(maxRows, 128)); }
                catch (SQLFeatureNotSupportedException | AbstractMethodError unsupported) {}
                if (timeout > 0) {
                    try { statement.setQueryTimeout(timeout); }
                    catch (SQLFeatureNotSupportedException | AbstractMethodError unsupported) {}
                }
            } else {
                if (timeout > 0) statement.setQueryTimeout(timeout);
                statement.setFetchSize(128);
            }
            if (statement instanceof PreparedStatement prepared)
                for (int index = 1; index <= parameterCount; ++index) bind(prepared, in, index);
            request.checkCancelled();
            if (page) {
                try (ResultSet result = statement instanceof PreparedStatement prepared ?
                    prepared.executeQuery() : statement.executeQuery(sql)) {
                    response.data.writeInt(1);
                    collect(request, result, maxRows, maxBytes, maxCell, offset).bytes().writeTo(response);
                }
                return;
            }
            boolean hasRows = false;
            List<Bytes> results = new ArrayList<>();
            String command = sql.stripLeading().split("\\s+", 2)[0].toUpperCase(java.util.Locale.ROOT);
            boolean databricksWrite = statementClass.startsWith("com.databricks.") &&
                !connection.getAutoCommit() &&
                (command.equals("INSERT") || command.equals("UPDATE") || command.equals("DELETE") || command.equals("MERGE"));
            String executionError = "";
            if (databricksWrite) {
                try {
                    int affected = statement instanceof PreparedStatement prepared ? prepared.executeUpdate() : statement.executeUpdate(sql);
                    results.add(updateCount(Math.max(0, affected)).bytes());
                } catch (SQLException error) {
                    String state = error.getSQLState();
                    if (!collectOutput || (state != null && state.startsWith("08")) || "57014".equals(state)) throw error;
                    executionError = cap(error.getMessage() == null ? "" : error.getMessage(), 8192);
                }
                if (!collectOutput) {
                    response.data.writeInt(results.size());
                    for (Bytes result : results) result.writeTo(response);
                    return;
                }
            } else {
                try {
                    hasRows = statement instanceof PreparedStatement prepared ? prepared.execute() : statement.execute(sql);
                } catch (SQLException error) {
                    String state = error.getSQLState();
                    if ((!warnings && !collectOutput) || (state != null && state.startsWith("08")) || "57014".equals(state)) throw error;
                    executionError = cap(error.getMessage() == null ? "" : error.getMessage(), 8192);
                    if (executionError.isEmpty()) executionError = warnings ? "PostgreSQL 例程执行失败。" : "SQL 执行失败。";
                    hasRows = false;
                }
                if (explainText) {
                    request.checkCancelled();
                    writeDamengPlanText(statement, response, maxBytes, maxCell);
                    return;
                }
                int remaining = maxBytes;
                int ora17283Retries = 0;
                while (executionError.isEmpty() && results.size() < (warnings ? 63 : 64)) {
                    request.checkCancelled();
                    Part result;
                    if (hasRows) {
                        ResultSet rows;
                        try {
                            rows = statement.getResultSet();
                        } catch (SQLException rsError) {
                            if (rsError.getErrorCode() == 17283 && ora17283Retries++ == 0) {
                                try {
                                    hasRows = statement.getMoreResults(Statement.CLOSE_CURRENT_RESULT);
                                } catch (SQLFeatureNotSupportedException unsupported) {
                                    break;
                                }
                                if (!hasRows && statement.getUpdateCount() == -1) break;
                                continue;
                            }
                            throw rsError;
                        }
                        try (ResultSet activeRows = rows) {
                            result = collect(request, activeRows, maxRows, remaining, maxCell);
                        }
                    } else {
                        long affected = statement.getUpdateCount();
                        if (affected < 0 && !results.isEmpty()) break;
                        result = updateCount(Math.max(0, affected));
                    }
                    remaining -= result.cachedBytes();
                    results.add(result.bytes());
                    if (collectOutput) ServerOutputCollector.collectWarnings(statement, outputBuffer);
                    if (singleResult || (!hasRows && statement.getUpdateCount() == -1)) break;
                    try {
                        hasRows = statement.getMoreResults(Statement.CLOSE_CURRENT_RESULT);
                    } catch (SQLFeatureNotSupportedException unsupported) {
                        break;
                    }
                }
            }
            if (collectOutput) {
                boolean collectedPrintMsg = ServerOutputCollector.collectDamengPrintMsg(statement, session.outputState(), outputBuffer);
                ServerOutputCollector.collectWarnings(statement, outputBuffer);
                ServerOutputCollector.collectConnectionWarnings(connection, outputBuffer);
                if (!request.cancelled && !collectedPrintMsg) {
                    ServerOutputCollector.drainDbmsOutput(request::checkCancelled, connection, session.outputState(), outputBuffer);
                }
            }
            if (warnings || collectOutput) {
                writeText(response.data, executionError);
                if (results.isEmpty()) results.add(updateCount(0).bytes());
            }
            if (warnings) {
                final var messages = routineWarnings(request, statement, Math.min(maxRows, 256),
                    384 * 1024, maxCell);
                results.add(messages.bytes());
            }
            response.data.writeInt(results.size());
            for (Bytes result : results) result.writeTo(response);
            if (collectOutput) {
                ServerOutputCollector.write(response.data, outputBuffer);
            }
        } finally {
            request.statement = null;
        }
    }

    private record CallOutput(int index, String name, String typeName, int type) {}

    private static void routineCall(Request request, Session session, DataInputStream in, Bytes response, boolean collectOutput)
        throws SQLException, IOException {
        Connection connection = session.connection();
        String sql = readText(in);
        int maxRows = in.readInt(), maxBytes = in.readInt(), maxCell = in.readInt();
        int timeout = in.readInt(), count = in.readInt();
        if (maxRows < 1 || maxRows > 100000 || maxBytes < 128 || maxBytes > 48 * 1024 * 1024 ||
            maxCell < 1 || maxCell > 1048576 || count < 0 || count > 256)
            throw new IOException("例程结果限制或参数数量无效");
        ServerOutputCollector.OutputBuffer outputBuffer = collectOutput ? new ServerOutputCollector.OutputBuffer() : null;
        if (collectOutput) {
            ServerOutputCollector.ensureDbmsOutputEnabled(connection, session.outputState());
        }
        try (CallableStatement statement = connection.prepareCall(sql)) {
            request.statement = statement;
            if (timeout > 0) statement.setQueryTimeout(timeout);
            List<CallOutput> outputs = new ArrayList<>();
            for (int index = 1; index <= count; ++index) {
                String name = readText(in), typeName = readText(in);
                int type = in.readInt();
                boolean input = in.readBoolean(), output = in.readBoolean(), hasValue = in.readBoolean();
                if (hasValue && !input) throw new IOException("输出参数不能带输入值");
                if (output) {
                    statement.registerOutParameter(index, type);
                    outputs.add(new CallOutput(index, name, typeName, type));
                }
                if (!input) continue;
                if (!hasValue) statement.setNull(index, type);
                else if (in.readBoolean()) {
                    byte[] value = readBytes(in);
                    if (type == Types.BLOB)
                        statement.setBinaryStream(index, new ByteArrayInputStream(value), value.length);
                    else statement.setBytes(index, value);
                } else {
                    String value = readText(in);
                    if (type == Types.CLOB || type == Types.NCLOB)
                        statement.setCharacterStream(index, new StringReader(value), value.length());
                    else if (type == Types.DECIMAL) statement.setBigDecimal(index, new BigDecimal(value));
                    else statement.setObject(index, value, type);
                }
            }
            boolean trace = in.readBoolean();
            List<Part> parts = new ArrayList<>();
            int traceBudget = trace ? Math.min(1024 * 1024, maxBytes / 4) : 0;
            long affected = 0;
            SQLException callError = null;
            try {
                affected = executeRoutine(request, statement, outputs, parts, maxRows, maxBytes - traceBudget, maxCell);
            } catch (SQLException error) {
                if ((!trace && !collectOutput) || (error.getSQLState() != null && error.getSQLState().startsWith("08"))) throw error;
                callError = error;
            }
            if (trace) {
                request.checkCancelled();
                parts.add(routineWarnings(request, statement, Math.min(500, maxRows), traceBudget, maxCell));
            }
            if (collectOutput) {
                boolean collectedPrintMsg = ServerOutputCollector.collectDamengPrintMsg(statement, session.outputState(), outputBuffer);
                ServerOutputCollector.collectWarnings(statement, outputBuffer);
                ServerOutputCollector.collectConnectionWarnings(connection, outputBuffer);
                if (!request.cancelled && !collectedPrintMsg) {
                    ServerOutputCollector.drainDbmsOutput(request::checkCancelled, connection, session.outputState(), outputBuffer);
                }
            }
            if (trace || collectOutput) {
                writeText(response.data, callError == null ? "" :
                    cap(Objects.requireNonNullElse(callError.getMessage(), callError.getClass().getSimpleName()), 8192));
            }
            response.data.writeInt(Math.max(1, parts.size()));
            if (parts.isEmpty()) updateCount(affected).bytes().writeTo(response);
            else for (Part part : parts) part.bytes().writeTo(response);
            if (collectOutput) {
                ServerOutputCollector.write(response.data, outputBuffer);
            }
        } finally {
            request.statement = null;
        }
    }

    private static long executeRoutine(Request request, CallableStatement statement, List<CallOutput> outputs,
                                       List<Part> parts, int maxRows, int remaining, int maxCell)
        throws SQLException, IOException {
        request.checkCancelled();
        boolean hasRows = statement.execute();
        long affected = 0;
        List<CallOutput> scalars = new ArrayList<>();
        for (CallOutput arg : outputs) {
            request.checkCancelled();
            if (arg.type() == Types.REF_CURSOR) {
                if (parts.size() >= 63) throw new SQLException("游标数量超过结果集上限");
                Object value = statement.getObject(arg.index());
                if (value == null) continue;
                if (!(value instanceof ResultSet rows)) throw new SQLException("驱动返回了无效的游标");
                try (rows) {
                    Part result = collect(request, rows, maxRows, remaining, maxCell);
                    remaining -= result.cachedBytes();
                    parts.add(result);
                }
            } else scalars.add(arg);
        }
        if (!scalars.isEmpty()) {
            Part scalar = scalarOutputs(statement, scalars, maxCell, remaining);
            remaining -= scalar.cachedBytes();
            parts.add(0, scalar);
        }
        for (int index = 0; index < 64 && parts.size() < 63; ++index) {
            request.checkCancelled();
            if (hasRows) {
                try (ResultSet rows = statement.getResultSet()) {
                    Part result = collect(request, rows, maxRows, remaining, maxCell);
                    remaining -= result.cachedBytes();
                    parts.add(result);
                }
            } else {
                int changed = statement.getUpdateCount();
                if (changed < 0) break;
                affected += changed;
            }
            try {
                hasRows = statement.getMoreResults(Statement.CLOSE_CURRENT_RESULT);
            } catch (SQLFeatureNotSupportedException unsupported) {
                break;
            }
        }
        return affected;
    }

    private static Part routineWarnings(Request request, Statement statement, int maxLines,
                                        int budget, int maxCell) throws SQLException, IOException {
        var messages = new ArrayList<Cell>();
        int cached = 64;
        boolean clipped = false, truncated = false;
        // Preserve this statement's warnings with its results, including notices before an error.
        for (SQLWarning warning = statement.getWarnings(); warning != null; warning = warning.getNextWarning()) {
            request.checkCancelled();
            var value = boundedText(warning.getMessage(), Math.max(1, Math.min(8192, maxCell) / 2));
            if (messages.size() == maxLines || cached + 64 + value.size() > budget) {
                truncated = true;
                break;
            }
            messages.add(value);
            clipped |= value.clipped();
            cached += 64 + value.size();
        }
        Bytes result = new Bytes();
        result.data.writeInt(1);
        writeText(result.data, "会话跟踪");
        writeText(result.data, "VARCHAR");
        result.data.writeInt(messages.size());
        for (Cell message : messages) message.write(result.data);
        finish(result, 0, cached, truncated, clipped);
        return new Part(result, cached);
    }

    private static Part scalarOutputs(CallableStatement statement, List<CallOutput> outputs,
                                            int maxCell, int budget) throws SQLException, IOException {
        Bytes result = new Bytes();
        result.data.writeInt(outputs.size());
        int cached = 64;
        for (CallOutput arg : outputs) {
            writeText(result.data, arg.name());
            writeText(result.data, arg.typeName());
            cached += 96 + 2 * (arg.name().length() + arg.typeName().length());
        }
        Bytes values = new Bytes();
        boolean clipped = false;
        for (CallOutput arg : outputs) {
            if (cached > budget) break;
            Cell cell;
            int index = arg.index();
            if (arg.type() == Types.BLOB) {
                Blob blob = statement.getBlob(index);
                if (blob == null) cell = new Cell(null, null, false);
                else {
                    try (InputStream stream = blob.getBinaryStream()) {
                        byte[] input = stream.readNBytes(maxCell + 1);
                        boolean tooLong = input.length > maxCell;
                        cell = new Cell(null, tooLong ? Arrays.copyOf(input, maxCell) : input, tooLong);
                    } finally { blob.free(); }
                }
            } else if (arg.type() == Types.VARBINARY || arg.type() == Types.BINARY ||
                       arg.type() == Types.LONGVARBINARY) {
                byte[] input = statement.getBytes(index);
                boolean tooLong = input != null && input.length > maxCell;
                cell = new Cell(null, tooLong ? Arrays.copyOf(input, maxCell) : input, tooLong);
            } else if (arg.type() == Types.CLOB || arg.type() == Types.NCLOB) {
                Clob clob = statement.getClob(index);
                if (clob == null) cell = new Cell(null,null,false);
                else {
                    try {
                        int limit = Math.max(1, maxCell / 2);
                        cell = boundedText(clob.getSubString(1, (int)Math.min(clob.length(), limit + 1)), limit);
                    } finally { clob.free(); }
                }
            } else cell = boundedText(statement.getString(index), Math.max(1, maxCell / 2));
            cached += cell.size();
            clipped |= cell.clipped();
            cell.write(values.data);
        }
        if (cached > budget) {
            result.data.writeInt(0);
            finish(result, 0, 0, true, false);
            return new Part(result, 0);
        }
        result.data.writeInt(1);
        values.writeTo(result);
        finish(result, 0, cached, false, clipped);
        return new Part(result, cached);
    }

    private static void writeDamengPlanText(Statement statement, Bytes response, int maxBytes, int maxCell)
        throws SQLException, IOException {
        final String plan;
        try {
            plan = (String) statement.getClass().getMethod("getExplain").invoke(statement);
        } catch (ReflectiveOperationException ex) {
            throw new SQLException("达梦 JDBC 驱动无法读取文本执行计划", ex);
        }
        if (plan == null || plan.isBlank())
            throw new SQLException("达梦 JDBC 驱动未返回文本执行计划");
        String value = cap(plan, Math.min(maxCell, maxBytes - 112) / 2);
        response.data.writeInt(1); // Results.
        response.data.writeInt(1); // Columns.
        writeText(response.data, "PLAN");
        writeText(response.data, "VARCHAR");
        response.data.writeInt(1); // Rows.
        response.data.writeByte(1);
        writeText(response.data, value);
        finish(response, -1, 112 + value.length() * 2L, false, value.length() != plan.length());
    }

    private static void firebirdPreparedPlan(Request request, Connection connection, DataInputStream in, Bytes response)
        throws SQLException, IOException {
        String sql = readText(in);
        int maxRows = in.readInt(), maxBytes = in.readInt(), maxCell = in.readInt();
        int timeout = in.readInt(), parameterCount = in.readInt();
        if (maxRows < 1 || maxRows > 100000 || maxBytes < 128 || maxBytes > 48 * 1024 * 1024 ||
            maxCell < 1 || maxCell > 1048576 || parameterCount < 0 || parameterCount > 65535)
            throw new IOException("JDBC 结果限制或参数数量无效");
        if (parameterCount != 0) throw new SQLException("Firebird 预编译执行计划不支持参数绑定");
        try (PreparedStatement prepared = connection.prepareStatement(sql)) {
            request.statement = prepared;
            if (timeout > 0) prepared.setQueryTimeout(timeout);
            Object target = prepared;
            try {
                Class<?> fbStmt = Class.forName("org.firebirdsql.jdbc.FirebirdPreparedStatement",
                    false, prepared.getClass().getClassLoader());
                if (prepared.isWrapperFor(fbStmt)) target = prepared.unwrap(fbStmt);
            } catch (Throwable ignored) {}
            String plan = null;
            for (String methodName : new String[]{"getExplainedExecutionPlan", "getExecutionPlan"}) {
                try {
                    Object res = target.getClass().getMethod(methodName).invoke(target);
                    if (res instanceof String s && !s.isBlank()) {
                        plan = s;
                        break;
                    }
                } catch (ReflectiveOperationException ignored) {}
            }
            if (plan == null || plan.isBlank())
                throw new SQLException("Firebird JDBC 驱动未返回执行计划");
            String value = cap(plan, Math.min(maxCell, Math.max(128, maxBytes - 112)) / 2);
            response.data.writeInt(1); // Results.
            response.data.writeInt(1); // Columns.
            writeText(response.data, "PLAN");
            writeText(response.data, "VARCHAR");
            response.data.writeInt(1); // Rows.
            response.data.writeByte(1);
            writeText(response.data, value);
            finish(response, -1, 112 + value.length() * 2L, false, value.length() != plan.length());
        } finally {
            request.statement = null;
        }
    }

    private static void bind(PreparedStatement statement, DataInputStream in, int index)
        throws SQLException, IOException {
        switch (in.readUnsignedByte()) {
            case 0 -> {
                String name = statement.getClass().getName();
                if (name.startsWith("com.microsoft.sqlserver.jdbc.")) {
                    statement.setObject(index, null);
                } else if (name.startsWith("oracle.jdbc.")) {
                    statement.setNull(index, Types.VARCHAR);
                } else {
                    statement.setNull(index, Types.NULL);
                }
            }
            case 1 -> statement.setString(index, readText(in));
            case 2 -> statement.setBytes(index, readBytes(in));
            case 3 -> statement.setBoolean(index, in.readBoolean());
            case 4 -> statement.setLong(index, in.readLong());
            case 5 -> statement.setDouble(index, in.readDouble());
            case 6 -> {
                try {
                    statement.setBigDecimal(index, new BigDecimal(new String(readBytes(in), StandardCharsets.UTF_8)));
                } catch (NumberFormatException error) {
                    throw new SQLException("无效的十进制参数", error);
                }
            }
            case 7 -> {
                byte[] bytes = readBytes(in);
                statement.setBinaryStream(index, new ByteArrayInputStream(bytes), bytes.length);
            }
            case 8 -> {
                String text = readText(in);
                statement.setCharacterStream(index, new StringReader(text), text.length());
            }
            case 9 -> bindTyped(statement, in, index);
            default -> throw new IOException("无效 JDBC 参数类型");
        }
    }

    private static void bindTyped(PreparedStatement statement, DataInputStream in, int index)
        throws SQLException, IOException {
        int type = in.readInt(), encoding = in.readUnsignedByte();
        if (encoding == 0) {
            statement.setNull(index, type);
            return;
        }
        if (encoding == 2 && (type == Types.BINARY || type == Types.VARBINARY || type == Types.LONGVARBINARY)) {
            statement.setBytes(index, readBytes(in));
            return;
        }
        if (encoding != 1) throw new IOException("无效 JDBC 参数编码。");
        String value = readText(in);
        try {
            switch (type) {
                case Types.TINYINT, Types.SMALLINT, Types.INTEGER, Types.BIGINT ->
                    statement.setObject(index, new BigDecimal(value), type);
                case Types.DECIMAL, Types.NUMERIC -> statement.setBigDecimal(index, new BigDecimal(value));
                case Types.FLOAT, Types.REAL, Types.DOUBLE -> {
                    double numeric = Double.parseDouble(value);
                    if (!Double.isFinite(numeric)) throw new IllegalArgumentException();
                    statement.setObject(index, numeric, type);
                }
                case Types.BOOLEAN, Types.BIT -> {
                    boolean flag = value.equalsIgnoreCase("true") || value.equalsIgnoreCase("t") || value.equals("1");
                    if (!flag && !(value.equalsIgnoreCase("false") || value.equalsIgnoreCase("f") || value.equals("0")))
                        throw new IllegalArgumentException();
                    statement.setBoolean(index, flag);
                }
                case Types.DATE -> statement.setDate(index, java.sql.Date.valueOf(value));
                case Types.TIME -> {
                    if (value.indexOf('.') >= 0)
                        statement.setObject(index, java.time.LocalTime.parse(value), Types.TIME);
                    else statement.setTime(index, Time.valueOf(value));
                }
                case Types.TIMESTAMP -> statement.setTimestamp(index, Timestamp.valueOf(value.replace('T', ' ')));
                case Types.CHAR, Types.VARCHAR, Types.LONGVARCHAR -> statement.setString(index, value);
                case Types.NCHAR, Types.NVARCHAR, Types.LONGNVARCHAR -> statement.setNString(index, value);
                default -> throw new IOException("不支持的 JDBC 标量参数类型。");
            }
        } catch (IllegalArgumentException invalid) {
            throw new SQLException("JDBC 字段值与声明类型不匹配。");
        }
    }

    private record Part(Bytes bytes, int cachedBytes) {}

    private static Part updateCount(long affected) throws IOException {
        Bytes result = new Bytes();
        result.data.writeInt(0); // Columns
        result.data.writeInt(0); // Rows
        finish(result, affected, 0, false, false);
        return new Part(result, 0);
    }

    private static Part collect(Request request, ResultSet rows, int maxRows, int maxBytes, int maxCell)
        throws SQLException, IOException {
        return collect(request, rows, maxRows, maxBytes, maxCell, 0);
    }

    private static Part collect(Request request, ResultSet rows, int maxRows, int maxBytes, int maxCell, int offset)
        throws SQLException, IOException {
        ResultSetMetaData metadata = rows.getMetaData();
        int columns = metadata.getColumnCount();
        if (columns < 1 || columns > MAX_COLUMNS) throw new SQLException("JDBC 结果列数超出限制");
        String driverClass = rows.getClass().getName();
        boolean hive = driverClass.startsWith("org.apache.hive.jdbc.");
        boolean interSystems = driverClass.startsWith("com.intersystems.") || driverClass.startsWith("com.intersys.");
        var neo4j = driverClass.startsWith("org.neo4j.jdbc.") ? new Neo4jGraph(rows.getClass().getClassLoader()) : null;
        boolean materializedPages = hive || driverClass.startsWith("io.trino.jdbc.") ||
            driverClass.startsWith("io.prestosql.jdbc.") || driverClass.startsWith("org.apache.ignite.internal.jdbc.thin.");
        int[] types = new int[columns];
        Bytes part = new Bytes();
        part.data.writeInt(columns);
        int cached = 0;
        for (int column = 1; column <= columns; ++column) {
            types[column - 1] = metadata.getColumnType(column);
            String name = cap(metadata.getColumnLabel(column), 512);
            String type = cap(metadata.getColumnTypeName(column), 128);
            writeText(part.data, name);
            writeText(part.data, type);
            cached += 48 + 2 * (name.length() + type.length());
        }
        // Column metadata participates in the same budget across all result sets.
        if (cached > maxBytes) {
            Bytes empty = new Bytes();
            empty.data.writeInt(0);
            empty.data.writeInt(0);
            finish(empty, 0, 0, true, false);
            return new Part(empty, 0);
        }
        Bytes body = new Bytes();
        int count = 0;
        boolean truncated = false, cellTruncated = false;
        while (rows.next()) {
            request.checkCancelled();
            if (offset > 0) {
                --offset;
                continue;
            }
            if (count >= maxRows || cached + 64 + columns * 48 > maxBytes) {
                truncated = true;
                break;
            }
            Bytes row = new Bytes();
            int logicalSize = 64 + columns * 48;
            boolean clipped = false;
            for (int column = 1; column <= columns; ++column) {
                Cell cell = readCell(rows, column, types[column - 1], maxCell, materializedPages, hive, interSystems, neo4j);
                logicalSize += cell.size();
                if (cached + logicalSize > maxBytes) break;
                cell.write(row.data);
                clipped |= cell.clipped();
            }
            if (cached + logicalSize > maxBytes) {
                truncated = true;
                break;
            }
            row.writeTo(body);
            cached += logicalSize;
            cellTruncated |= clipped;
            ++count;
        }
        part.data.writeInt(count);
        body.writeTo(part);
        finish(part, 0, cached, truncated, cellTruncated);
        return new Part(part, cached);
    }

    private record Cell(String text, byte[] binary, boolean clipped) {
        int size() { return binary != null ? binary.length : text == null ? 0 : text.length() * 2; }

        void write(DataOutputStream out) throws IOException {
            if (binary != null) {
                out.writeByte(2);
                out.writeInt(binary.length);
                out.write(binary);
            } else if (text != null) {
                out.writeByte(1);
                writeText(out, text);
            } else {
                out.writeByte(0);
            }
        }
    }

    private static Cell readCell(ResultSet rows, int column, int type, int limit,
                                 boolean materializedPages, boolean hive, boolean interSystems, Neo4jGraph neo4j)
        throws SQLException, IOException {
        if (neo4j != null) {
            var value = rows.getObject(column);
            if (value == null) return new Cell(null, null, false);
            if (value instanceof byte[] bytes)
                return bytes.length <= limit ? new Cell(null,bytes,false) : new Cell(null,Arrays.copyOf(bytes,limit),true);
            int chars = Math.max(1, limit / 2);
            if (value instanceof String || value instanceof Number || value instanceof Boolean)
                return boundedText(value.toString(),chars);
            var encoded = neo4j.encode(value,chars);
            return new Cell(encoded.text(),null,encoded.clipped());
        }
        if (type == Types.BLOB || type == Types.BINARY || type == Types.VARBINARY ||
            type == Types.LONGVARBINARY) {
            if (materializedPages) {
                byte[] bytes = hive ? (byte[]) rows.getObject(column) : rows.getBytes(column);
                if (bytes == null || bytes.length <= limit) return new Cell(null, bytes, false);
                return new Cell(null, Arrays.copyOf(bytes, limit), true);
            }
            try (InputStream input = rows.getBinaryStream(column)) {
                if (input == null) return new Cell(null, null, false);
                byte[] bytes = input.readNBytes(limit + 1);
                boolean clipped = bytes.length > limit;
                return new Cell(null, clipped ? Arrays.copyOf(bytes, limit) : bytes, clipped);
            }
        }
        int characters = Math.max(1, limit / 2);
        // InterSystems character-stream getters throw on SQL NULL for scalar text.
        if (interSystems && (type == Types.VARCHAR || type == Types.NVARCHAR || type == Types.CHAR || type == Types.NCHAR))
            return boundedText(rows.getString(column), characters);
        // These JDBC drivers expose protocol pages and omit the ResultSet stream getters.
        if (!materializedPages && (type == Types.CLOB || type == Types.NCLOB || type == Types.LONGVARCHAR ||
            type == Types.LONGNVARCHAR || type == Types.SQLXML ||
            type == Types.VARCHAR || type == Types.NVARCHAR || type == Types.CHAR || type == Types.NCHAR)) {
            try (Reader reader = rows.getCharacterStream(column)) {
                if (reader == null) return new Cell(null, null, false);
                StringBuilder text = new StringBuilder(Math.min(4096, characters));
                char[] buffer = new char[Math.min(4096, characters + 1)];
                while (text.length() <= characters) {
                    int read = reader.read(buffer, 0, Math.min(buffer.length, characters + 1 - text.length()));
                    if (read < 0) break;
                    text.append(buffer, 0, read);
                }
                return boundedText(text.toString(), characters);
            }
        }
        // getString preserves numeric precision and avoids a JVM-local timezone conversion.
        return boundedText(rows.getString(column), characters);
    }

    private static Cell boundedText(String value, int limit) {
        if (value == null || value.length() <= limit) return new Cell(value, null, false);
        int end = limit - 1;
        if (end > 0 && Character.isHighSurrogate(value.charAt(end - 1))) --end;
        return new Cell(value.substring(0, end) + "…", null, true);
    }

    private static void finish(Bytes buffer, long affected, long cached, boolean truncated,
                               boolean cellTruncated) throws IOException {
        buffer.data.writeLong(affected);
        buffer.data.writeLong(cached);
        buffer.data.writeBoolean(truncated);
        buffer.data.writeBoolean(cellTruncated);
    }

    private static String cap(String text, int max) {
        return text == null ? "" : text.length() > max ? text.substring(0, max) : text;
    }

    private static String readText(DataInputStream in) throws IOException {
        return new String(readBytes(in), StandardCharsets.UTF_16BE);
    }

    private static byte[] readBytes(DataInputStream in) throws IOException {
        int length = in.readInt();
        if (length == -1) return new byte[0]; // Qt null QByteArray/QString
        if (length < 0 || length > in.available()) throw new IOException("JDBC 请求帧不完整");
        return in.readNBytes(length);
    }

    private static void writeText(DataOutputStream out, String text) throws IOException {
        byte[] bytes = (text == null ? "" : text).getBytes(StandardCharsets.UTF_16BE);
        out.writeInt(bytes.length);
        out.write(bytes);
    }

    private static Bytes errorText(String text) throws IOException {
        Bytes response = new Bytes();
        writeText(response.data, cap(text, 4096));
        return response;
    }

    private static final class Bytes extends ByteArrayOutputStream {
        final DataOutputStream data = new DataOutputStream(this);
    }
}
