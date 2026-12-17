#include "workbench_regression_test.hpp"

void WorkbenchRegressionTest::testMetadataSchemaTableSearch() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    quesail::MetadataStore store(dir.filePath("metadata.sqlite"));

    quesail::MetadataSnapshot snap;
    snap.key = QStringLiteral("p1|mydb|order");
    snap.profileId = QStringLiteral("p1");
    snap.identity = QStringLiteral("id1");
    snap.database = QStringLiteral("mydb");
    snap.schema = QStringLiteral("order");
    snap.driver = quesail::DatabaseKind::PostgreSQL;
    snap.refreshedMs = QDateTime::currentMSecsSinceEpoch();
    snap.verified = true;
    snap.tablesComplete = true;
    snap.columnsComplete = true;

    quesail::MetadataObject tbl1;
    tbl1.key = QStringLiteral("order.order_info");
    tbl1.kind = QStringLiteral("table");
    tbl1.database = QStringLiteral("mydb");
    tbl1.schema = QStringLiteral("order");
    tbl1.name = QStringLiteral("order_info");
    tbl1.columns = {
        {QStringLiteral("id"), QStringLiteral("bigint"), {}, 1},
        {QStringLiteral("user_id"), QStringLiteral("bigint"), {}, 2},
    };
    snap.objects.append(tbl1);

    quesail::MetadataObject tbl2;
    tbl2.key = QStringLiteral("archive.order_info");
    tbl2.kind = QStringLiteral("table");
    tbl2.database = QStringLiteral("mydb");
    tbl2.schema = QStringLiteral("archive");
    tbl2.name = QStringLiteral("order_info");
    tbl2.columns = {{QStringLiteral("id"), QStringLiteral("bigint"), {}, 1}};
    snap.objects.append(tbl2);

    store.replace(snap);

    const auto bySchemaTable = store.searchObjectNames("p1", "id1", "order.order_info", 20);
    QCOMPARE(bySchemaTable.size(), 1);
    QCOMPARE(bySchemaTable.first().schema, QStringLiteral("order"));
    QCOMPARE(bySchemaTable.first().name, QStringLiteral("order_info"));

    const auto byDbSchemaTable = store.searchObjectNames("p1", "id1", "mydb.archive.order_info", 20);
    QCOMPARE(byDbSchemaTable.size(), 1);
    QCOMPARE(byDbSchemaTable.first().schema, QStringLiteral("archive"));

    const auto byName = store.searchObjectNames("p1", "id1", "order_info", 20);
    QCOMPARE(byName.size(), 2);

    const auto byTableCol = store.searchObjectNames("p1", "id1", "order_info.user_id", 20);
    QCOMPARE(byTableCol.size(), 1);
    QCOMPARE(byTableCol.first().kind, QStringLiteral("column"));
    QCOMPARE(byTableCol.first().name, QStringLiteral("user_id"));
    QCOMPARE(byTableCol.first().parent, QStringLiteral("order_info"));
}

void WorkbenchRegressionTest::testSqlServerAuthModes() {
    quesail::ConnectionProfile p;
    p.driver = quesail::DatabaseKind::SQLServer;
    p.host = QStringLiteral("sql.corp.local");
    p.port = 1433;
    p.database = QStringLiteral("Orders");
    p.user = QStringLiteral("alice");
    p.password = QStringLiteral("secret");
    p.tls = true;
    p.ssl.verification = quesail::SslVerification::Identity;

    p.advanced.sqlServerAuthMode = quesail::SqlServerAuthMode::SqlPassword;
    QVERIFY(!quesail::sqlServerUsesExternalAuth(p));
    const QString sqlPwd = quesail::buildSqlServerOdbcConnectionString(p, QStringLiteral("ODBC Driver 18 for SQL Server"));
    QVERIFY(sqlPwd.contains(QStringLiteral(";UID={alice};PWD={secret};")));

    p.advanced.sqlServerAuthMode = quesail::SqlServerAuthMode::WindowsIntegrated;
    QVERIFY(quesail::sqlServerUsesExternalAuth(p));
    const QString winAuth = quesail::buildSqlServerOdbcConnectionString(p, QStringLiteral("ODBC Driver 18 for SQL Server"));
    QVERIFY(winAuth.contains(QStringLiteral(";Trusted_Connection=yes;")));
    QVERIFY(!winAuth.contains(QStringLiteral(";PWD=")));

    p.advanced.sqlServerAuthMode = quesail::SqlServerAuthMode::AzureEntraPassword;
    QVERIFY(!quesail::sqlServerUsesExternalAuth(p));
    const QString entraPwd = quesail::buildSqlServerOdbcConnectionString(p, QStringLiteral("ODBC Driver 18 for SQL Server"));
    QVERIFY(entraPwd.contains(QStringLiteral(";Authentication=ActiveDirectoryPassword;UID={alice};PWD={secret};")));

    p.advanced.sqlServerAuthMode = quesail::SqlServerAuthMode::AzureEntraInteractive;
    QVERIFY(quesail::sqlServerUsesExternalAuth(p));
    const QString entraInt = quesail::buildSqlServerOdbcConnectionString(p, QStringLiteral("ODBC Driver 18 for SQL Server"));
    QVERIFY(entraInt.contains(QStringLiteral(";Authentication=ActiveDirectoryInteractive;UID={alice};")));
    QVERIFY(!entraInt.contains(QStringLiteral(";PWD=")));

    p.advanced.sqlServerAuthMode = quesail::SqlServerAuthMode::AzureEntraDefault;
    p.user.clear();
    QVERIFY(quesail::sqlServerUsesExternalAuth(p));
    const QString entraDef = quesail::buildSqlServerOdbcConnectionString(p, QStringLiteral("ODBC Driver 18 for SQL Server"));
    QVERIFY(entraDef.contains(QStringLiteral(";Authentication=ActiveDirectoryDefault;")));
    QVERIFY(!entraDef.contains(QStringLiteral(";UID=")));

    // JSON roundtrip
    const QJsonObject json = quesail::connectionOptionsJson(p);
    quesail::ConnectionProfile restored;
    restored.driver = quesail::DatabaseKind::SQLServer;
    quesail::readConnectionOptions(restored, json);
    QCOMPARE(restored.advanced.sqlServerAuthMode, quesail::SqlServerAuthMode::AzureEntraDefault);

    // Reject delimiter injection in host
    p.host = QStringLiteral("bad;host");
    bool threw = false;
    try {
        (void)quesail::buildSqlServerOdbcConnectionString(p, QStringLiteral("ODBC Driver 18 for SQL Server"));
    } catch (const std::runtime_error &) {
        threw = true;
    }
    QVERIFY(threw);
}

void WorkbenchRegressionTest::testOpenSshIncludeExpansion() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("conf.d")));

    const QString inc1Path = dir.filePath(QStringLiteral("conf.d/01-prod.conf"));
    const QString inc2Path = dir.filePath(QStringLiteral("conf.d/02-loop.conf"));
    const QString mainPath = dir.filePath(QStringLiteral("config"));

    {
        QFile f(inc1Path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("Host prod-db\n  HostName 10.10.1.5\n  User deploy\n  Port 2222\n");
    }
    {
        // Mutual include cycle back to 01-prod.conf should be safely guarded without infinite recursion.
        QFile f(inc2Path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("Include 01-prod.conf\nHost staging-db\n  HostName 10.10.2.8\n  User ops\n");
    }
    const QByteArray mainCfg =
        "Include conf.d/*.conf\n"
        "Host jump-box\n"
        "  HostName 192.168.1.10\n"
        "  User admin\n";

    QStringList issues;
    const auto parsed = parseOpenSshConfigData(mainCfg, dir.path(), issues);
    QStringList names;
    for (const auto &c : parsed.connections)
        names << c.name;
    QVERIFY(names.contains(QStringLiteral("prod-db")));
    QVERIFY(names.contains(QStringLiteral("staging-db")));
    QVERIFY(names.contains(QStringLiteral("jump-box")));

    const auto prodIt = std::find_if(parsed.connections.cbegin(), parsed.connections.cend(), [](const auto &c) {
        return c.name == QLatin1String("prod-db");
    });
    QVERIFY(prodIt != parsed.connections.cend());
    QCOMPARE(prodIt->host, QStringLiteral("10.10.1.5"));
    QCOMPARE(prodIt->port, 2222);
    QCOMPARE(prodIt->user, QStringLiteral("deploy"));
    Q_UNUSED(mainPath);
}

void WorkbenchRegressionTest::testResultModelTypeColorsAndUnixTimestamp() {
    ResultModel model;
    quesail::QueryResult res;
    res.columns = {QStringLiteral("id"), QStringLiteral("ok"), QStringLiteral("raw"), QStringLiteral("created_at"), QStringLiteral("note")};
    res.columnTypes = {QStringLiteral("BIGINT"), QStringLiteral("BOOLEAN"), QStringLiteral("BLOB"), QStringLiteral("BIGINT"), QStringLiteral("VARCHAR")};
    res.rows = {
        {QVariant(qint64(42)), QVariant(true), QVariant(QByteArray("\x01\x02", 2)), QVariant(qint64(1700000000)), QVariant()},
        {QVariant(qint64(7)), QVariant(false), QVariant(QByteArray("\x03", 1)), QVariant(qint64(1700000100)), QVariant(QStringLiteral("2025-01-01 10:00:00"))},
    };
    model.setResult(res);

    // Type color-coding enabled by default
    QVERIFY(model.typeColorCodingEnabled());
    QVERIFY(model.data(model.index(0, 0), Qt::ForegroundRole).value<QColor>().isValid()); // int
    QVERIFY(model.data(model.index(0, 1), Qt::ForegroundRole).value<QColor>().isValid()); // bool
    QVERIFY(model.data(model.index(0, 2), Qt::ForegroundRole).value<QColor>().isValid()); // blob
    QVERIFY(model.data(model.index(0, 4), Qt::ForegroundRole).value<QColor>().isValid()); // null
    QVERIFY(model.data(model.index(1, 4), Qt::ForegroundRole).value<QColor>().isValid()); // temporal string

    // UnixSeconds formatting + raw value in tooltip
    model.setColumnFormat(3, ResultModel::ColumnDisplayFormat::UnixSeconds);
    const QString formattedSec = model.data(model.index(0, 3), Qt::DisplayRole).toString();
    const QString expectedSec = QDateTime::fromSecsSinceEpoch(1700000000).toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    QCOMPARE(formattedSec, expectedSec);
    QVERIFY(model.data(model.index(0, 3), Qt::ToolTipRole).toString().contains(QStringLiteral("1700000000")));

    // UnixMilliseconds formatting
    res.rows[0][3] = QVariant(qint64(1700000000123LL));
    model.setResultPreservingView(res);
    QCOMPARE(model.columnFormat(3), ResultModel::ColumnDisplayFormat::UnixSeconds);
    model.setColumnFormat(3, ResultModel::ColumnDisplayFormat::UnixMilliseconds);
    const QString expectedMs = QDateTime::fromMSecsSinceEpoch(1700000000123LL).toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz"));
    QCOMPARE(model.data(model.index(0, 3), Qt::DisplayRole).toString(), expectedMs);

    // Filter + sort preserved across setResultPreservingView
    model.setFilter(ResultModel::Filter{0, ResultModel::FilterOperator::Equals, QStringLiteral("42")});
    model.setSortColumn(0, Qt::DescendingOrder);
    QCOMPARE(model.rowCount(), 1);
    model.setResultPreservingView(res);
    QVERIFY(model.hasFilter());
    QCOMPARE(model.sortColumns().size(), 1);
    QCOMPARE(model.rowCount(), 1);
    QCOMPARE(model.data(model.index(0, 0), Qt::UserRole).toLongLong(), qint64(42));
}

void WorkbenchRegressionTest::testSqlCodeScreenshotRendering() {
    const QImage normal = renderSqlCodeScreenshot(
        QStringLiteral("SELECT id, name\nFROM orders\nWHERE created_at >= '2026-01-01';"),
        quesail::DatabaseKind::PostgreSQL, false);
    QVERIFY(!normal.isNull());
    QVERIFY(normal.width() > 300);
    QVERIFY(normal.height() > 80);

    QStringList manyLines;
    for (int i = 0; i < 160; ++i)
        manyLines << QStringLiteral("SELECT %1 AS col_%1;").arg(i);
    const QImage bounded = renderSqlCodeScreenshot(manyLines.join('\n'), quesail::DatabaseKind::MySQL, true);
    QVERIFY(!bounded.isNull());
    // Bounded to 120 lines + truncation banner, so height remains strictly bounded.
    QVERIFY(bounded.deviceIndependentSize().height() < 4000);
}

void WorkbenchRegressionTest::testCsvCommaQuoting() {
    // CSV export must quote fields containing commas, quotes, or newlines.
    quesail::QueryResult res;
    res.columns = {QStringLiteral("id"), QStringLiteral("note")};
    res.rows = {
        {1, QStringLiteral("hello, world")},
        {2, QStringLiteral("say \"hi\"")},
    };
    const QByteArray csv = quesail::exportResult(res, quesail::ResultExportFormat::Csv, quesail::DatabaseKind::MySQL);
    const QString text = QString::fromUtf8(csv);
    QVERIFY(text.contains(QStringLiteral("\"hello, world\"")));
    QVERIFY(text.contains(QStringLiteral("\"say \"\"hi\"\"\"")));
}

void WorkbenchRegressionTest::testXlsxDecimalAndLeadingZeros() {
    // XLSX export/import preserves decimals, leading zeros, Chinese, and NULL.
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("export.xlsx"));

    quesail::XlsxSheetData sheet;
    sheet.name = QStringLiteral("Data");
    sheet.columns = {QStringLiteral("code"), QStringLiteral("amount"), QStringLiteral("label"), QStringLiteral("empty")};
    sheet.rows = {
        {QStringLiteral("001234"), QStringLiteral("123456.78901234"), QStringLiteral("测试中文"), QVariant()},
    };
    const auto writeRes = quesail::writeXlsxFile(path, {sheet});
    QVERIFY2(writeRes.error.isEmpty(), qPrintable(writeRes.error));

    QVector<QVector<QVariant>> readRows;
    QVERIFY(quesail::streamXlsxRows(path, 0, [&](const QVector<QVariant> &row) {
        readRows.append(row);
        return true;
    }));
    QCOMPARE(readRows.size(), 2); // header + 1 data row
    QCOMPARE(readRows[1][0].toString(), QStringLiteral("001234"));
    QCOMPARE(readRows[1][1].toString(), QStringLiteral("123456.78901234"));
    QCOMPARE(readRows[1][2].toString(), QStringLiteral("测试中文"));
    QVERIFY(!readRows[1].value(3).isValid() || readRows[1].value(3).isNull());
}

void WorkbenchRegressionTest::testLongFailedSqlExport() {
    using namespace quesail;
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    ConnectionProfile profile;
    profile.id = "long-failed-export";
    profile.driver = DatabaseKind::SQLite;
    profile.database = dir.filePath("empty.sqlite");
    QFile db(profile.database);
    QVERIFY(db.open(QIODevice::WriteOnly));
    db.close();

    const QString statement = "INSERT INTO missing_table VALUES ('" + QString(262144, 'x') + "末尾;ok');";
    const auto bytes = statement.toUtf8();
    const std::string_view source(bytes.constData(), std::size_t(bytes.size()));
    const auto spans = sql::splitStatements(source, sql::Dialect::MySQL, {maxSqlTaskFileBytes, 2});
    QCOMPARE(spans.size(), std::size_t(1));
    const auto sqlText = sql::statementSource(source, spans.front(), sql::Dialect::MySQL);
    QVERIFY(sqlText.find("末尾;ok'") != std::string_view::npos);

    QFile file(dir.filePath("large.sql"));
    QVERIFY(file.open(QIODevice::WriteOnly));
    const auto script = bytes + QByteArray("\nSELECT * FROM missing_table;\n").repeated(1999) +
                        "SELECT * FROM last_missing;";
    QCOMPARE(file.write(script), qint64(script.size()));
    file.close();
    SqlFileTask request;
    request.files = {file.fileName()};
    request.continueOnError = true;
    const auto result = executeSqlFileTask(profile, request, {cancellation(), {}});
    QVERIFY(result.failedSqlExport.contains(statement));
    QVERIFY(result.failedSqlExport.contains("另有 1 条语句未导出"));
    QVERIFY(result.detail.contains("另有 1 条语句未导出"));
    QVERIFY(!result.failedSqlExport.contains("last_missing"));
    const auto report = formatFailedSqlExport({{"x\r\ny.sql", 1, "SELECT 1", "error"}});
    QVERIFY(!report.contains("\ny.sql"));
}

void WorkbenchRegressionTest::testSqlFileDirectiveLexing() {
    using namespace quesail;
    using D = sql::Dialect;
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto write = [&](const QString &name, const QString &script) {
        QFile file(dir.filePath(name));
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        const auto bytes = script.toUtf8();
        QCOMPARE(file.write(bytes), qint64(bytes.size()));
    };
    const QString leaf = "SELECT 2 FROM dual;";
    write("leaf.sql", leaf);
    const QVector<QPair<D, QString>> cases{
        {D::Oracle, "SELECT nq'[don't\nPROMPT literal\n@missing.sql\nSET ECHO OFF\n]' FROM dual;"},
        {D::Oracle, "SELECT q'!a'b\nREM data\n@@missing.sql\n!' FROM dual;"},
        {D::Oracle, "SELECT \"a\"\"b\nSPOOL literal\n@missing.sql\n\" FROM dual;"},
        {D::Oracle, "UPDATE flags\nSET feedback = 'yes'\nWHERE id=1;"},
        {D::PostgreSQL, "DO $body$\nBEGIN\nPROMPT inside\n\\ir missing.sql\nEND\n$body$;"},
        {D::PostgreSQL, "/* outer /* inner */\n\\i missing.sql\nSET VERIFY OFF\n*/\nSELECT 1;"},
        {D::MySQL, "SELECT 'it\\'s\nSOURCE missing.sql;\nmore';"},
        {D::MySQL, "SELECT `odd\n\\. missing.sql\nname` FROM t;"},
        {D::SQLServer, "SELECT [quoted]]\n@missing.sql\nname] FROM t;"}
    };
    for (const auto &entry : cases) {
        const auto script = QStringLiteral("PROMPT don't parse this as SQL\n") + entry.second + "\nPROMPT done\n";
        QStringList prompts;
        const auto stripped = stripOracleSqlPlusDirectives(script, &prompts, entry.first);
        QCOMPARE(stripped, "\n" + entry.second + "\n\n");
        QCOMPARE(prompts, QStringList({"don't parse this as SQL", "done"}));
        SqlFileIncludeOptions options;
        options.dialect = entry.first;
        options.sqlPlusDirectives = true;
        write("root.sql", script + "@leaf.sql\n");
        const auto result = expandSqlFileIncludes(dir.filePath("root.sql"), {}, options);
        QCOMPARE(result.includedFiles.size(), 1);
        QCOMPARE(result.sql, script + leaf + "\n");
    }
    QCOMPARE(stripOracleSqlPlusDirectives("SET DEFINE OFF\r\nSELECT 1 FROM dual;\r\n"),
             QString("\r\nSELECT 1 FROM dual;\r\n"));
    write("child.sql", "\\ir leaf.sql\n");
    write("root.sql", "SOURCE child.sql;\n");
    QCOMPARE(expandSqlFileIncludes(dir.filePath("root.sql")).sql, leaf + "\n\n");
    write("child.sql", "@root.sql\n");
    QVERIFY_THROWS_EXCEPTION(std::runtime_error, expandSqlFileIncludes(dir.filePath("root.sql")));
}

void WorkbenchRegressionTest::testViewDefinitionNavigation() {
    using namespace quesail;
    SqlEditor editor;
    auto snapshot = std::make_shared<MetadataSnapshot>();
    snapshot->driver = DatabaseKind::SQLServer;
    snapshot->database = "sales";
    snapshot->schema = "dbo";
    snapshot->searchPath = {snapshot->schema};
    snapshot->verified = snapshot->tablesComplete = true;
    snapshot->refreshedMs = QDateTime::currentMSecsSinceEpoch();
    for (const auto &kind : {"table", "view", "materializedView"}) {
        MetadataObject object;
        object.database = "sales";
        object.schema = kind;
        object.kind = kind;
        object.name = "DailyOrders";
        snapshot->objects.push_back(object);
    }
    editor.setDiagnosticContext(snapshot->driver, snapshot->database, snapshot->schema);
    editor.setMetadataSnapshot(snapshot);
    editor.show();
    editor.setFocus();
    QSignalSpy jump(&editor, &SqlEditor::objectNavigationRequested);
    for (const auto &object : snapshot->objects) {
        const QString text = QStringLiteral("SELECT * FROM [%1].[DailyOrders]").arg(object.schema);
        editor.setPlainText(text);
        auto caret = editor.textCursor();
        caret.setPosition(int(text.indexOf("DailyOrders")) + 3);
        editor.setTextCursor(caret);
        QVERIFY(editor.triggerDefinitionJump());
        QCOMPARE(jump.size(), 1);
        const auto request = jump.takeFirst();
        QCOMPARE(request[0].toString(), object.schema);
        QCOMPARE(request[1].toString(), object.name);
        QVERIFY(request[2].toBool());
        QCOMPARE(request[3].toString(), object.kind);
        QTest::mouseClick(editor.viewport(), Qt::LeftButton, Qt::ControlModifier,
                          editor.cursorRect().center());
        QCOMPARE(jump.size(), 1);
        const auto clicked = jump.takeFirst();
        QCOMPARE(clicked[2].toBool(), object.kind != "table");
        QCOMPARE(clicked[3].toString(), object.kind);
        QCOMPARE(editor.toPlainText(), text);
    }
}

void WorkbenchRegressionTest::testManualF6Completion() {
    using namespace quesail;
    SqlEditor editor;
    ApplicationSettings settings;
    settings.editorCompletion = false;
    editor.applyPreferences(settings);
    auto snapshot = std::make_shared<MetadataSnapshot>();
    snapshot->driver = DatabaseKind::Oracle;
    snapshot->database = "app";
    snapshot->schema = "APP";
    snapshot->searchPath = {snapshot->schema};
    snapshot->refreshedMs = QDateTime::currentMSecsSinceEpoch();
    snapshot->verified = snapshot->columnsComplete = snapshot->tablesComplete = true;
    MetadataObject table;
    table.database = snapshot->database;
    table.schema = snapshot->schema;
    table.kind = "table";
    table.name = "SALES_ORDERS";
    table.columns = {{"ORDER_ID", "NUMBER"}};
    snapshot->objects.push_back(table);
    editor.setDiagnosticContext(snapshot->driver, snapshot->database, snapshot->schema);
    editor.setMetadataSnapshot(snapshot);
    editor.show();
    editor.activateWindow();
    editor.setFocus();
    QTRY_VERIFY(editor.hasFocus());
    auto *controller = editor.findChild<SqlCompletionController *>();
    QVERIFY(controller);
    QSignalSpy ready(controller, &SqlCompletionController::ready);
    const QVector<QPair<QString, QString>> cases{
        {"SELECT * FROM SALES_O|", "SALES_ORDERS"},
        {"SELECT s.ORDER_I| FROM SALES_ORDERS s", "ORDER_ID"}
    };
    for (const auto &entry : cases) {
        auto sql = entry.first;
        const int pos = int(sql.indexOf('|'));
        editor.setPlainText(sql.remove('|'));
        auto cursor = editor.textCursor();
        cursor.setPosition(pos);
        editor.setTextCursor(cursor);
        ready.clear();
        QTest::keyClick(&editor, Qt::Key_F6);
        QTRY_VERIFY(!ready.isEmpty());
        const auto result = ready.last().front().value<EditorCompletionResult>();
        QVERIFY(result.explicitRequest);
        QVERIFY(std::any_of(result.items.cbegin(), result.items.cend(), [&](const auto &item) {
            return item.label == entry.second;
        }));
        QCOMPARE(editor.toPlainText(), sql);
        QTest::keyClick(&editor, Qt::Key_Escape);
    }
    ready.clear();
    QTest::keyClick(&editor, Qt::Key_F6, Qt::ControlModifier);
    QVERIFY(!ready.wait(100));
    editor.setReadOnly(true);
    QTest::keyClick(&editor, Qt::Key_F6);
    QVERIFY(!ready.wait(100));
}

void WorkbenchRegressionTest::testQuotedValueDragSelection() {
    SqlEditor editor;
    editor.resize(860, 340);
    editor.show();
    editor.activateWindow();
    editor.setFocus();
    QTRY_VERIFY(editor.hasFocus());
    const auto point = [&](int position) {
        QTextCursor cursor(editor.document());
        cursor.setPosition(position);
        return editor.cursorRect(cursor).center();
    };
    for (const QString value : {"示例公司", "ab😀xy", "12345", "foo''bar", "首列"}) {
        const auto text = QStringLiteral("INSERT INTO sales VALUES ('0','模拟','%1','后续')").arg(value);
        editor.setPlainText(text);
        const int first = int(text.indexOf(value));
        const auto start = point(first);
        const auto end = point(first + int(value.size()));
        QTest::mousePress(editor.viewport(), Qt::LeftButton, Qt::NoModifier, start);
        QMouseEvent move(QEvent::MouseMove, end, editor.viewport()->mapToGlobal(end),
                         Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(editor.viewport(), &move);
        QTest::mouseRelease(editor.viewport(), Qt::LeftButton, Qt::NoModifier, end);
        QCOMPARE(editor.textCursor().selectionStart(), first);
        QCOMPARE(editor.textCursor().selectedText(), value);
        QCOMPARE(editor.toPlainText(), text);
    }
}

void WorkbenchRegressionTest::testPostgresCompletionNavigation() {
    using namespace quesail;
    SqlEditor editor;
    auto data = std::make_shared<MetadataSnapshot>();
    data->driver = DatabaseKind::PostgreSQL;
    data->database = "app";
    data->schema = "public";
    data->searchPath = {data->schema};
    data->refreshedMs = QDateTime::currentMSecsSinceEpoch();
    data->verified = data->tablesComplete = data->columnsComplete = true;
    MetadataObject table;
    table.database = data->database;
    table.schema = data->schema;
    table.kind = "table";
    table.name = "stock";
    table.columns = {{"id", "int"}, {"qty", "int"}, {"value", "text"}};
    data->objects.push_back(table);
    editor.setDiagnosticContext(data->driver, data->database, data->schema);
    editor.setCompletionTriggerDelayMs(0);
    editor.setMetadataSnapshot(data);
    editor.resize(840, 480);
    editor.show();
    editor.activateWindow();
    editor.setFocus();
    QTRY_VERIFY(editor.hasFocus());
    auto* popup = editor.findChild<SqlCompletionPopup*>();
    QVERIFY(popup);
    editor.setPlainText("SELECT s FROM stock s");
    auto cursor = editor.textCursor();
    cursor.setPosition(8);
    editor.setTextCursor(cursor);
    QTest::keyClicks(&editor, ".");
    QTRY_VERIFY(popup->isVisible());
    QVERIFY(popup->model()->rowCount() >= 3);
    const auto step = [&](Qt::Key key, int expectedRow) {
        QTest::keyClick(&editor, key);
        QVERIFY(popup->isVisible());
        QCOMPARE(popup->currentIndex().row(), expectedRow);
        QCOMPARE(editor.textCursor().position(), 9);
        QCOMPARE(editor.toPlainText(), QString("SELECT s. FROM stock s"));
    };
    step(Qt::Key_Down, 1);
    step(Qt::Key_Down, 2);
    step(Qt::Key_Up, 1);
    step(Qt::Key_PageDown, qMin(8, popup->model()->rowCount() - 1));
    step(Qt::Key_PageUp, qMax(0, popup->currentIndex().row() - 7));
    QTest::keyClick(&editor, Qt::Key_Escape);
    QVERIFY(!popup->isVisible());
}

void WorkbenchRegressionTest::testAutomaticAliasEnter() {
    using namespace quesail;
    SqlEditor editor;
    editor.resize(840, 480);
    editor.setCompletionTriggerDelayMs(0);
    editor.show();
    editor.activateWindow();
    editor.setFocus();
    QTRY_VERIFY(editor.hasFocus());
    auto* controller = editor.findChild<SqlCompletionController*>();
    auto* popup = editor.findChild<SqlCompletionPopup*>();
    QVERIFY(controller && popup);
    QSignalSpy ready(controller, &SqlCompletionController::ready);
    auto type = [&](QString text, const char* keys) {
        const int pos = int(text.indexOf('|'));
        editor.setPlainText(text.remove('|'));
        auto cursor = editor.textCursor();
        cursor.setPosition(pos);
        editor.setTextCursor(cursor);
        ready.clear();
        QTest::keyClicks(&editor, keys);
    };
    for (auto kind : {DatabaseKind::PostgreSQL, DatabaseKind::MySQL, DatabaseKind::Dameng}) {
        editor.setDiagnosticContext(kind, "app", "public");
        for (const auto* input : {"SELECT id | FROM stock", "SELECT id FROM stock |",
                                  "SELECT id FROM stock s, stock |",
                                  "SELECT s.id FROM stock s JOIN stock | ON s.id=a.id"}) {
            type(input, "a");
            QTRY_VERIFY(!ready.isEmpty());
            const auto result = ready.last().front().value<EditorCompletionResult>();
            QVERIFY(!result.explicitRequest && result.items.isEmpty());
            QVERIFY(!popup->isVisible());
            QTest::keyClick(&editor, Qt::Key_Return);
            QCOMPARE(editor.toPlainText(), QString(input).replace("|", "a\n"));
        }
        type("SELECT id | FROM stock", "a");
        QTRY_VERIFY(!ready.isEmpty());
        ready.clear();
        editor.showCompletion();
        QTRY_VERIFY(!ready.isEmpty());
        QVERIFY(ready.last().front().value<EditorCompletionResult>().explicitRequest);
        QTRY_VERIFY(popup->isVisible());
        QTest::keyClick(&editor, Qt::Key_Escape);
        type("SELECT * FROM stock |", "wh");
        QTRY_VERIFY(popup->isVisible());
        QTest::keyClick(&editor, Qt::Key_Return);
        QCOMPARE(editor.toPlainText().trimmed(), QString("SELECT * FROM stock WHERE"));
    }
}

void WorkbenchRegressionTest::testQualifiedStarCompletion() {
    using namespace quesail;
    SqlEditor editor;
    editor.resize(840, 480);
    auto data = std::make_shared<MetadataSnapshot>();
    data->driver = DatabaseKind::Dameng;
    data->database = "app";
    data->schema = "DEMO";
    data->searchPath = {data->schema};
    data->refreshedMs = QDateTime::currentMSecsSinceEpoch();
    data->verified = data->tablesComplete = data->columnsComplete = true;
    MetadataObject table;
    table.database = data->database;
    table.schema = data->schema;
    table.kind = "table";
    table.name = "STOCK";
    table.columns = {{"ID", "INT"}, {"QTY", "INT"}};
    data->objects.push_back(table);
    editor.setDiagnosticContext(data->driver, data->database, data->schema);
    editor.setCompletionTriggerDelayMs(0);
    editor.setMetadataSnapshot(data);
    editor.show();
    editor.activateWindow();
    editor.setFocus();
    QTRY_VERIFY(editor.hasFocus());
    auto* controller = editor.findChild<SqlCompletionController*>();
    auto* popup = editor.findChild<SqlCompletionPopup*>();
    QVERIFY(controller && popup);
    QSignalSpy ready(controller, &SqlCompletionController::ready);
    const auto typeStar = [&](QString sql) {
        const int pos = int(sql.indexOf('|'));
        editor.setPlainText(sql.remove('|'));
        auto cursor = editor.textCursor();
        cursor.setPosition(pos);
        editor.setTextCursor(cursor);
        ready.clear();
        QTest::keyClicks(&editor, "*");
    };
    for (const auto* input : {"SELECT s.| FROM stock s", "SELECT TOP 5 s.| FROM stock s",
                              "SELECT UNIQUE s.| FROM stock s", "/* 示例😀 */ SELECT 1,s.|,2 FROM stock s",
                              "SELECT t.*,s.| FROM stock s JOIN stock t ON s.id=t.id"}) {
        typeStar(input);
        QTRY_VERIFY(!ready.isEmpty());
        const auto result = ready.last().front().value<EditorCompletionResult>();
        QVERIFY(!result.explicitRequest);
        QCOMPARE(result.items.size(), 1);
        const auto original = QString(input).replace('|', '*');
        QCOMPARE(editor.toPlainText(), original);
        QCOMPARE(result.items.front().begin, int(original.lastIndexOf('*')));
        QCOMPARE(result.items.front().end, int(original.lastIndexOf('*')) + 1);
        QTRY_VERIFY(popup->isVisible());
        QTest::keyClick(&editor, Qt::Key_Tab);
        QCOMPARE(editor.toPlainText(), QString(input).replace("|", "ID, s.QTY"));
        editor.undo();
        QCOMPARE(editor.toPlainText(), original);
    }
    for (const auto* input : {"SELECT s.| FROM stock s JOIN stock s ON s.id=s.id",
                              "SELECT 1 FROM stock s ORDER BY s.id, s.|",
                              "SELECT 's.|' FROM stock s"}) {
        typeStar(input);
        QTRY_VERIFY(!ready.isEmpty());
        QVERIFY(ready.last().front().value<EditorCompletionResult>().items.isEmpty());
        QVERIFY(!popup->isVisible());
    }
    for (const auto* input : {"SELECT COUNT(|) FROM stock", "SELECT s.qty | 2 FROM stock s", "SELECT | FROM stock"}) {
        typeStar(input);
        QVERIFY(!ready.wait(100));
    }
    ApplicationSettings settings;
    settings.completionPrefixOnly = true;
    settings.completionTriggerDelayMs = 0;
    editor.applyPreferences(settings);
    typeStar("SELECT s.| FROM stock s");
    QVERIFY(!ready.wait(100));
    editor.showCompletion();
    QTRY_VERIFY(!ready.isEmpty());
    QVERIFY(ready.last().front().value<EditorCompletionResult>().explicitRequest);
}

void WorkbenchRegressionTest::testCompletionPrefixTriggers() {
    SqlEditor editor;
    editor.setDiagnosticContext(quesail::DatabaseKind::MySQL, "test", "test");
    editor.show();
    editor.activateWindow();
    editor.setFocus();
    QTRY_VERIFY(editor.hasFocus());
    auto *controller = editor.findChild<SqlCompletionController *>();
    QVERIFY(controller);
    QSignalSpy ready(controller, &SqlCompletionController::ready);
    ApplicationSettings settings;
    settings.completionMinPrefix = 3;
    settings.completionTriggerDelayMs = 0;
    editor.applyPreferences(settings);
    const auto type = [&](QString text, const char *keys) {
        const int pos = int(text.indexOf('|'));
        editor.setPlainText(text.remove('|'));
        auto cursor = editor.textCursor();
        cursor.setPosition(pos);
        editor.setTextCursor(cursor);
        ready.clear();
        QTest::keyClicks(&editor, keys);
    };
    type("|ECT * FROM users", "se");
    QVERIFY(!ready.wait(120));
    QTest::keyClicks(&editor, "l");
    QTRY_VERIFY(!ready.isEmpty());
    QCOMPARE(editor.toPlainText(), QString("selECT * FROM users"));
    QTest::keyClick(&editor, Qt::Key_Backspace);
    ready.clear();
    QVERIFY(!ready.wait(120));
    type("SELECT|", " ");
    QTRY_VERIFY(!ready.isEmpty());

    settings.completionPrefixOnly = true;
    settings.completionMinPrefix = 1;
    editor.applyPreferences(settings);
    for (const auto *keys : {" ", ".", ",", "(", ":", "=>", "{", "%", "@", "$", "#"}) {
        type("SELECT|", keys);
        QVERIFY2(!ready.wait(100), keys);
    }
    type("SELECT u.| FROM users u", "n");
    QTRY_VERIFY(!ready.isEmpty());
    type("SELECT|", " ");
    editor.showCompletion();
    QTRY_VERIFY(!ready.isEmpty());
    QVERIFY(ready.last().front().value<EditorCompletionResult>().explicitRequest);
}

void WorkbenchRegressionTest::testCompletionBeforeClause() {
    using namespace quesail;
    SqlEditor editor;
    editor.resize(760, 430);
    editor.setDiagnosticContext(DatabaseKind::SQLServer, "app", "dbo");
    editor.setCompletionTriggerDelayMs(0);
    auto snapshot = std::make_shared<MetadataSnapshot>();
    snapshot->driver = DatabaseKind::SQLServer;
    snapshot->database = "app";
    snapshot->schema = "dbo";
    snapshot->searchPath = {snapshot->schema};
    snapshot->refreshedMs = QDateTime::currentMSecsSinceEpoch();
    snapshot->verified = snapshot->columnsComplete = snapshot->tablesComplete = true;
    MetadataObject table;
    table.database = snapshot->database;
    table.schema = snapshot->schema;
    table.kind = "table";
    table.name = "users";
    table.columns = {{"id", "int"}, {"name", "text"}};
    snapshot->objects.push_back(table);
    editor.setMetadataSnapshot(snapshot);
    editor.show();
    editor.activateWindow();
    editor.setFocus();
    QTRY_VERIFY(editor.hasFocus());
    auto *popup = editor.findChild<SqlCompletionPopup *>();
    QVERIFY(popup);
    const QString prefix = QStringLiteral("/* 用户😀 */ ");
    const auto field = [&] {
        const auto *model = popup->model();
        for (int row = 0; row < model->rowCount(); ++row) {
            const auto index = model->index(row, 0);
            if (index.data().toString() == "name") return index;
        }
        return QModelIndex{};
    };
    const QVector<QPair<QString, QString>> boundaries{
        {"SELECT", "FROM users; SELECT 2;"},
        {"UPDATE users SET", "WHERE id=1; SELECT 2;"},
        {"SELECT * FROM users WHERE", "IS NOT NULL; SELECT 2;"}
    };
    for (const auto &boundary : boundaries) {
        const auto &head = boundary.first;
        const auto &tail = boundary.second;
        for (const auto &typed : {QString{}, QStringLiteral("na")}) {
            editor.setPlainText(prefix + head + tail);
            auto cursor = editor.textCursor();
            cursor.setPosition(int(prefix.size() + head.size()));
            editor.setTextCursor(cursor);
            QTest::keyClick(&editor, Qt::Key_Space);
            QTest::keyClicks(&editor, typed);
            const QString before = prefix + head + " " + typed + tail;
            QCOMPARE(editor.toPlainText(), before);
            QTRY_VERIFY(popup->isVisible() && field().isValid());
            popup->setCurrentIndex(field());
            QTest::keyClick(&editor, Qt::Key_Tab);
            QCOMPARE(editor.toPlainText(), prefix + head + " name " + tail);
            QCOMPARE(editor.textCursor().position(), int(prefix.size() + head.size() + 5));
            editor.undo();
            QCOMPARE(editor.toPlainText(), before);
        }
    }
    editor.setPlainText(prefix + "SELECT COUNT FROM users");
    auto cursor = editor.textCursor();
    cursor.setPosition(int(prefix.size()) + 12);
    editor.setTextCursor(cursor);
    QTest::keyClicks(&editor, "(");
    QTRY_VERIFY(popup->isVisible() && field().isValid());
    popup->setCurrentIndex(field());
    QTest::keyClick(&editor, Qt::Key_Tab);
    QCOMPARE(editor.toPlainText(), prefix + "SELECT COUNT(name) FROM users");

    // With auto-close disabled, completion must still respect the following FROM clause without closing ')'.
    editor.setAutoCloseBracketsAndQuotesEnabled(false);
    editor.setPlainText(prefix + "SELECT COUNT FROM users");
    cursor = editor.textCursor();
    cursor.setPosition(int(prefix.size()) + 12);
    editor.setTextCursor(cursor);
    QTest::keyClicks(&editor, "(");
    QTRY_VERIFY(popup->isVisible() && field().isValid());
    popup->setCurrentIndex(field());
    QTest::keyClick(&editor, Qt::Key_Tab);
    QCOMPARE(editor.toPlainText(), prefix + "SELECT COUNT(name FROM users");
}

void WorkbenchRegressionTest::testCompletionBomOffsets() {
    SqlEditor editor;
    editor.resize(720, 420);
    editor.setDiagnosticContext(quesail::DatabaseKind::MySQL);
    editor.show();
    editor.activateWindow();
    editor.setFocus();
    QTRY_VERIFY(editor.hasFocus());
    auto *controller = editor.findChild<SqlCompletionController *>();
    auto *popup = editor.findChild<SqlCompletionPopup *>();
    QVERIFY(controller && popup);
    const QString bom(QChar(0xfeff));
    const QString tail = QStringLiteral(" 1; SELECT 2;");
    for (const auto &prefix : {bom, bom + QStringLiteral("/* 备注😀 */ ")}) {
        const auto input = prefix + "sel" + tail;
        editor.setPlainText(input);
        auto caret = editor.textCursor();
        caret.setPosition(int(prefix.size()) + 3);
        editor.setTextCursor(caret);
        controller->request(SqlCompletionController::Activation::Manual);
        QTRY_VERIFY(popup->isVisible());
        QModelIndex select;
        for (int row = 0; row < popup->model()->rowCount(); ++row) {
            const auto index = popup->model()->index(row, 0);
            if (index.data().toString() == "SELECT") select = index;
        }
        QVERIFY(select.isValid());
        popup->setCurrentIndex(select);
        QTest::keyClick(&editor, Qt::Key_Tab);
        QCOMPARE(editor.toPlainText(), prefix + "SELECT" + tail);
        QCOMPARE(editor.textCursor().position(), int(prefix.size()) + 6);
        editor.undo();
        QCOMPARE(editor.toPlainText(), input);
    }
}

void WorkbenchRegressionTest::testCompletionKeywordCase() {
    using quesail::sql::compiler::KeywordCase;
    SqlEditor editor;
    editor.setDiagnosticContext(quesail::DatabaseKind::MySQL, "test", "test");
    editor.show();
    editor.activateWindow();
    editor.setFocus();
    QTRY_VERIFY(editor.hasFocus());
    auto *popup = editor.findChild<SqlCompletionPopup *>();
    QVERIFY(popup);
    ApplicationSettings settings;
    settings.completionTriggerDelayMs = 0;
    const auto accept = [&](KeywordCase style, const char *typed, Qt::Key key, const QString &expected) {
        settings.formatting.keywordCase = style;
        editor.applyPreferences(settings);
        editor.clear();
        QTest::keyClicks(&editor, typed);
        QTRY_VERIFY(popup->isVisible() && popup->currentIndex().row() == 0);
        QTest::keyClick(&editor, key);
        QCOMPARE(editor.toPlainText(), expected);
        QCOMPARE(editor.textCursor().position(), int(expected.size()));
        QVERIFY(!popup->isVisible());
    };
    accept(KeywordCase::Upper, "sel", Qt::Key_Tab, "SELECT");
    accept(KeywordCase::Lower, "SEL", Qt::Key_Return, "select");
    accept(KeywordCase::Lower, "SELECT * FRo", Qt::Key_Tab, "SELECT * from");
    accept(KeywordCase::Preserve, "Sel", Qt::Key_Enter, "Select");
    accept(KeywordCase::Preserve, "sel", Qt::Key_Return, "select");
    accept(KeywordCase::Preserve, "SEL", Qt::Key_Tab, "SELECT");
    editor.setDiagnosticContext(quesail::DatabaseKind::Oracle, "app", "APP");
    accept(KeywordCase::Lower, "drop sequence i", Qt::Key_Tab, "drop sequence if exists");
}

void WorkbenchRegressionTest::testCompletionOverlayLifetime() {
    QWidget host;
    host.resize(850, 560);
    host.show();
    host.activateWindow();
    for (bool overlay : {false, true}) {
        SqlEditor editor(&host, overlay ? &host : nullptr);
        editor.resize(720, 400);
        editor.setDiagnosticContext(quesail::DatabaseKind::Oracle);
        editor.show();
        editor.setFocus();
        QTRY_VERIFY(editor.hasFocus());
        auto *controller = editor.findChild<SqlCompletionController *>();
        auto *popup = host.findChild<SqlCompletionPopup *>();
        QVERIFY(controller && popup);
        editor.setPlainText("sel; SELECT 2");
        auto cursor = editor.textCursor();
        cursor.setPosition(3);
        editor.setTextCursor(cursor);
        EditorCompletionResult result;
        result.items.push_back({"SELECT", "SELECT", "query", "keyword", 0, 3, 6, 0, {}});
        controller->ready(result);
        QVERIFY(popup->isVisible());
        editor.resize(720, 6);
        QTRY_VERIFY(!popup->isVisible());
        controller->ready(result);
        QVERIFY(!popup->isVisible());
        editor.resize(720, 400);
        controller->ready(result);
        QVERIFY(popup->isVisible());
        editor.setReadOnly(true);
        QVERIFY(!popup->isVisible());
        editor.setReadOnly(false);
        controller->ready(result);
        QVERIFY(popup->isVisible());
        cursor.setPosition(0);
        cursor.setPosition(3, QTextCursor::KeepAnchor);
        editor.setTextCursor(cursor);
        QVERIFY(!popup->isVisible());
        controller->ready(result);
        QVERIFY(!popup->isVisible());
        QTest::keyClick(&editor, Qt::Key_Tab);
        QCOMPARE(editor.toPlainText().trimmed(), QString("sel; SELECT 2"));
        editor.undo();
        QCOMPARE(editor.toPlainText(), QString("sel; SELECT 2"));
        editor.moveCursor(QTextCursor::Start);
        cursor = editor.textCursor();
        cursor.setPosition(3);
        editor.setTextCursor(cursor);
        controller->ready(result);
        QVERIFY(popup->isVisible());
        editor.hide();
        QVERIFY(popup->isHidden());
        editor.show();
        QVERIFY(!popup->isVisible());
    }
}

void WorkbenchRegressionTest::testCompletionPopupKeys() {
    SqlEditor editor;
    editor.resize(680, 430);
    editor.show();
    editor.activateWindow();
    editor.setFocus();
    QTRY_VERIFY(editor.hasFocus());
    auto *controller = editor.findChild<SqlCompletionController *>();
    auto *popup = editor.findChild<SqlCompletionPopup *>();
    QVERIFY(controller && popup);
    const QString prefix = QString::fromUtf8("/* 查询😀 */ ");
    const int start = int(prefix.size());
    const auto present = [&](int extra = 0) {
        editor.setPlainText(prefix + "sel");
        editor.moveCursor(QTextCursor::End);
        EditorCompletionResult result;
        result.items.push_back({"SELECT", "SELECT", "query", "keyword", start, start + 3 + extra, 6, 0, {}});
        controller->ready(result);
        return popup->isVisible();
    };
    for (const auto key : {Qt::Key_Tab, Qt::Key_Return, Qt::Key_Enter}) {
        QVERIFY(present());
        QTest::keyClick(&editor, key);
        QCOMPARE(editor.toPlainText(), prefix + "SELECT");
        QCOMPARE(editor.textCursor().position(), start + 6);
        QVERIFY(!popup->isVisible());
    }
    QVERIFY(present());
    QTest::keyClick(&editor, Qt::Key_Space);
    QCOMPARE(editor.toPlainText(), prefix + "sel ");
    QVERIFY(present());
    QTest::keyClick(&editor, Qt::Key_Escape);
    QVERIFY(!popup->isVisible());
    QCOMPARE(editor.toPlainText(), prefix + "sel");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto path = dir.filePath("settings.json");
    QFile config(path);
    QVERIFY(config.open(QIODevice::WriteOnly));
    config.write(R"({"version":1,"completionAcceptOnEnter":false})");
    config.close();
    const auto settings = loadApplicationSettings(path);
    QVERIFY(!settings.completionAcceptOnEnter);
    const auto store = dir.filePath("preferences.sqlite");
    saveApplicationSettings(store, settings);
    editor.applyPreferences(loadApplicationSettings(store));
    for (const auto key : {Qt::Key_Return, Qt::Key_Enter}) {
        QVERIFY(present());
        QTest::keyClick(&editor, key);
        QCOMPARE(editor.toPlainText(), prefix + "sel\n");
        QVERIFY(!popup->isVisible());
    }
    QVERIFY(present());
    QTest::keyClick(&editor, Qt::Key_Tab);
    QCOMPARE(editor.toPlainText(), prefix + "SELECT");

    editor.applyPreferences(ApplicationSettings{});
    QVERIFY(present());
    QTest::keyClick(&editor, Qt::Key_Return);
    QCOMPARE(editor.toPlainText(), prefix + "SELECT");

    // A model refresh may temporarily leave no current row. Neither that
    // nor an unusable replacement should consume an ordinary editing key.
    QVERIFY(present());
    popup->setCurrentIndex({});
    QTest::keyClick(&editor, Qt::Key_Tab);
    QCOMPARE(editor.toPlainText(), prefix + "sel    ");
    QVERIFY(present(1));
    QTest::keyClick(&editor, Qt::Key_Return);
    QCOMPARE(editor.toPlainText(), prefix + "sel\n");
    QVERIFY(!popup->isVisible());
    QVERIFY(present());
    popup->setCurrentIndex(popup->model()->index(0, 1));
    QTest::keyClick(&editor, Qt::Key_Tab);
    QCOMPARE(editor.toPlainText(), prefix + "SELECT");
}

void WorkbenchRegressionTest::testSnippetCompletionTabStops() {
    using namespace quesail;
    auto data = std::make_shared<MetadataSnapshot>();
    data->driver = DatabaseKind::MySQL;
    data->database = data->schema = "app";
    data->searchPath = {data->schema};
    data->refreshedMs = QDateTime::currentMSecsSinceEpoch();
    data->verified = data->columnsComplete = data->tablesComplete = true;
    MetadataObject table;
    table.kind = "table";
    table.name = "parcel_archive";
    table.database = table.schema = data->database;
    table.columns = {{"weight", "int"}};
    data->objects.push_back(table);
    SqlEditor editor;
    editor.setDiagnosticContext(data->driver, data->database, data->schema);
    editor.setCompletionTriggerDelayMs(0);
    editor.setMetadataSnapshot(data);
    editor.resize(840, 480);
    editor.show();
    editor.activateWindow();
    editor.setFocus();
    QTRY_VERIFY(editor.hasFocus());
    auto *popup = editor.findChild<SqlCompletionPopup *>();
    QVERIFY(popup);
    for (const auto key : {Qt::Key_Tab, Qt::Key_Return}) {
        editor.setPlainText("SELECT 1;\n");
        editor.moveCursor(QTextCursor::End);
        QVERIFY(editor.insertSnippetWithPlaceholders(
            "/* 货物 😀 */\r\nSELECT * FROM ${1:table} p\r\nWHERE p.${2:field} = ${3};$0"));
        QCOMPARE(editor.textCursor().selectedText(), QString("table"));
        QTest::keyClicks(&editor, "parcel_ar");
        QTRY_VERIFY(popup->isVisible());
        QTRY_COMPARE(popup->currentIndex().data().toString(), QString("parcel_archive"));
        QTest::keyClick(&editor, key);
        QCOMPARE(editor.toPlainText(), QString("SELECT 1;\n/* 货物 😀 */\nSELECT * FROM parcel_archive p\nWHERE p.field = ;"));
        QTest::keyClick(&editor, Qt::Key_Tab);
        QCOMPARE(editor.textCursor().selectedText(), QString("field"));
        QTest::keyClick(&editor, Qt::Key_Tab);
        QCOMPARE(editor.textCursor().position(), int(editor.toPlainText().lastIndexOf(';')));
        QTest::keyClick(&editor, Qt::Key_Tab);
        QCOMPARE(editor.textCursor().position(), int(editor.toPlainText().size()));
        QVERIFY(!editor.advanceSnippetTabStop());
    }
    const QString raw = "SELECT ${1:col} FROM ${2:src}";
    editor.setPlainText("SELECT 1;\n");
    editor.moveCursor(QTextCursor::End);
    QVERIFY(editor.insertSnippetWithPlaceholders(raw));
    editor.undo();
    QVERIFY(!editor.advanceSnippetTabStop());
    QVERIFY(editor.insertSnippetWithPlaceholders(raw));
    editor.setPlainText("SELECT 42;");
    QVERIFY(!editor.advanceSnippetTabStop());
    editor.setPlainText({});
    QVERIFY(editor.insertSnippetWithPlaceholders("${1:src}$0"));
    editor.insertPlainText("parcel_archive");
    QVERIFY(editor.advanceSnippetTabStop());
    QCOMPARE(editor.textCursor().position(), int(editor.toPlainText().size()));
}

void WorkbenchRegressionTest::testScopedCompletionComments() {
    using namespace quesail;
    for (auto kind : {DatabaseKind::Iris, DatabaseKind::Cache, DatabaseKind::PostgreSQL}) {
        auto snapshot = std::make_shared<MetadataSnapshot>();
        snapshot->driver = kind;
        snapshot->database = "shop";
        snapshot->schema = "public";
        snapshot->caseSensitive = kind == DatabaseKind::PostgreSQL;
        snapshot->searchPath = {snapshot->schema};
        snapshot->refreshedMs = QDateTime::currentMSecsSinceEpoch();
        snapshot->verified = snapshot->columnsComplete = snapshot->tablesComplete = true;
        MetadataObject table;
        table.database = snapshot->database;
        table.schema = snapshot->schema;
        table.kind = "table";
        table.name = "orders";
        table.columns = {{"order_code", "varchar(64)"}};
        table.columns.first().comments = "订单编码";
        snapshot->objects.push_back(table);
        table.name = "shipments";
        table.columns.first().name = "tracking";
        table.columns.first().comments = "物流单号";
        snapshot->objects.push_back(table);

        SqlEditor editor;
        editor.setDiagnosticContext(kind, snapshot->database, snapshot->schema);
        editor.setMetadataSnapshot(snapshot);
        editor.resize(840, 480);
        editor.show();
        editor.activateWindow();
        editor.setFocus();
        QTRY_VERIFY(editor.hasFocus());
        auto *popup = editor.findChild<SqlCompletionPopup *>();
        QVERIFY(popup);
        QStringList queries{
            "SELECT * FROM orders o WHERE o.|",
            "SELECT o.| FROM orders o JOIN shipments s ON ",
            "SELECT * FROM shipments o WHERE EXISTS (SELECT o.| FROM orders o WHERE ",
            "SELECT * FROM shipments o; SELECT o.| FROM orders o",
            "SELECT o.| FROM orders o UNION ALL SELECT tracking FROM shipments o"};
        if (isInterSystems(kind))
            queries << "SELECT %NOLOCK * FROM orders o WHERE o.order_code [ 'x' AND o.|";
        for (auto sql : queries) {
            const int point = int(sql.indexOf('|'));
            editor.setPlainText(sql.remove(point, 1));
            auto cursor = editor.textCursor();
            cursor.setPosition(point);
            editor.setTextCursor(cursor);
            editor.showCompletion();
            QTRY_VERIFY(popup->isVisible());
            bool found = false;
            for (int row = 0; row < popup->model()->rowCount(); ++row) {
                const auto index = popup->model()->index(row, 0);
                const auto name = index.data().toString();
                QVERIFY2(name != "tracking", qPrintable(sql));
                if (name != "order_code") continue;
                found = true;
                QCOMPARE(index.data(CompletionCommentRole).toString(), QString("订单编码"));
                QVERIFY(index.data(Qt::ToolTipRole).toString().contains("订单编码"));
                QVERIFY(index.sibling(row, 1).data().toString().contains("订单编码"));
            }
            QVERIFY2(found, qPrintable(sql));
            QTest::keyClick(&editor, Qt::Key_Escape);
        }
    }
}

void WorkbenchRegressionTest::testSnippetReplacementBoundaries() {
    QString sql;
    int caret = 0;
    SqlCompletionController controller([&] { return std::make_pair(sql, caret); });
    controller.setContext(quesail::DatabaseKind::MySQL, "app", "app", false);
    controller.setSnippets({{"active_filter", "filter"}, {"active filter", "multiword"}});
    QSignalSpy ready(&controller, &SqlCompletionController::ready);
    const QString from = QStringLiteral("/* 条件😀 */ SELECT * FROM items ");
    const QString inserted = from + "{{snippet: active_filter}}";
    const QVector<QPair<QString, QString>> cases{
        {"ac| WHERE k=1; SELECT 2", " WHERE k=1; SELECT 2"},
        {"ac|; SELECT 2", "; SELECT 2"},
        {"ac|} LIMIT 1", " LIMIT 1"},
        {"ac|tive filter}} LIMIT 1", " LIMIT 1"},
        {"ac|tive filter LIMIT 1", " LIMIT 1"},
        {"ac|tive filterMore", " filterMore"},
        {"ac|tive_filter LIMIT 1", " LIMIT 1"},
        {"ac| {{snippet: active_filter}}", " {{snippet: active_filter}}"},
        {"ac| /* }} */", " /* }} */"},
        {"ac|,id FROM t", ",id FROM t"},
        {"ac|\n}}", "\n}}"}
    };
    for (const auto &entry : cases) {
        sql = from + "{{snippet: " + entry.first;
        caret = int(sql.indexOf('|'));
        sql.remove(caret, 1);
        ready.clear();
        controller.request(SqlCompletionController::Activation::Manual);
        QTRY_VERIFY(!ready.isEmpty());
        const auto result = qvariant_cast<EditorCompletionResult>(ready.first().first());
        QCOMPARE(result.items.size(), 2);
        const auto &item = result.items.first();
        QCOMPARE(item.cursor, int(item.insertText.size()));
        QCOMPARE(sql.replace(item.begin, item.end - item.begin, item.insertText), inserted + entry.second);
    }
    // Inserting the start of a reference in front of an existing clause
    // must keep that clause. A caret move alone supplies no such evidence.
    sql = from + "{{snippet: acWHERE id = 1";
    caret = int(sql.indexOf("WHERE"));
    controller.noteEdit(caret - 2, 0, 2);
    ready.clear();
    controller.request(SqlCompletionController::Activation::Manual);
    QTRY_VERIFY(!ready.isEmpty());
    const auto typed = qvariant_cast<EditorCompletionResult>(ready.first().first());
    QCOMPARE(typed.items.size(), 2);
    const auto &chosen = typed.items.first();
    QCOMPARE(chosen.cursor, int(chosen.insertText.size() - 1));
    QCOMPARE(sql.replace(chosen.begin, chosen.end - chosen.begin, chosen.insertText), inserted + " WHERE id = 1");

    controller.setSnippets({{QStringLiteral("café-test 🐬"), "normalized"}});
    for (auto tail : {QStringLiteral("-test 🐬}}; SELECT 2"), QStringLiteral("-test 🐬; SELECT 2")}) {
        sql = from + QStringLiteral("{{snippet: cafe\u0301");
        caret = int(sql.size());
        sql += tail;
        ready.clear();
        controller.request(SqlCompletionController::Activation::Manual);
        QTRY_VERIFY(!ready.isEmpty());
        const auto result = qvariant_cast<EditorCompletionResult>(ready.first().first());
        QCOMPARE(result.items.size(), 1);
        const auto &item = result.items.first();
        QCOMPARE(sql.replace(item.begin, item.end - item.begin, item.insertText),
                 from + QStringLiteral("{{snippet: café-test 🐬}}; SELECT 2"));
    }
    controller.setSnippets({{"active_filter", "filter"}});
    for (QString start : {"SELECT '", "SELECT /* ", "SELECT -- ", "SELECT `"}) {
        sql = start + "{{snippet: ac";
        caret = int(sql.size());
        ready.clear();
        controller.request(SqlCompletionController::Activation::Manual);
        QTRY_VERIFY(!ready.isEmpty());
        QVERIFY(qvariant_cast<EditorCompletionResult>(ready.first().first()).items.isEmpty());
    }
}

void WorkbenchRegressionTest::testQualifiedCatalogCompletion() {
    using namespace quesail;
    for (const auto kind : {DatabaseKind::MySQL, DatabaseKind::PostgreSQL, DatabaseKind::Dameng,
                            DatabaseKind::OceanBaseOracle, DatabaseKind::SQLServer}) {
        const bool mysql = kind == DatabaseKind::MySQL;
        const bool pg = kind == DatabaseKind::PostgreSQL;
        auto current = std::make_shared<MetadataSnapshot>();
        current->driver = kind;
        current->database = "app";
        current->schema = mysql ? "app" : pg ? "main" : "MAIN";
        current->searchPath = {current->schema};
        current->caseSensitive = !mysql;
        current->refreshedMs = QDateTime::currentMSecsSinceEpoch();
        current->verified = current->columnsComplete = current->tablesComplete = true;
        MetadataObject table;
        table.kind = "table";
        table.database = current->database;
        table.schema = current->schema;
        table.name = pg ? "orders" : "ORDERS";
        table.columns = {{"local_only", "int"}};
        current->objects.push_back(table);

        QVector<MetadataSnapshotPtr> peers;
        if (kind == DatabaseKind::SQLServer) {
            table.name = QStringLiteral("历史订单记录");
            table.columns = {{QStringLiteral("金额"), "int"}};
            current->objects.push_back(table);
        } else {
            table.schema = pg ? "stage" : "STAGE";
            table.columns = {{"MixedCase", "varchar(20)"}, {"UPPER_COL", "int"}};
            if (mysql) {
                auto remote = std::make_shared<MetadataSnapshot>(*current);
                remote->database = remote->schema = table.database = table.schema;
                remote->searchPath = {remote->database};
                remote->objects = {table};
                peers.push_back(remote);
            } else {
                current->objects.push_back(table);
            }
        }
        QString sql;
        int caret = 0;
        SqlCompletionController controller([&] { return std::make_pair(sql, caret); });
        controller.setContext(kind, current->database, current->schema, false);
        controller.setMetadataSnapshot(current, peers);
        QSignalSpy ready(&controller, &SqlCompletionController::ready);
        const auto request = [&](QString marked) {
            caret = int(marked.indexOf('|'));
            sql = marked.remove(caret, 1);
            ready.clear();
            controller.request(SqlCompletionController::Activation::Manual);
            QTRY_VERIFY(!ready.isEmpty());
        };
        const auto apply = [&](const QString &label) {
            if (ready.isEmpty()) return QString{};
            const auto result = qvariant_cast<EditorCompletionResult>(ready.first().first());
            for (const auto &item : result.items)
                if (item.label == label)
                    return QString(sql).replace(item.begin, item.end - item.begin, item.insertText);
            return QString{};
        };
        if (kind == DatabaseKind::SQLServer) {
            request("SELECT * FROM 订单|");
            QCOMPARE(apply(table.name), QStringLiteral("SELECT * FROM 历史订单记录"));
            request("SELECT 金| FROM 历史订单记录");
            QCOMPARE(apply("金额"), QStringLiteral("SELECT 金额 FROM 历史订单记录"));
            continue;
        }
        request("SELECT * FROM sta|");
        QCOMPARE(apply(table.schema), pg ? QStringLiteral("SELECT * FROM stage.")
                                         : QStringLiteral("SELECT * FROM STAGE."));
        request("/* 😀 */ SELECT * FROM stage.ord|rs");
        QCOMPARE(apply(table.name), QStringLiteral("/* 😀 */ SELECT * FROM stage.") + table.name);
        request("SELECT o.| FROM stage.orders o");
        QVERIFY(apply("local_only").isEmpty());
        QCOMPARE(apply("MixedCase"), mysql ? QStringLiteral("SELECT o.MixedCase FROM stage.orders o")
                                           : QStringLiteral("SELECT o.\"MixedCase\" FROM stage.orders o"));
        if (mysql) QCOMPARE(apply("UPPER_COL"), QStringLiteral("SELECT o.UPPER_COL FROM stage.orders o"));
    }
}

void WorkbenchRegressionTest::testDesktopCatalogCompletion() {
    using namespace quesail;
    for (auto kind : {DatabaseKind::Oracle, DatabaseKind::Dameng, DatabaseKind::OceanBaseOracle}) {
        auto snapshot = std::make_shared<MetadataSnapshot>();
        snapshot->driver = kind;
        snapshot->database = "app";
        snapshot->schema = "APP";
        snapshot->searchPath = {snapshot->schema};
        snapshot->refreshedMs = QDateTime::currentMSecsSinceEpoch();
        snapshot->verified = snapshot->columnsComplete = snapshot->tablesComplete = true;
        MetadataObject sequence;
        sequence.database = snapshot->database;
        sequence.schema = snapshot->schema;
        sequence.kind = "sequence";
        sequence.name = "ENTRY_SEQ";
        sequence.comments = QStringLiteral("业务流水号");
        snapshot->objects.push_back(sequence);
        auto sql = QStringLiteral("/* 流水😀 */ SELECT entry_seq.nextval FROM dual");
        const int begin = int(sql.indexOf("nextval"));
        int caret = begin + 2;
        SqlCompletionController controller([&] { return std::make_pair(sql, caret); });
        controller.setAutoTriggerDelayMs(0);
        controller.setContext(kind, snapshot->database, snapshot->schema, false);
        controller.setMetadataSnapshot(snapshot, {});
        QSignalSpy ready(&controller, &SqlCompletionController::ready);
        controller.request(SqlCompletionController::Activation::Manual);
        QTRY_VERIFY(!ready.isEmpty());
        const auto result = qvariant_cast<EditorCompletionResult>(ready.first().first());
        const auto member = std::find_if(result.items.cbegin(), result.items.cend(), [](const auto &item) {
            return item.kind == "sequence" && item.label == "NEXTVAL";
        });
        QVERIFY(member != result.items.cend());
        QCOMPARE(member->comment, sequence.comments);
        QCOMPARE(member->begin, begin);
        QCOMPARE(member->end, begin + 7);
        QCOMPARE(member->insertText, QStringLiteral("NEXTVAL"));

        using Trigger = SqlCompletionController::Activation;
        const auto checkSequence = [&](Trigger trigger, const QString &label, bool expected) {
            ready.clear();
            controller.request(trigger);
            QTRY_VERIFY(!ready.isEmpty());
            const auto reply = qvariant_cast<EditorCompletionResult>(ready.first().first());
            QCOMPARE(reply.explicitRequest, trigger == Trigger::Manual);
            QCOMPARE(std::any_of(reply.items.cbegin(), reply.items.cend(), [&](const auto &item) {
                return item.kind == "sequence" && item.label == label;
            }), expected);
        };
        controller.setSuggestSequenceNames(false);
        checkSequence(Trigger::Automatic, "NEXTVAL", true);
        sql = QStringLiteral("SELECT ent FROM dual");
        caret = int(sql.indexOf(" FROM"));
        checkSequence(Trigger::Automatic, "ENTRY_SEQ", false);
        checkSequence(Trigger::Manual, "ENTRY_SEQ", true);
        controller.setSuggestSequenceNames(true);
        checkSequence(Trigger::Automatic, "ENTRY_SEQ", true);
    }
    for (auto kind : {DatabaseKind::Trino, DatabaseKind::StarRocks, DatabaseKind::Doris}) {
        auto current = std::make_shared<MetadataSnapshot>();
        current->driver = kind;
        current->database = "sales.shared";
        current->schema = "shared";
        current->searchPath = {current->schema};
        current->refreshedMs = QDateTime::currentMSecsSinceEpoch();
        current->verified = current->columnsComplete = current->tablesComplete = true;
        MetadataObject table;
        table.kind = "table";
        table.database = current->database;
        table.schema = current->schema;
        table.name = "sales_users";
        current->objects.push_back(table);
        auto archive = std::make_shared<MetadataSnapshot>(*current);
        archive->database = kind == DatabaseKind::Trino ? "archive" : "archive.shared";
        archive->objects.clear();
        const QString quote = kind == DatabaseKind::Trino ? "\"" : "`";
        const QString embedded = "with" + quote + "quote";
        table.database = archive->database;
        for (const auto &name : QStringList{"archived_users", "order", "arch-2026", embedded}) {
            table.name = name;
            archive->objects.push_back(table);
        }
        MetadataObject catalog;
        catalog.kind = "database";
        catalog.name = catalog.database = "unloaded";
        current->objects.push_back(catalog);
        auto invalid = std::make_shared<MetadataSnapshot>(*archive);
        invalid->invalidated = true;
        invalid->objects.first().name = "obsolete";

        QString sql;
        int caret = 0;
        SqlCompletionController controller([&] { return std::make_pair(sql, caret); });
        controller.setContext(kind, current->database, current->schema, false);
        controller.setMetadataSnapshot(current, {invalid, archive});
        QSignalSpy ready(&controller, &SqlCompletionController::ready);
        const auto request = [&](QString input) {
            caret = int(input.indexOf('|'));
            sql = input.remove(caret, 1);
            ready.clear();
            controller.request(SqlCompletionController::Activation::Manual);
        };
        const auto apply = [&](const QString &label) {
            const auto result = qvariant_cast<EditorCompletionResult>(ready.first().first());
            for (const auto &item : result.items)
                if (item.label == label)
                    return QString(sql).replace(item.begin, item.end - item.begin, item.insertText);
            return QString{};
        };
        const QString from = QStringLiteral("/* 😀 */ SELECT * FROM archive.");
        const auto path = from + "shared.";
        request(from + "sh|ared");
        QTRY_VERIFY(!ready.isEmpty());
        QCOMPARE(apply("shared"), from + "shared");
        request(path + "ar|chived_users WHERE 1=1");
        QTRY_VERIFY(!ready.isEmpty());
        QCOMPARE(apply("archived_users"), path + "archived_users WHERE 1=1");
        QCOMPARE(apply("arch-2026"), path + quote + "arch-2026" + quote + " WHERE 1=1");
        request(path + "|");
        QTRY_VERIFY(!ready.isEmpty());
        QVERIFY(apply("sales_users").isEmpty());
        QVERIFY(apply("obsolete").isEmpty());
        QCOMPARE(apply("order"), path + quote + "order" + quote);
        QCOMPARE(apply(embedded), path + quote + "with" + quote + quote + "quote" + quote);
        request(path + quote + "ar|chived_users" + quote);
        QTRY_VERIFY(!ready.isEmpty());
        QCOMPARE(apply("archived_users"), path + quote + "archived_users" + quote);
        request(path + quote + "ar|");
        QTRY_VERIFY(!ready.isEmpty());
        QCOMPARE(apply("archived_users"), path + quote + "archived_users" + quote);
        request("SELECT * FROM unloaded.|");
        QTRY_VERIFY(!ready.isEmpty());
        QVERIFY(apply("shared").isEmpty());
        request(path + "/* 备注 */ ar|");
        QTRY_VERIFY(!ready.isEmpty());
        QCOMPARE(apply("archived_users"), path + "/* 备注 */ archived_users");
        request("SELECT * FROM missing.shared.|");
        QTRY_VERIFY(!ready.isEmpty());
        QVERIFY(apply("sales_users").isEmpty() && apply("archived_users").isEmpty());
        request(path + "bi|");
        QTRY_VERIFY(!ready.isEmpty());
        QVERIFY(apply("BITMAP_UNION").isEmpty());
    }
}

void WorkbenchRegressionTest::testSqlServerRoutineCompletion() {
    using namespace quesail;
    auto local = std::make_shared<MetadataSnapshot>();
    local->driver = DatabaseKind::SQLServer;
    local->profileId = "offline";
    local->identity = "reporting";
    local->database = "app";
    local->schema = "dbo";
    local->searchPath = {local->schema};
    local->refreshedMs = QDateTime::currentMSecsSinceEpoch();
    local->verified = local->tablesComplete = local->columnsComplete = true;
    auto archive = std::make_shared<MetadataSnapshot>(*local);
    archive->database = "archive";
    MetadataObject proc;
    proc.database = archive->database;
    proc.schema = "billing";
    proc.name = "archive_save_tax";
    proc.kind = "procedure";
    proc.comments = QStringLiteral("保存税额");
    archive->objects.push_back(proc);
    auto other = std::make_shared<MetadataSnapshot>(*archive);
    other->identity = "another-server";
    other->objects[0].name = "archive_secret_tax";
    QString text = QStringLiteral("/* 归档😀 */ EXEC @rc = [archive]..[ast] @amount = 2");
    const int caret = int(text.indexOf("] @amount"));
    SqlCompletionController controller([&] { return std::make_pair(text, caret); });
    controller.setContext(DatabaseKind::SQLServer, "app", "dbo", false);
    controller.setMetadataSnapshot(local, {other, archive});
    QSignalSpy ready(&controller, &SqlCompletionController::ready);
    controller.request(SqlCompletionController::Activation::Manual);
    QTRY_VERIFY(!ready.isEmpty());
    const auto result = qvariant_cast<EditorCompletionResult>(ready.first().first());
    const auto item = std::find_if(result.items.cbegin(), result.items.cend(), [](const auto &entry) {
        return entry.kind == "procedure" && entry.label == "billing.archive_save_tax";
    });
    QVERIFY(item != result.items.cend());
    QVERIFY(std::none_of(result.items.cbegin(), result.items.cend(), [](const auto &entry) {
        return entry.label.contains("secret");
    }));
    QCOMPARE(item->comment, proc.comments);
    QCOMPARE(item->cursor, int(item->insertText.size()));
    QCOMPARE(text.mid(item->begin, item->end - item->begin), QStringLiteral(".[ast]"));
    text.replace(item->begin, item->end - item->begin, item->insertText);
    QCOMPARE(text, QStringLiteral("/* 归档😀 */ EXEC @rc = [archive].[billing].[archive_save_tax] @amount = 2"));
}

void WorkbenchRegressionTest::testSqlServerDatabaseDiagnostics() {
    using namespace quesail;
    const auto database = [](const QString &name, const QString &field) {
        auto data = std::make_shared<MetadataSnapshot>();
        data->driver = DatabaseKind::SQLServer;
        data->profileId = "report";
        data->identity = "same-server";
        data->database = name;
        data->schema = "dbo";
        data->searchPath = {"dbo"};
        data->refreshedMs = QDateTime::currentMSecsSinceEpoch();
        data->verified = data->tablesComplete = data->columnsComplete = true;
        MetadataObject table;
        table.kind = "table";
        table.database = name;
        table.schema = "dbo";
        table.name = "stock";
        table.columns = {{field, "int", {}, 1}};
        data->objects.push_back(table);
        return data;
    };
    const auto local = database("app", "qty");
    const auto remote = database("archive", "old_qty");
    const auto unrelated = database("archive", "qty");
    unrelated->identity = "another-server";
    SqlEditor editor;
    editor.setDiagnosticContext(DatabaseKind::SQLServer, "app", "dbo");
    const QString sql = QStringLiteral("/* 订单😀 */ USE [archive]; SELECT qty FROM dbo.stock;");
    editor.setPlainText(sql);
    editor.setMetadataSnapshot(local, {unrelated, remote});
    QTRY_COMPARE(editor.diagnostics().size(), 1);
    const auto mark = editor.diagnostics().front();
    QVERIFY(mark.metadata);
    QCOMPARE(sql.mid(mark.begin, mark.end - mark.begin), QString("qty"));
    editor.setMetadataSnapshot(local, {unrelated});
    QTRY_VERIFY(editor.diagnostics().isEmpty());
    const auto cancel = std::make_shared<std::atomic_bool>(false);
    for (const auto &query : {"USE archive\nGO\nSELECT qty FROM dbo.stock;", "SELECT qty FROM archive.dbo.stock;",
                              "USE archive; SELECT old_qty FROM app.dbo.stock;"}) {
        const auto checked = checkEditorSql(query, DatabaseKind::SQLServer, "app", "dbo", cancel, local,
                                            false, {}, {remote});
        QCOMPARE(checked.diagnostics.size(), 1);
        QVERIFY(checked.diagnostics.front().metadata);
    }
    const auto valid = checkEditorSql("USE archive; SELECT old_qty FROM dbo.stock;", DatabaseKind::SQLServer,
                                      "app", "dbo", cancel, local, false, {}, {remote});
    QVERIFY(valid.diagnostics.isEmpty());
}

void WorkbenchRegressionTest::testDialectQueryCatalogDiagnostics() {
    using namespace quesail;
    const auto cancel = std::make_shared<std::atomic_bool>(false);
    const auto snapshot = [](DatabaseKind driver) {
        auto data = std::make_shared<MetadataSnapshot>();
        data->driver = driver;
        data->database = "app";
        data->schema = driver == DatabaseKind::Dameng ? "DEMO" : "main";
        data->searchPath = {data->schema};
        data->caseSensitive = driver != DatabaseKind::DuckDb;
        data->refreshedMs = QDateTime::currentMSecsSinceEpoch();
        data->verified = data->tablesComplete = data->columnsComplete = true;
        MetadataObject table;
        table.kind = "table";
        table.database = data->database;
        table.schema = data->schema;
        table.name = driver == DatabaseKind::Dameng ? "STOCK" : "stock";
        table.columns = {{driver == DatabaseKind::Dameng ? "QTY" : "qty", "int", {}, 1}};
        data->objects.push_back(table);
        return data;
    };
    const auto marked = [&](DatabaseKind driver, const QString& sql) {
        const auto data = snapshot(driver);
        const auto checked = checkEditorSql(sql, driver, data->database, data->schema, cancel, data);
        QStringList names;
        for (const auto& d : checked.diagnostics)
            if (d.metadata) names << sql.mid(d.begin, d.end - d.begin);
        return names;
    };
    constexpr auto duck = DatabaseKind::DuckDb;
    QCOMPARE(marked(duck, "/* 订单😀 */ FROM s:stock SELECT s.bad"), QStringList{"s.bad"});
    QCOMPARE(marked(duck, "FROM stock WHERE missing = 1"), QStringList{"missing"});
    QCOMPARE(marked(duck, "FROM stock SELECT qty; SELECT bad FROM stock"), QStringList{"bad"});
    QCOMPARE(marked(duck, "FROM missing"), QStringList{"missing"});
    QVERIFY(marked(duck, "FROM s:stock SELECT total:s.qty ORDER BY total").isEmpty());
    QVERIFY(marked(duck, "FROM stock WHERE; SELECT bad FROM stock").isEmpty());
    constexpr auto pg = DatabaseKind::PostgreSQL;
    QCOMPARE(marked(pg, "/* A */ TABLE missing; SELECT bad FROM stock"), (QStringList{"missing", "bad"}));
    QCOMPARE(marked(pg, "VALUES (1); SELECT bad FROM stock"), QStringList{"bad"});
    QVERIFY(marked(pg, "FROM stock SELECT qty; SELECT bad FROM stock").isEmpty());
    constexpr auto dm = DatabaseKind::Dameng;
    QCOMPARE(marked(dm, "SELECT TOP 5 bad FROM stock"), QStringList{"bad"});
    QCOMPARE(marked(dm, "SELECT s.qty FROM demo.stock s JOIN demo.stock t ON s.qty=t.缺失"), QStringList{"t.缺失"});
    QCOMPARE(marked(dm, "UPDATE stock SET bad = 1 WHERE qty=1"), QStringList{"bad"});
    QVERIFY(marked(dm, "SELECT s.qty FROM demo.stock s").isEmpty());
}

void WorkbenchRegressionTest::testEditorSyntaxLocations() {
    const auto cancel = std::make_shared<std::atomic_bool>(false);
    const QString sql = QStringLiteral("SELECT '快递😀' WHERE 1 = AND 2 = 3;\r\nSELECT 1 WHERE 2 =   \n");
    const auto checked = checkEditorSql(sql, quesail::DatabaseKind::PostgreSQL, {}, {}, cancel);
    QCOMPARE(checked.diagnostics.size(), 2);
    const auto first = checked.diagnostics.front();
    QCOMPARE(first.begin, int(sql.indexOf("AND")));
    QCOMPARE(first.end, first.begin + 3);
    QVERIFY(first.message.contains("AND") && first.message.contains("表达式"));
    const auto last = checked.diagnostics.back();
    QCOMPARE(last.begin, int(sql.lastIndexOf('=')));
    QCOMPARE(last.end, last.begin + 1);
    const QString unknown = QStringLiteral("SELECT \"未知.别名\".id FROM jobs j");
    const auto result = checkEditorSql(unknown, quesail::DatabaseKind::PostgreSQL, {}, {}, cancel);
    QCOMPARE(result.diagnostics.size(), 1);
    const auto mark = result.diagnostics.front();
    QCOMPARE(unknown.mid(mark.begin, mark.end - mark.begin), QStringLiteral("\"未知.别名\""));
    QVERIFY(mark.error && mark.message.contains("作用域"));
}

void WorkbenchRegressionTest::testPostgresDateCastAndCteCompletion() {
    // PostgreSQL DATE_TRUNC + ::DATE / ::pg_catalog.date and CTE completion.
    const auto compiled = quesail::sql::compiler::compile(
        quesail::sql::compiler::Dialect::PostgreSQL,
        "SELECT DATE_TRUNC('year', CURRENT_DATE)::DATE, CURRENT_DATE::pg_catalog.date;");
    QVERIFY(compiled);
    QVERIFY(compiled->syntaxValid);

    const std::string cteSql = "WITH active_users AS (SELECT 1 AS id) SELECT * FROM act";
    const auto completed = quesail::sql::compiler::completeSql(
        quesail::sql::compiler::Dialect::PostgreSQL, cteSql, cteSql.size());
    const bool hasCte = std::any_of(completed.items.cbegin(), completed.items.cend(), [](const auto &item) {
        return item.label == "active_users";
    });
    QVERIFY(hasCte);
}

void WorkbenchRegressionTest::testSqlBlockPairs() {
    SqlEditor editor;
    editor.setDiagnosticContext(quesail::DatabaseKind::MySQL);
    const auto sql = QChar(0xfeff) + QStringLiteral("/* 示例😀 */ BEGIN\n IF active THEN\n SELECT 'END IF';\n END IF;\nEND;");
    editor.setPlainText(sql);
    const auto moveTo = [&](int at) {
        QTextCursor cursor(editor.document());
        cursor.setPosition(at);
        editor.setTextCursor(cursor);
    };
    const auto highlighted = [&] {
        QStringList result;
        for (const auto &mark : editor.extraSelections())
            if (mark.format.background().color() == QColor("#d6eaff"))
                result.push_back(mark.cursor.selectedText());
        return result;
    };
    moveTo(int(sql.indexOf("IF active")) + 1);
    QTRY_COMPARE(highlighted(), QStringList({"IF", "END IF"}));
    moveTo(int(sql.indexOf("'END IF'")) + 2);
    QTRY_VERIFY(highlighted().isEmpty());
    moveTo(int(sql.lastIndexOf("END;")) + 1);
    QTRY_COMPARE(highlighted(), QStringList({"BEGIN", "END"}));
}

void WorkbenchRegressionTest::testSqlServerTokenSelection() {
    using namespace quesail;
    const auto select = [](DatabaseKind kind, QString sql) {
        const int offset = int(sql.indexOf('|'));
        sql.remove(offset, 1);
        SqlEditor editor;
        editor.setDiagnosticContext(kind);
        editor.resize(780, 180);
        editor.setPlainText(sql);
        editor.show();
        QCoreApplication::processEvents();
        QTextCursor target(editor.document());
        target.setPosition(offset);
        const auto point = editor.cursorRect(target).center() + QPoint(1, 0);
        QTest::mouseDClick(editor.viewport(), Qt::LeftButton, Qt::NoModifier, point);
        return editor.textCursor().selectedText();
    };
    const auto tsql = DatabaseKind::SQLServer;
    QCOMPARE(select(tsql, "/* 数据😀 */ SELECT * FROM tempdb..#st|age AS s;"), QString("#stage"));
    QCOMPARE(select(tsql, "SELECT * FROM |##shared;"), QString("##shared"));
    QCOMPARE(select(tsql, "SELECT * FROM #|#shared;"), QString("##shared"));
    QCOMPARE(select(tsql, "SELECT * FROM #12|3;"), QString("#123"));
    QCOMPARE(select(tsql, "SELECT * FROM [#daily sta|ge];"), QString("#daily stage"));
    QCOMPARE(select(tsql, "SELECT * FROM [##st]]a|ge];"), QString("##st]]age"));
    QCOMPARE(select(tsql, "SELECT * FROM #临|时表;"), QString("#临时表"));
    QCOMPARE(select(tsql, "SELECT @it|ems.id;"), QString("@items"));
    QCOMPARE(select(tsql, "SELECT @@ROW|COUNT;"), QString("@@ROWCOUNT"));
    QCOMPARE(select(tsql, "SELECT @items.i|d;"), QString("id"));
    QCOMPARE(select(tsql, "SELECT '#st|age';"), QString("stage"));
    QCOMPARE(select(tsql, "/* nested /* x */\n #st|age */ SELECT 1;"), QString("stage"));
    QCOMPARE(select(tsql, "SELECT 1; -- #st|age"), QString("stage"));
    QCOMPARE(select(DatabaseKind::MySQL, "SELECT 1; #st|age"), QString("stage"));
}

void WorkbenchRegressionTest::testDashedRelationCompletion() {
    using namespace quesail;
    for (const auto kind : {DatabaseKind::PostgreSQL, DatabaseKind::Kingbase}) {
        ConnectionProfile profile;
        profile.driver = kind;
        profile.database = "app-test";
        CatalogNode node;
        node.database = profile.database;
        node.schema = "sales-region";
        node.object = "orders-items";
        node.kind = "table";
        const QString path = QStringLiteral("\"sales-region\".\"orders-items\"");
        QVERIFY(previewSql(profile, node).contains(path));

        auto snapshot = std::make_shared<MetadataSnapshot>();
        snapshot->driver = kind;
        snapshot->database = node.database;
        snapshot->schema = node.schema;
        snapshot->searchPath = {node.schema};
        snapshot->verified = snapshot->columnsComplete = snapshot->tablesComplete = true;
        snapshot->refreshedMs = QDateTime::currentMSecsSinceEpoch();
        MetadataObject table;
        table.kind = node.kind;
        table.database = node.database;
        table.schema = node.schema;
        table.name = node.object;
        snapshot->objects.push_back(table);
        const auto head = QStringLiteral("/* 订单😀 */ SELECT * FROM ");
        const auto sql = head + "sales-region.or WHERE true";
        const auto caret = int(sql.indexOf(" WHERE"));
        SqlCompletionController controller([&] { return std::make_pair(sql, caret); });
        controller.setContext(kind, node.database, node.schema, false);
        controller.setMetadataSnapshot(snapshot, {});
        QSignalSpy ready(&controller, &SqlCompletionController::ready);
        controller.request(SqlCompletionController::Activation::Manual);
        QTRY_VERIFY(!ready.isEmpty());
        const auto result = qvariant_cast<EditorCompletionResult>(ready.first().first());
        const auto match = std::find_if(result.items.cbegin(), result.items.cend(), [&](const auto &item) {
            return item.kind == "table" && item.insertText == path;
        });
        QVERIFY(match != result.items.cend());
        QCOMPARE(QString(sql).replace(match->begin, match->end - match->begin, match->insertText),
                 head + path + " WHERE true");
    }
}

void WorkbenchRegressionTest::testClientParameterCompletion() {
    using namespace quesail;
    for (auto kind : {DatabaseKind::MySQL, DatabaseKind::MariaDB, DatabaseKind::TiDB, DatabaseKind::SQLServer}) {
        const bool tsql = kind == DatabaseKind::SQLServer;
        auto snapshot = std::make_shared<MetadataSnapshot>();
        snapshot->driver = kind;
        snapshot->database = "app";
        snapshot->schema = tsql ? "dbo" : "app";
        snapshot->searchPath = {snapshot->schema};
        snapshot->verified = snapshot->columnsComplete = snapshot->tablesComplete = true;
        snapshot->refreshedMs = QDateTime::currentMSecsSinceEpoch();
        MetadataObject table;
        table.kind = "table";
        table.database = snapshot->database;
        table.schema = snapshot->schema;
        table.name = "users";
        table.columns = {{"id", "int"}, {"name", "text"}};
        snapshot->objects.push_back(table);
        QString sql;
        int caret = 0;
        SqlCompletionController controller([&] { return std::make_pair(sql, caret); });
        controller.setContext(kind, snapshot->database, snapshot->schema, false);
        controller.setMetadataSnapshot(snapshot, {});
        QSignalSpy ready(&controller, &SqlCompletionController::ready);
        const QStringList markers = tsql ? QStringList{"?"} : QStringList{"{{ 用户 }}", "{{ 客户.订单2.编号 }}", "?12"};
        for (const auto &marker : markers) {
            const QString lead = QStringLiteral("/* 😀 */ SELECT count(*) FROM users WHERE id=") + marker;
            for (const auto &head : {lead + "; SELECT u.", lead + " AND "}) {
                const QString tail = head.endsWith('.') ? " FROM users u" : " IS NOT NULL";
                sql = head + "na" + tail;
                caret = int(head.size()) + 2;
                ready.clear();
                controller.request(SqlCompletionController::Activation::Manual);
                QTRY_VERIFY(!ready.isEmpty());
                const auto result = qvariant_cast<EditorCompletionResult>(ready.first().first());
                const auto field = std::find_if(result.items.cbegin(), result.items.cend(), [](const auto &item) {
                    return item.kind == "column" && item.label == "name";
                });
                QVERIFY2(field != result.items.cend(), qPrintable(sql));
                QCOMPARE(sql.replace(field->begin, field->end - field->begin, field->insertText), head + "name" + tail);
            }
        }
    }
}

void WorkbenchRegressionTest::testTargetColumnComments() {
    using namespace quesail;
    for (auto kind : {DatabaseKind::SQLServer, DatabaseKind::MySQL, DatabaseKind::PostgreSQL, DatabaseKind::Kingbase}) {
        auto snapshot = std::make_shared<MetadataSnapshot>();
        snapshot->driver = kind;
        snapshot->database = "app";
        snapshot->schema = kind == DatabaseKind::SQLServer ? "dbo" : kind == DatabaseKind::MySQL ? "app" : "public";
        snapshot->searchPath = {snapshot->schema};
        snapshot->verified = snapshot->columnsComplete = snapshot->tablesComplete = true;
        snapshot->refreshedMs = QDateTime::currentMSecsSinceEpoch();
        MetadataObject table;
        table.kind = "table";
        table.database = snapshot->database;
        table.schema = snapshot->schema;
        table.name = "users";
        table.columns = {{"id", "int"}, {"name", "text"}};
        table.columns[0].comments = "identifier";
        table.columns[1].comments = QString::fromUtf8("客户名称");
        snapshot->objects.push_back(table);
        table.name = "orders";
        table.columns[1].comments = "order title";
        snapshot->objects.push_back(table);
        QString sql;
        int cursor = 0;
        SqlCompletionController controller([&] { return std::make_pair(sql, cursor); });
        controller.setContext(kind, snapshot->database, snapshot->schema, false);
        controller.setMetadataSnapshot(snapshot, {});
        QSignalSpy ready(&controller, &SqlCompletionController::ready);
        for (const auto *statement : {"SELECT u.na| FROM users u JOIN orders o ON u.id=o.id",
                                      "WITH t AS (SELECT name FROM users) SELECT t.na| FROM t",
                                      "SELECT t.na| FROM (SELECT * FROM users) t",
                                      "UPDATE users SET id=1, na|", "INSERT INTO users (na|) VALUES ('x')",
                                      "ALTER TABLE users DROP COLUMN na|", "CREATE INDEX idx ON users (na|)",
                                      "CREATE TABLE notes (title varchar(30) REFERENCES users(na|))"}) {
            sql = QString::fromLatin1(statement);
            cursor = int(sql.indexOf('|'));
            sql.remove(cursor, 1);
            ready.clear();
            controller.request(SqlCompletionController::Activation::Manual);
            QTRY_VERIFY(!ready.isEmpty());
            const auto result = qvariant_cast<EditorCompletionResult>(ready.first().first());
            const auto field = std::find_if(result.items.cbegin(), result.items.cend(), [](const auto &item) {
                return item.kind == "column" && item.label == "name";
            });
            QVERIFY2(field != result.items.cend(), statement);
            QCOMPARE(field->comment, QString::fromUtf8("客户名称"));
            QCOMPARE(field->insertText, QString("name"));
        }
    }
}

void WorkbenchRegressionTest::testNamedSqlFolds() {
    struct FoldEditor : SqlEditor {
        using SqlTextView::disableFolding;
        using SqlTextView::foldAllBlocks;
        using SqlTextView::foldCurrentBlock;
        using SqlTextView::unfoldAllBlocks;
        bool hasFoldActions() {
            QMenu menu;
            QContextMenuEvent event(QContextMenuEvent::Keyboard, QPoint(), QPoint());
            addFoldActions(menu, event);
            return !menu.isEmpty();
        }
    };
    // The immediate keyboard path and the delayed outline must leave
    // subsequent SQL visible, even on a line shared with a closing token.
    for (const auto &tail : {QStringLiteral("WHERE id IN (\n 1,\n 2\n) AND x=1;"),
                             QStringLiteral("WHERE id IN (\n SELECT x FROM t2\n) OR id=2;"),
                             QStringLiteral("/* 订单\nblock\n*/ WHERE x=2;"),
                             QStringLiteral("WHERE id IN (\n 1,\n 2\n);")}) {
        const auto text = QStringLiteral("SELECT id FROM t\n") + tail;
        for (bool background : {false, true}) {
            FoldEditor editor;
            editor.setDiagnosticContext(quesail::DatabaseKind::PostgreSQL, "app", "public");
            editor.setPlainText(text);
            if (background) {
                editor.show();
                QTRY_VERIFY(editor.hasFoldActions());
            }
            const auto block = [&](int i) { return editor.document()->findBlockByNumber(i); };
            editor.setTextCursor(QTextCursor(block(1)));
            editor.foldCurrentBlock();
            QVERIFY(block(1).isVisible() && !block(2).isVisible());
            QCOMPARE(editor.document()->lastBlock().isVisible(), !tail.endsWith(QStringLiteral(");")));
            editor.unfoldAllBlocks();
            QVERIFY(block(2).isVisible() && editor.document()->lastBlock().isVisible());
            QCOMPARE(editor.toPlainText(), text);
        }
    }
    const auto sql = QStringLiteral("-- region 订单\nSELECT 1;\nSELECT * FROM a\nLEFT JOIN b\n"
                                    "  ON b.id=a.id\n  AND b.n<>1\nWHERE a.id>0;\n-- endregion\nSELECT 2;");
    for (bool background : {false, true}) {
        FoldEditor editor;
        editor.setDiagnosticContext(quesail::DatabaseKind::PostgreSQL, "app", "public");
        editor.setPlainText(sql);
        if (background) {
            editor.show();
            QTRY_VERIFY(editor.hasFoldActions());
        }
        const auto block = [&](int i) { return editor.document()->findBlockByNumber(i); };
        editor.setTextCursor(QTextCursor(block(0)));
        editor.foldCurrentBlock();
        QVERIFY(block(0).isVisible() && !block(1).isVisible() && !block(7).isVisible() && block(8).isVisible());
        editor.unfoldAllBlocks();
        editor.setTextCursor(QTextCursor(block(3)));
        editor.foldCurrentBlock();
        QVERIFY(block(3).isVisible() && !block(4).isVisible() && !block(5).isVisible() && block(6).isVisible());
        editor.unfoldAllBlocks();
        editor.disableFolding();
        editor.foldCurrentBlock();
        editor.foldAllBlocks();
        QVERIFY(block(4).isVisible() && block(7).isVisible());
        QCOMPARE(editor.toPlainText(), sql);
    }
}

void WorkbenchRegressionTest::testCommentedQueryResultSelection() {
    using namespace quesail;
    ConnectionProfile profile;
    profile.driver = DatabaseKind::Vastbase;
    QueryPane pane({profile}, WorkspaceTabKind::Query);
    pane.setConnectionCapabilities(profile.driver, true);
    for (const std::string source : {"--12313\r\nSELECT COUNT(*) FROM shipments LIMIT 100;",
                                     "-- 报表; 🚢\nSELECT 'a;--b' AS label;",
                                     "/* SELECT ; */ SELECT 1;",
                                     "-- 前缀\rWITH batch AS (SELECT 1 AS v) SELECT v FROM batch;"}) {
        const auto spans = sql::splitStatements(source, scriptDialect(profile.driver));
        QCOMPARE(spans.size(), std::size_t(1));
        QueryOutcome outcome;
        outcome.analysis = analyzeQueryScript(profile, "public", source, spans, cancellation());
        QCOMPARE(outcome.analysis.statements.size(), 1);
        const auto &statement = outcome.analysis.statements.front();
        QVERIFY2(statement.state == SqlAnalysisState::Parsed, qPrintable(statement.detail));
        QCOMPARE(statement.kind, QString("SELECT"));
        pane.editor->setPlainText(QString::fromStdString(source));
        outcome.attemptedStatements = outcome.executedStatements = 1;
        outcome.result.columns = QStringList{"qty"};
        outcome.result.title = "amounts";
        outcome.result.rows = {{42}};
        const auto isPrimaryResultTabActive = [&] {
            auto *current = pane.resultTabs->currentWidget();
            return current == pane.table || (current && current->isAncestorOf(pane.table));
        };
        for (const bool multiple : {true, false}) {
            outcome.results.clear();
            if (multiple) outcome.results.append(outcome.result);
            pane.resultTabs->setCurrentWidget(pane.messages);
            pane.applyOutcome(outcome, {}, &profile);
            QVERIFY(isPrimaryResultTabActive());
            QCOMPARE(pane.resultTabs->tabText(pane.resultTabs->currentIndex()), QString("amounts"));
            QCOMPARE(pane.model->rowCount(), 1);
            QCOMPARE(pane.model->displayedResult().rows.front().front().toInt(), 42);
        }
    }
    QueryOutcome empty;
    empty.result.columns = QStringList{"qty"};
    pane.applyOutcome(empty, {}, &profile);
    QVERIFY(pane.resultTabs->currentWidget() == pane.table ||
            (pane.resultTabs->currentWidget() && pane.resultTabs->currentWidget()->isAncestorOf(pane.table)));
    QCOMPARE(pane.model->rowCount(), 0);
    QCOMPARE(pane.model->columnCount(), 1);
    empty.result.error = "synthetic failure";
    pane.applyOutcome(empty, {}, &profile);
    QVERIFY(pane.resultTabs->currentWidget() == pane.messages);
    empty.result.error.clear();
    empty.result.cancelled = true;
    pane.applyOutcome(empty, {}, &profile);
    QVERIFY(pane.resultTabs->currentWidget() == pane.messages);
    pane.applyOutcome(QueryOutcome{}, {}, &profile);
    QVERIFY(pane.resultTabs->currentWidget() == pane.messages);
}

void WorkbenchRegressionTest::testSelectedSqlLineBreaks() {
    for (const auto driver : {quesail::DatabaseKind::SQLServer, quesail::DatabaseKind::Vastbase}) {
        quesail::ConnectionProfile profile;
        profile.driver = driver;
        QueryPane pane({profile}, quesail::WorkspaceTabKind::Query);
        pane.setConnectionCapabilities(driver, true);
        const QString lead = QString::fromUtf8("SELECT '😀';\n");
        const QString selected = QString::fromUtf8("-- 报表; GO\nSELECT 42;\n-- 尾注");
        for (const auto separator : {QChar('\n'), QChar(QChar::LineSeparator)}) {
            auto input = selected;
            input.replace('\n', separator);
            pane.editor->setPlainText(lead + input + "\nSELECT 7;");
            auto cursor = pane.editor->textCursor();
            cursor.setPosition(int(lead.size() + input.size()));
            cursor.setPosition(int(lead.size()), QTextCursor::KeepAnchor);
            pane.editor->setTextCursor(cursor);
            QCOMPARE(pane.editor->selectedSqlOrAll(), selected);
            QSignalSpy explain(&pane, &QueryPane::explainRequested);
            pane.explainCurrent();
            QCOMPARE(explain.size(), 1);
            QCOMPARE(explain.first()[0].toString(), selected);
            QCOMPARE(explain.first()[1].toInt(), int(lead.size()));
        }
    }
}

void WorkbenchRegressionTest::testStatementAtLineEnd() {
    for (const auto driver : {quesail::DatabaseKind::PostgreSQL, quesail::DatabaseKind::MySQL,
                              quesail::DatabaseKind::SQLServer, quesail::DatabaseKind::SQLite}) {
        quesail::ConnectionProfile profile;
        profile.driver = driver;
        QueryPane pane({profile}, quesail::WorkspaceTabKind::Query);
        pane.setConnectionCapabilities(driver, true);
        const QString first = QString::fromUtf8("SELECT '😀;报表';");
        const auto read = [&](QString marked) {
            const auto pos = marked.indexOf('|');
            marked.remove(pos, 1);
            pane.editor->setPlainText(marked);
            auto cursor = pane.editor->textCursor();
            cursor.setPosition(int(pos));
            pane.editor->setTextCursor(cursor);
            return pane.statementAtCursor().trimmed();
        };
        const auto expected = driver == quesail::DatabaseKind::SQLServer ? first : first.chopped(1);
        QCOMPARE(read(first + "|\nDELETE FROM archive;"), expected);
        QCOMPARE(read(first + " \t | \nDELETE FROM archive;"), expected);
        QCOMPARE(read(first + "|  SELECT 2;"), expected);
        QCOMPARE(read(first + " -- 只读|预览\nDELETE FROM archive;"), expected);
        QCOMPARE(read(first + " -- 只读预览|\nDELETE FROM archive;"), expected);
        QCOMPARE(read(first + " /* 只读|预览 */\nDELETE FROM archive;"), expected);
        QCOMPARE(read(first + " /* 只读预览 */ |\nDELETE FROM archive;"), expected);
        QVERIFY(read(first + " /* 注释 */ |SELECT 2;").contains("SELECT 2"));
        QVERIFY(read(first + "\n-- 标题|\nSELECT 2;").contains("SELECT 2"));
        QVERIFY(read(first + " SELECT '-- 文字|';").contains("文字"));
        if (driver == quesail::DatabaseKind::MySQL) {
            QCOMPARE(read(first + " # 只读|\nDELETE FROM archive;"), expected);
            QVERIFY(read(first + " --5|;").contains("--5"));
        }
        QVERIFY(read(first + "  |SELECT 2;").startsWith("SELECT 2"));
        QVERIFY(read(first + "|SELECT 2;").startsWith("SELECT 2"));
        QVERIFY(read(first + "\n|SELECT 2;").startsWith("SELECT 2"));
        QVERIFY(read(first + "\n-- header\nSEL|ECT 2;").contains("SELECT 2"));
    }
}

void WorkbenchRegressionTest::testInterSystemsStatementBoundary() {
    using K = quesail::DatabaseKind;
    for (auto kind : {K::Iris, K::Cache}) {
        quesail::ConnectionProfile profile;
        profile.driver = kind;
        QueryPane pane({profile}, quesail::WorkspaceTabKind::Query);
        pane.setConnectionCapabilities(kind, true);
        const auto first = QStringLiteral("SELECT id FROM items WHERE label [ '测;试😀'");
        const auto second = QStringLiteral("\nSELECT label FROM items WHERE id = 42");
        pane.editor->setPlainText(first + ";" + second + ";");
        auto cursor = pane.editor->textCursor();
        int start = -1;
        cursor.setPosition(int(first.indexOf('[')) + 1);
        pane.editor->setTextCursor(cursor);
        QCOMPARE(pane.statementAtCursor(&start), first);
        QCOMPARE(start, 0);
        cursor.setPosition(int(first.size()) + 7);
        pane.editor->setTextCursor(cursor);
        QCOMPARE(pane.statementAtCursor(&start), second);
        QCOMPARE(start, int(first.size()) + 1);
        const QString line = QStringLiteral("SELECT %nolock id FROM items WHERE label [ '测;试😀' AND city %STARTSWITH 'A'");
        QStringList spans;
        applySqlBlockColors(line, kind, false, [&](int pos, int len, const QColor&) {
            spans << line.mid(pos, len);
        });
        QVERIFY(spans.contains("%nolock"));
        QVERIFY(spans.contains("%STARTSWITH"));
        QVERIFY(spans.contains(QStringLiteral("'测;试😀'")));
    }
    const auto access = QStringLiteral("SELECT [begin;end] FROM records WHERE stamp = #2025-04-11#");
    QStringList spans;
    applySqlBlockColors(access, K::Access, false, [&](int pos, int len, const QColor&) {
        spans << access.mid(pos, len);
    });
    QVERIFY(spans.contains("#2025-04-11#"));
    QVERIFY(!spans.contains("end"));
}

void WorkbenchRegressionTest::testCurrentStatementClientCommands() {
    quesail::ConnectionProfile profile;
    profile.driver = quesail::DatabaseKind::MySQL;
    QueryPane pane({profile}, quesail::WorkspaceTabKind::Query);
    pane.setConnectionCapabilities(profile.driver, true);
    const QString header = QString::fromUtf8("SELECT '😀';\nDELIMITER //");
    const QString body = QString::fromUtf8("\nCREATE PROCEDURE p() BEGIN SELECT '测试'; END");
    pane.editor->setPlainText(header + body + "// -- note\nDELETE FROM q//\nDELIMITER ;");
    const auto move = [&](int position) {
        auto cursor = pane.editor->textCursor();
        cursor.setPosition(position);
        pane.editor->setTextCursor(cursor);
    };
    int start = -1;
    QString hint;
    move(int(header.size()));
    QVERIFY(pane.statementAtCursor(&start, &hint).isEmpty());
    QVERIFY(!hint.isEmpty());
    QCOMPARE(start, 0);
    QSignalSpy requests(&pane, &QueryPane::explainRequested);
    QSignalSpy statuses(&pane, &QueryPane::statusRequested);
    pane.explainCurrent();
    QCOMPARE(requests.count(), 0);
    QCOMPARE(statuses.count(), 1);
    QCOMPARE(statuses.first().first().toString(), hint);
    move(int(header.size() + body.size() + 2));
    const auto executable = QStringLiteral("DELIMITER //") + body;
    QCOMPARE(pane.statementAtCursor(&start, &hint), executable);
    QCOMPARE(start, int(header.indexOf("DELIMITER")));
    QCOMPARE(start + executable.indexOf("测试"), pane.editor->toPlainText().indexOf("测试"));
    QVERIFY(hint.isEmpty());
    move(int(header.size() + body.size() + 8));
    QCOMPARE(pane.statementAtCursor(), executable);
    move(int(pane.editor->toPlainText().size()));
    QVERIFY(pane.statementAtCursor().isEmpty());
    const auto preceding = header + QString::fromUtf8("\nDELETE FROM ignored WHERE note='🍂'//");
    pane.editor->setPlainText(preceding + body + "//\nDELIMITER ;");
    move(int(preceding.size() + body.size()));
    QCOMPARE(pane.statementAtCursor(&start), executable);
    QCOMPARE(start + executable.indexOf("测试"), pane.editor->toPlainText().indexOf("测试"));
}

void WorkbenchRegressionTest::testCurrentStatementTerminator() {
    quesail::ConnectionProfile profile;
    profile.driver = quesail::DatabaseKind::SQLServer;
    QueryPane pane({profile}, quesail::WorkspaceTabKind::Query);
    pane.setConnectionCapabilities(profile.driver, true);
    const QString lead = QChar(0xfeff) + QString::fromUtf8("SELECT '😀';");
    const QString merge = QString::fromUtf8("\n-- 合并\nMERGE INTO t USING s ON t.id=s.id WHEN MATCHED THEN DELETE");
    const auto atMerge = [&](const QString &tail, int *begin) {
        pane.editor->setPlainText(lead + merge + tail);
        auto cursor = pane.editor->textCursor();
        cursor.setPosition(int(lead.size() + merge.indexOf("MERGE")));
        pane.editor->setTextCursor(cursor);
        return pane.statementAtCursor(begin);
    };
    int start = -1;
    QCOMPARE(atMerge("; SELECT 2;", &start), merge + ";");
    QCOMPARE(start, int(lead.size()));
    QCOMPARE(atMerge(";\nGO\nSELECT 2;", &start), merge + ";");
    QCOMPARE(atMerge("", &start), merge);
    pane.setConnectionCapabilities(quesail::DatabaseKind::PostgreSQL, true);
    pane.editor->setPlainText("SELECT 1; SELECT 2;");
    QCOMPARE(pane.statementAtCursor(&start), QString("SELECT 1"));
    QCOMPARE(start, 0);
}

void WorkbenchRegressionTest::testDesktopCompletionScope() {
    using namespace quesail;
    for (auto kind : {DatabaseKind::PostgreSQL, DatabaseKind::MySQL}) {
        auto snap = std::make_shared<MetadataSnapshot>();
        snap->driver = kind;
        snap->database = "app";
        snap->schema = kind == DatabaseKind::PostgreSQL ? "public" : "app";
        snap->searchPath = {snap->schema};
        snap->refreshedMs = QDateTime::currentMSecsSinceEpoch();
        snap->verified = snap->columnsComplete = snap->tablesComplete = true;
        MetadataObject table;
        table.database = snap->database;
        table.schema = snap->schema;
        table.kind = "table";
        table.name = "users";
        table.columns = {{"id", "int"}, {"name", "text"}, {"DisplayName", "text"}, {"total.cost", "int"}};
        snap->objects.push_back(table);
        table.name = "orders";
        table.columns = {{"id", "int"}, {"amount", "int"}};
        snap->objects.push_back(table);

        QString sql;
        int caret = 0;
        SqlCompletionController controller([&] { return std::make_pair(sql, caret); });
        controller.setContext(kind, snap->database, snap->schema, false);
        controller.setMetadataSnapshot(snap, {});
        QSignalSpy ready(&controller, &SqlCompletionController::ready);
        const auto request = [&](QString input) {
            caret = int(input.indexOf('|'));
            sql = input.remove(caret, 1);
            ready.clear();
            controller.request(SqlCompletionController::Activation::Manual);
        };
        const auto column = [&](const QString &label) {
            const auto result = qvariant_cast<EditorCompletionResult>(ready.first().first());
            for (const auto &item : result.items)
                if (item.kind == "column" && item.label == label) return item.insertText;
            return QString{};
        };
        if (kind == DatabaseKind::MySQL) {
            const QString nested = "SELECT * FROM app.users u WHERE EXISTS (SELECT 1 FROM app.orders o, ";
            request(nested + "app.| )");
            QTRY_VERIFY(!ready.isEmpty());
            const auto sources = qvariant_cast<EditorCompletionResult>(ready.first().first());
            for (const auto &tableName : {"users", "orders"}) {
                const auto candidate = std::find_if(sources.items.cbegin(), sources.items.cend(), [&](const auto &entry) {
                    return entry.kind == "table" && entry.label == tableName;
                });
                QVERIFY(candidate != sources.items.cend());
                QCOMPARE(candidate->begin, caret);
                QCOMPARE(candidate->end, caret);
                QCOMPARE(candidate->insertText, QString::fromLatin1(tableName));
            }
            request(nested + "app.users c WHERE c.id = o.| )");
            QTRY_VERIFY(!ready.isEmpty());
            QCOMPARE(column("amount"), QString("amount"));
            QVERIFY(column("name").isEmpty());
            request(nested + "app.users c WHERE c.id = u.| ORDER BY )");
            QTRY_VERIFY(!ready.isEmpty());
            QCOMPARE(column("name"), QString("name"));
            QVERIFY(column("amount").isEmpty());
        }
        request(QString::fromUtf8("/* 金额😀 */ SELECT id，n|ame FROM users;"));
        QTRY_VERIFY(!ready.isEmpty());
        const auto fullWidth = qvariant_cast<EditorCompletionResult>(ready.first().first());
        const auto name = std::find_if(fullWidth.items.cbegin(), fullWidth.items.cend(), [](const auto &item) {
            return item.kind == "column" && item.label == "name";
        });
        QVERIFY(name != fullWidth.items.cend());
        QCOMPARE(name->begin, sql.indexOf("name"));
        QCOMPARE(name->end, name->begin + 4);

        request(QString::fromUtf8("/* 金额😀 */ SELECT u.*| FROM users u;"));
        QTRY_VERIFY(!ready.isEmpty());
        const auto projection = qvariant_cast<EditorCompletionResult>(ready.first().first());
        const auto all = std::find_if(projection.items.cbegin(), projection.items.cend(), [](const auto &item) {
            return item.label == QStringLiteral("展开全部字段");
        });
        QVERIFY(all != projection.items.cend());
        QCOMPARE(all->begin, sql.lastIndexOf('*'));
        QCOMPARE(all->end, caret);
        QVERIFY(all->insertText.startsWith("id, u.name, "));
        QCOMPARE(all->cursor, all->insertText.size());

        const auto path = snap->schema + ".users";
        request(QString::fromUtf8("/* 金额😀 */ SELECT %1.|* FROM %1;").arg(path));
        QTRY_VERIFY(!ready.isEmpty());
        const auto qualified = qvariant_cast<EditorCompletionResult>(ready.first().first());
        const auto expanded = std::find_if(qualified.items.cbegin(), qualified.items.cend(), [](const auto &item) {
            return item.label == QStringLiteral("展开全部字段");
        });
        QVERIFY(expanded != qualified.items.cend());
        QCOMPARE(expanded->begin, caret);
        QCOMPARE(expanded->end, caret + 1);
        QVERIFY(expanded->insertText.startsWith("id, " + path + ".name, "));
        QCOMPARE(expanded->cursor, expanded->insertText.size());

        request(QString::fromUtf8("/* 金额😀 */ SELECT ab|s -- 保留参数\n(-2); SELECT 3;"));
        QTRY_VERIFY(!ready.isEmpty());
        const auto functions = qvariant_cast<EditorCompletionResult>(ready.first().first());
        const auto absItem = std::find_if(functions.items.cbegin(), functions.items.cend(), [](const auto &item) {
            return item.label == "ABS";
        });
        QVERIFY(absItem != functions.items.cend());
        auto editedCall = sql;
        editedCall.replace(absItem->begin, absItem->end - absItem->begin, absItem->insertText);
        QCOMPARE(editedCall, QString::fromUtf8("/* 金额😀 */ SELECT ABS -- 保留参数\n(-2); SELECT 3;"));
        QCOMPARE(absItem->cursor, 3);
        request("WITH users AS (SELECT 1 AS custom_id) SELECT | FROM users");
        QTRY_VERIFY(!ready.isEmpty());
        QCOMPARE(column("custom_id"), QString("custom_id"));
        QVERIFY(column("name").isEmpty());
        request("WITH users AS (SELECT 1 AS custom_id) SELECT n| FROM users");
        QTRY_VERIFY(!ready.isEmpty());
        QVERIFY(column("name").isEmpty());
        request("SELECT | FROM users u JOIN orders o ON u.id=o.id");
        QTRY_VERIFY(!ready.isEmpty());
        QVERIFY(column("id").isEmpty());
        QCOMPARE(column("u.id"), QString("u.id"));
        QCOMPARE(column("o.id"), QString("o.id"));
        controller.setQualifyColumnsWithAlias(true);
        request(QStringLiteral("/* 中文😀 */ SELECT na|me FROM users u"));
        QTRY_VERIFY(!ready.isEmpty());
        QCOMPARE(column("u.name"), QString("u.name"));
        const auto qualifiedResult = qvariant_cast<EditorCompletionResult>(ready.first().first());
        const auto aliasItem = std::find_if(qualifiedResult.items.cbegin(), qualifiedResult.items.cend(),
            [](const auto &item) { return item.label == "u.name"; });
        QVERIFY(aliasItem != qualifiedResult.items.cend());
        auto edited = sql;
        edited.replace(aliasItem->begin, aliasItem->end - aliasItem->begin, aliasItem->insertText);
        QCOMPARE(edited, QStringLiteral("/* 中文😀 */ SELECT u.name FROM users u"));
        QCOMPARE(aliasItem->cursor, 6);
        request("SELECT u.na| FROM users u");
        QTRY_VERIFY(!ready.isEmpty());
        QCOMPARE(column("name"), QString("name"));
        controller.setQualifyColumnsWithAlias(false);
        request("SELECT na| FROM users u");
        QTRY_VERIFY(!ready.isEmpty());
        QCOMPARE(column("name"), QString("name"));
        request("UPDATE users SET id=3, |");
        QTRY_VERIFY(!ready.isEmpty());
        QVERIFY(column("id").isEmpty());
        QCOMPARE(column("name"), QString("name"));
        request("SELECT | FROM users WHERE (");
        QTRY_VERIFY(!ready.isEmpty());
        QCOMPARE(column("total.cost"), kind == DatabaseKind::PostgreSQL ? QString("\"total.cost\"") : QString("`total.cost`"));
        if (kind == DatabaseKind::PostgreSQL) {
            request("SELECT | FROM users AS u(k, title)");
            QTRY_VERIFY(!ready.isEmpty());
            QCOMPARE(column("k"), QString("k"));
            QCOMPARE(column("title"), QString("title"));
            QVERIFY(column("name").isEmpty() && column("id").isEmpty());
            QCOMPARE(column("DisplayName"), QString("\"DisplayName\""));
        }
        // Check the desktop snapshots too. MySQL puts the other table in a
        // related database, PostgreSQL stores both schemas in the same snapshot.
        auto local = std::make_shared<MetadataSnapshot>(*snap);
        table.name = "users";
        table.schema = "archive";
        table.columns = {{"id", "int"}, {"external_key", "int"}};
        if (kind == DatabaseKind::PostgreSQL) {
            local->objects.push_back(table);
            controller.setMetadataSnapshot(local, {});
        } else {
            auto archive = std::make_shared<MetadataSnapshot>(*snap);
            archive->database = archive->schema = table.database = "archive";
            archive->searchPath = {archive->schema};
            archive->objects = {table};
            auto unrelated = std::make_shared<MetadataSnapshot>(*archive);
            unrelated->identity = "different-connection";
            unrelated->objects.first().columns = {{"wrong_field", "int"}};
            auto foreign = std::make_shared<MetadataSnapshot>(*unrelated);
            foreign->database = "archive_foreign";
            auto invalid = std::make_shared<MetadataSnapshot>(*archive);
            invalid->database = "archive_invalid";
            invalid->invalidated = true;
            controller.setMetadataSnapshot(local, {unrelated, foreign, invalid, archive});
            const QString assignment = QString::fromUtf8("/* 订单😀 */ SELECT 1 INTO @'订单-key'; SELECT ");
            request(assignment + QString::fromUtf8("@`订| FROM `users`; SELECT 2;"));
            QTRY_VERIFY(!ready.isEmpty());
            const auto variables = qvariant_cast<EditorCompletionResult>(ready.first().first());
            const auto variable = std::find_if(variables.items.cbegin(), variables.items.cend(), [](const auto &item) {
                return item.kind == "variable" && item.label == QString::fromUtf8("@`订单-key`");
            });
            QVERIFY(variable != variables.items.cend());
            auto completed = sql;
            completed.replace(variable->begin, variable->end - variable->begin, variable->insertText);
            QCOMPARE(completed, assignment + QString::fromUtf8("@`订单-key` FROM `users`; SELECT 2;"));
            const QString prelude = QString::fromUtf8("-- 订单😀\nDELIMITER $$\n"
                "CREATE PROCEDURE archive.report_users(IN p_id INT) BEGIN SELECT u.");
            const QString tail = " FROM `users` u WHERE u.id=p_id; END$$\nDELIMITER ;\nSELECT name FROM users;";
            request(prelude + "`ex|t" + tail);
            QTRY_VERIFY(!ready.isEmpty());
            const auto routineItems = qvariant_cast<EditorCompletionResult>(ready.first().first());
            const auto entry = std::find_if(routineItems.items.cbegin(), routineItems.items.cend(),
                [](const auto &item) { return item.kind == "column" && item.label == "external_key"; });
            QVERIFY(entry != routineItems.items.cend());
            auto applied = sql;
            applied.replace(entry->begin, entry->end - entry->begin, entry->insertText);
            QCOMPARE(applied, prelude + "`external_key`" + tail);
            request(prelude + "|" + tail);
            QTRY_VERIFY(!ready.isEmpty());
            QCOMPARE(column("external_key"), QString("external_key"));
            QVERIFY(column("wrong_field").isEmpty() && column("name").isEmpty());
        }
        const QString lead = QString::fromUtf8("/* 查询😀 */ SELECT * FROM ");
        const QString suffix = QString::fromUtf8(" /* 保留 */ .users; SELECT 2");
        request(lead + "ar|chive" + suffix);
        QTRY_VERIFY(!ready.isEmpty());
        const auto namespaces = qvariant_cast<EditorCompletionResult>(ready.first().first());
        const auto owner = std::find_if(namespaces.items.cbegin(), namespaces.items.cend(), [](const auto &item) {
            return item.label == "archive";
        });
        QVERIFY(owner != namespaces.items.cend());
        QCOMPARE(owner->kind, kind == DatabaseKind::PostgreSQL ? QString("schema") : QString("database"));
        QCOMPARE(owner->cursor, 7);
        auto completedSource = sql;
        completedSource.replace(owner->begin, owner->end - owner->begin, owner->insertText);
        QCOMPARE(completedSource, lead + "archive" + suffix);
        QVERIFY(std::none_of(namespaces.items.cbegin(), namespaces.items.cend(), [](const auto &item) {
            return item.label == "archive_foreign" || item.label == "archive_invalid" || item.kind == "table";
        }));
        request("SELECT | FROM users JOIN archive.users ON 1=1");
        QTRY_VERIFY(!ready.isEmpty());
        QCOMPARE(column("archive.users.id"), QString("archive.users.id"));
        QCOMPARE(column(snap->schema + ".users.id"), snap->schema + ".users.id");
        QCOMPARE(column("external_key"), QString("external_key"));
        QVERIFY(column("id").isEmpty() && column("users.id").isEmpty() && column("wrong_field").isEmpty());
        request("SELECT * FROM users JOIN archive.users ON archive.users.|");
        QTRY_VERIFY(!ready.isEmpty());
        QCOMPARE(column("external_key"), QString("external_key"));
        QVERIFY(column("name").isEmpty());
        request(QString::fromUtf8("/* 查询😀 */ sf|; SELECT 2"));
        QTRY_VERIFY(!ready.isEmpty());
        const auto result = qvariant_cast<EditorCompletionResult>(ready.first().first());
        QVERIFY(!result.items.isEmpty());
        const auto &item = result.items.front();
        QCOMPARE(item.kind, QString("snippet"));
        QCOMPARE(item.insertText.mid(item.cursor, item.selection), QString("table_name"));
        QCOMPARE(sql.replace(item.begin, item.end - item.begin, item.insertText),
                 QString::fromUtf8("/* 查询😀 */ SELECT * FROM table_name; SELECT 2"));
    }
}

void WorkbenchRegressionTest::testMigrationBigintPreservation() {
    // BIGINT must never be narrowed to INT during cross-dialect mapping.
    const QString mssqlToPg = quesail::mapColumnTypeBetweenDialects(
        QStringLiteral("BIGINT"), quesail::DatabaseKind::SQLServer, quesail::DatabaseKind::PostgreSQL);
    QCOMPARE(mssqlToPg.toUpper(), QStringLiteral("BIGINT"));

    const QString mysqlToMssql = quesail::mapColumnTypeBetweenDialects(
        QStringLiteral("BIGINT"), quesail::DatabaseKind::MySQL, quesail::DatabaseKind::SQLServer);
    QCOMPARE(mysqlToMssql.toUpper(), QStringLiteral("BIGINT"));
}

void WorkbenchRegressionTest::testSprintACloudAuthSnowflakeAndProxy() {
    quesail::ConnectionProfile p;
    p.driver = quesail::DatabaseKind::Snowflake;
    p.host = QStringLiteral("acct.snowflakecomputing.com");
    p.port = 443;
    p.user = QStringLiteral("analyst");
    p.tls = false;
    p.advanced.snowflakeAuthMode = quesail::SnowflakeAuthMode::KeyPair;
    p.advanced.snowflakePrivateKeyFile = QStringLiteral("/tmp/nonexistent-key.p8");
    p.cloudAuth.provider = quesail::CloudAuthProvider::AwsIamRds;
    p.cloudAuth.profileName = QStringLiteral("dev-sso");
    p.secretReference.kind = quesail::SecretManagerKind::HashiCorpVault;
    p.secretReference.referenceUri = QStringLiteral("vault://kv/data/db#token");
    p.proxy.type = quesail::ConnectionProxyType::Http;
    p.proxy.host = QStringLiteral("proxy.corp.local");
    p.proxy.port = 8443;
    p.proxy.user = QStringLiteral("proxy_user");
    p.proxy.password = QStringLiteral("synthetic-proxy-val");
    p.proxy.savePassword = true;

    QVERIFY(quesail::usesDynamicCredentials(p));
    QVERIFY(quesail::snowflakeUsesExternalAuth(p));
    QVERIFY(quesail::usesExternalDatabaseAuth(p));
    QVERIFY(quesail::supportsConnectionProxy(quesail::DatabaseKind::Snowflake));
    QVERIFY(quesail::supportsConnectionProxy(quesail::DatabaseKind::BigQuery));
    QVERIFY(!quesail::supportsConnectionProxy(quesail::DatabaseKind::Access));
    QVERIFY(!quesail::supportsConnectionProxy(quesail::DatabaseKind::SQLite));

    // Proxy password must never be emitted to serialized connection options JSON.
    const QJsonObject json = quesail::connectionOptionsJson(p);
    const QByteArray bytes = QJsonDocument(json).toJson(QJsonDocument::Compact);
    QVERIFY(!bytes.contains("synthetic-proxy-val"));

    quesail::ConnectionProfile restored;
    restored.driver = p.driver;
    quesail::readConnectionOptions(restored, json);
    QCOMPARE(restored.advanced.snowflakeAuthMode, quesail::SnowflakeAuthMode::KeyPair);
    QCOMPARE(restored.advanced.snowflakePrivateKeyFile, p.advanced.snowflakePrivateKeyFile);
    QCOMPARE(restored.cloudAuth, p.cloudAuth);
    QCOMPARE(restored.secretReference, p.secretReference);
    QCOMPARE(restored.proxy.type, quesail::ConnectionProxyType::Http);
    QCOMPARE(restored.proxy.host, QStringLiteral("proxy.corp.local"));
    QCOMPARE(restored.proxy.port, 8443);
    QCOMPARE(restored.proxy.user, QStringLiteral("proxy_user"));
    QVERIFY(restored.proxy.savePassword);
    QVERIFY(restored.proxy.password.isEmpty());
    QVERIFY(p != restored);
    restored.proxy.password = p.proxy.password;
    p.host = restored.host;
    p.port = restored.port;
    p.user = restored.user;
    p.tls = restored.tls;
    QCOMPARE(restored.proxy, p.proxy);

    // Snowflake JDBC auth property mapping
    p.password = QStringLiteral("synthetic-key-pass");
    const auto kpProps = quesail::buildSnowflakeJdbcAuthProperties(p);
    QCOMPARE(kpProps.size(), 3);
    QCOMPARE(kpProps[0].second, QStringLiteral("SNOWFLAKE_JWT"));
    QCOMPARE(kpProps[1].second, QStringLiteral("/tmp/nonexistent-key.p8"));
    QCOMPARE(kpProps[2].second, QStringLiteral("synthetic-key-pass"));

    p.advanced.snowflakeAuthMode = quesail::SnowflakeAuthMode::ExternalBrowserSso;
    const auto ssoProps = quesail::buildSnowflakeJdbcAuthProperties(p);
    QCOMPARE(ssoProps.size(), 1);
    QCOMPARE(ssoProps[0].first, QStringLiteral("authenticator"));
    QCOMPARE(ssoProps[0].second, QStringLiteral("externalbrowser"));

    // Proxy validation catches conflict with SSH tunnel & valid config passes
    quesail::validateConnectionProxy(p);
    p.ssh.enabled = true;
    bool threwConflict = false;
    try {
        quesail::validateConnectionProxy(p);
    } catch (const std::runtime_error &) {
        threwConflict = true;
    }
    QVERIFY(threwConflict);
}

void WorkbenchRegressionTest::testSprintB1NavigationDisplayAndClone() {
    const QStringList prefixes = quesail::parseHiddenTablePrefixes(QStringLiteral("t_, tbl_, T_ , sys_tmp_"));
    QCOMPARE(prefixes.size(), 3);
    QCOMPARE(prefixes.first(), QStringLiteral("sys_tmp_")); // longest-first

    QCOMPARE(quesail::formatTableDisplayName(QStringLiteral("tbl_orders"), prefixes), QStringLiteral("orders"));
    QCOMPARE(quesail::formatTableDisplayName(QStringLiteral("T_Users"), prefixes), QStringLiteral("Users"));
    // Never strip when remainder would be empty
    QCOMPARE(quesail::formatTableDisplayName(QStringLiteral("t_"), prefixes), QStringLiteral("t_"));
    QCOMPARE(quesail::formatTableDisplayName(QStringLiteral("customers"), prefixes), QStringLiteral("customers"));

    QCOMPARE(quesail::formatCompactRowCount(-1), QString());
    QCOMPARE(quesail::formatCompactRowCount(0), QStringLiteral("0"));
    QCOMPARE(quesail::formatCompactRowCount(999), QStringLiteral("999"));
    QCOMPARE(quesail::formatCompactRowCount(1250), QStringLiteral("1.3K"));
    QCOMPARE(quesail::formatCompactRowCount(15000), QStringLiteral("15K"));
    QCOMPARE(quesail::formatCompactRowCount(2400000), QStringLiteral("2.4M"));
    QCOMPARE(quesail::formatCompactRowCount(1500000000LL), QStringLiteral("1.5B"));

    QVariantMap props;
    props.insert(QStringLiteral("TABLE_ROWS"), 4200);
    const auto rows = quesail::extractTableRowCount(props);
    QVERIFY(rows.has_value());
    QCOMPARE(*rows, qint64(4200));

    QCOMPARE(quesail::defaultCloneTableName(QStringLiteral("orders")), QStringLiteral("orders_copy"));
}

void WorkbenchRegressionTest::testInsertStatusAfterDiagnostics() {
    quesail::ConnectionProfile profile;
    profile.driver = quesail::DatabaseKind::SQLServer;
    QueryPane pane({profile}, quesail::WorkspaceTabKind::Query);
    pane.setConnectionCapabilities(profile.driver, true);
    pane.editor->setDiagnosticContext(profile.driver, "app", "dbo");
    auto *status = pane.findChild<QLabel *>("sqlCheckStatus");
    QVERIFY(status);
    pane.editor->setPlainText("SELECT 1");
    pane.editor->setLiveSafetyMarks({{0, 6, "large change <data>", false, false, true, true}});
    QCOMPARE(status->property("sqlSeverity").toString(), QString("warning"));
    QVERIFY(status->toolTip().contains("large change &lt;data&gt;"));
    pane.editor->setLiveSafetyMarks({});
    QVERIFY(status->property("sqlSeverity").toString().isEmpty());
    for (const QString &source : {QString("VALUES (1, 42)"), QString("SELECT 1, 42 FROM src"),
                                  QString("OUTPUT inserted.id VALUES (1, 2), (3, 42"),
                                  QString("OUTPUT inserted.id INTO audit_log(id) SELECT id, 42 FROM src")}) {
        const QString text = "INSERT INTO dst(id, score) " + source;
        pane.editor->setPlainText(text);
        auto caret = pane.editor->textCursor();
        caret.setPosition(int(text.indexOf("42")) + 1);
        pane.editor->setTextCursor(caret);
        QTRY_VERIFY(status->text().contains("score"));
        pane.editor->diagnosticStatusChanged("检查已更新");
        QVERIFY(status->text().contains("score"));
        QVERIFY(status->toolTip().contains("检查已更新"));
        pane.editor->diagnosticStatusChanged("1 处本地错误 <obj>");
        QVERIFY(status->text().contains("score"));
        QVERIFY(status->toolTip().contains("&lt;obj&gt;"));
        QVERIFY(!status->toolTip().contains("检查已更新"));
        QCOMPARE(status->textFormat(), Qt::PlainText);
        caret.setPosition(0);
        pane.editor->setTextCursor(caret);
        QTRY_COMPARE(status->text(), QString("1 处本地错误 <obj>"));
        QVERIFY(!status->toolTip().contains("score"));
    }
}

QTEST_MAIN(WorkbenchRegressionTest)
