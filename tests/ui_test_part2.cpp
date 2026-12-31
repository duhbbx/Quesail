#include "ui_test.hpp"
#include "sql_workspace_usages_dialog.hpp"
#include "quesail/sql/compiler/refactoring_engine.hpp"
#include "search_highlights.hpp"

void UiTest::routineDiagnosticsCheckScopesAndCurrentCatalogWithoutExecuting() {
    using namespace quesail;auto token=std::make_shared<std::atomic_bool>(false);
    auto broken=checkEditorSql("CREATE FUNCTION f(p INTEGER) RETURNS INTEGER DETERMINISTIC RETURN missing_variable;",DatabaseKind::MySQL,"owned","owned",token);
    QVERIFY(std::any_of(broken.diagnostics.begin(),broken.diagnostics.end(),[](const auto &d){return d.error&&d.message.contains("变量");}));
    auto snapshot=std::make_shared<MetadataSnapshot>();snapshot->driver=DatabaseKind::MySQL;snapshot->database=snapshot->schema="owned";snapshot->searchPath={"owned"};snapshot->verified=true;snapshot->refreshedMs=QDateTime::currentMSecsSinceEpoch();snapshot->tablesComplete=snapshot->columnsComplete=snapshot->routinesComplete=true;
    auto checked=checkEditorSql("DELIMITER $$\nCREATE PROCEDURE p(IN v INTEGER) SQL SECURITY INVOKER BEGIN INSERT INTO missing_table(n) VALUES(v); END;$$\nDELIMITER ;",DatabaseKind::MySQL,"owned","owned",token,snapshot);
    QVERIFY(std::any_of(checked.diagnostics.begin(),checked.diagnostics.end(),[](const auto &d){return d.metadata&&d.message.contains("未找到该表");}));
    auto good=checkEditorSql("CREATE FUNCTION f(p INTEGER) RETURNS INTEGER DETERMINISTIC RETURN p+1;",DatabaseKind::MySQL,"owned","owned",token);
    QVERIFY2(good.diagnostics.isEmpty(),qPrintable(good.status));

    const QString nested =
        "DELIMITER $$\nCREATE FUNCTION f_get_quantity(_id INT) RETURNS INT READS SQL DATA\n"
        "BEGIN IF _id > 0 THEN RETURN (SELECT SUM(id) FROM t_activity WHERE id = _id);\n"
        "ELSEIF _id < 0 THEN RETURN (SELECT SUM(id) FROM t_activity); END IF;\n"
        "IF _id = 0 THEN RETURN 1; END IF; END$$";
    good = checkEditorSql(nested, DatabaseKind::MySQL, "owned", "owned", token);
    QVERIFY2(good.diagnostics.isEmpty(), qPrintable(good.status));
    MetadataObject activity;
    activity.key = activity.name = "t_activity";
    activity.kind = "table";
    activity.database = activity.schema = "owned";
    activity.columns = {{"other_column", "int"}};
    snapshot->objects.append(activity);
    const auto missing = checkEditorSql(nested, DatabaseKind::MySQL, "owned", "owned",
                                        token, snapshot);
    QVERIFY(!missing.diagnostics.isEmpty());
    for (const auto &mark : missing.diagnostics) {
        QVERIFY(mark.metadata);
        QVERIFY(mark.message.contains("字段未找到"));
        QCOMPARE(nested.mid(mark.begin, mark.end - mark.begin), QString("id"));
    }
    const QString cursor =
        "DELIMITER //\nCREATE PROCEDURE p() BEGIN DECLARE v INT; "
        "DECLARE row_cursor CURSOR FOR SELECT 1; FETCH row_cursor INTO v; END//";
    const auto cursorCheck = checkEditorSql(cursor, DatabaseKind::MySQL, "owned", "owned", token, {}, false, {}, {}, false);
    QCOMPARE(cursorCheck.diagnostics.size(), 1);
    QVERIFY(!cursorCheck.diagnostics.front().error);
    QVERIFY(cursorCheck.status.contains("游标运行提示"));
    const auto mark = cursorCheck.diagnostics.front();
    QCOMPARE(cursor.mid(mark.begin, mark.end - mark.begin), QString("row_cursor"));
    const QString prepared="CREATE PROCEDURE p() BEGIN PREPARE sample FROM 'SELECT ?,?'; "
        "EXECUTE sample USING @only_one; END;";
    const auto preparedCheck=checkEditorSql(prepared,DatabaseKind::MySQL,"owned","owned",token);
    QCOMPARE(preparedCheck.diagnostics.size(),1);
    const auto preparedMark=preparedCheck.diagnostics.front();
    QVERIFY(!preparedMark.error);
    QVERIFY(preparedCheck.status.contains("预处理语句运行提示"));
    QVERIFY(preparedMark.message.contains("参数个数"));
    QVERIFY(prepared.mid(preparedMark.begin,preparedMark.end-preparedMark.begin).startsWith("EXECUTE sample"));
}

void UiTest::localOptimizationShowsPlansAndPersistsOnlyManualStatistics() {
    QTemporaryDir directory;QVERIFY(directory.isValid());
    const auto path=quesail::localStorePath(directory.path());
    bool complete=false,saved=false;QString failure;int stage=0;QTimer poll;poll.setInterval(30);
    connect(&poll,&QTimer::timeout,this,[&]{
        auto* dialog=qobject_cast<QDialog*>(QApplication::activeModalWidget());if(!dialog)return;
        auto* start=dialog->findChild<QToolButton*>("optimizeSqlNow");auto* status=dialog->findChild<QLabel*>("optimizationStatus");
        if(stage==0){if(!start||!status){failure="missing optimization controls";dialog->reject();return;}stage=1;QTest::mouseClick(start,Qt::LeftButton);return;}
        if(!start->isEnabled())return;
        if(!status->text().startsWith("基线")){failure=status->text();dialog->reject();return;}
        auto* tree=dialog->findChild<QTreeWidget*>("optimizationBestPlan");auto* grid=dialog->findChild<QTableView*>("optimizationStatistics");
        if(!tree || !tree->topLevelItemCount() || !grid || grid->model()->rowCount()!=1){failure="plan/statistics absent";dialog->reject();return;}
        if(stage==1){complete=true;grid->model()->setData(grid->model()->index(0,1),"12345");stage=2;QTest::mouseClick(dialog->findChild<QToolButton*>("saveOptimizationStatistics"),Qt::LeftButton);return;}
        saved=true;dialog->accept();
    });poll.start();
    QTimer deadline;deadline.setSingleShot(true);connect(&deadline,&QTimer::timeout,this,[&]{failure="local optimization timed out";if(auto* d=qobject_cast<QDialog*>(QApplication::activeModalWidget()))d->reject();});deadline.start(10000);
    quesail::sql::compiler::NameResolutionContext context;context.dialect=quesail::sql::compiler::Dialect::PostgreSQL;
    showSqlOptimization(nullptr,context.dialect,"SELECT a.id FROM a WHERE a.id=1;",context,{},path,"owned.optimizer.statistics");poll.stop();deadline.stop();
    QVERIFY2(failure.isEmpty(),qPrintable(failure));QVERIFY(complete);QVERIFY(saved);
    quesail::LocalStore store(path);auto bytes=store.document("owned.optimizer.statistics");QVERIFY(bytes);auto tables=QJsonDocument::fromJson(*bytes).object()["tables"].toArray();QCOMPARE(tables.size(),1);QCOMPARE(tables[0].toObject()["rows"].toDouble(),12345.);
}

void UiTest::localOptimizationCanEnableCalciteUnpivot() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QTimer poll;
    poll.setInterval(25);
    int stage=0;
    QString failure;
    connect(&poll,&QTimer::timeout,this,[&] {
        auto *dialog=qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (!dialog) return;
        auto *start=dialog->findChild<QToolButton*>("optimizeSqlNow");
        auto *status=dialog->findChild<QLabel*>("optimizationStatus");
        auto *calcite=dialog->findChild<QCheckBox*>("optimizationCalciteSyntax");
        auto *best=dialog->findChild<QTreeWidget*>("optimizationBestPlan");
        auto *preview=dialog->findChild<QPlainTextEdit*>("optimizationPlanSql");
        if (!start || !status || !calcite || !best || !preview) {
            failure="Calcite analysis controls missing";
            dialog->reject();
            return;
        }
        if (!start->isEnabled()) return;
        if (stage==0) {
            if (calcite->isChecked()) {
                failure="Calcite syntax enabled by default";
                dialog->reject();
                return;
            }
            stage=1;
            start->click();
        } else if (stage==1) {
            if (!status->text().startsWith("无法完成本地优化")) {
                failure=status->text();
                dialog->reject();
                return;
            }
            calcite->setChecked(true);
            stage=2;
            start->click();
        } else {
            QTreeWidgetItemIterator it(best);
            for (; *it; ++it)
                if ((*it)->text(0).contains("unpivot",Qt::CaseInsensitive)) break;
            if (*it && preview->isReadOnly() &&
                preview->toPlainText().contains("CROSS JOIN LATERAL",Qt::CaseInsensitive))
                stage=3;
            else failure="UNPIVOT plan SQL missing: "+preview->placeholderText();
            dialog->accept();
        }
    });
    QTimer deadline;
    deadline.setSingleShot(true);
    connect(&deadline,&QTimer::timeout,this,[&] {
        failure="Calcite analysis timed out";
        if (auto *dialog=qobject_cast<QDialog*>(QApplication::activeModalWidget())) dialog->reject();
    });
    poll.start();
    deadline.start(10000);
    quesail::sql::compiler::NameResolutionContext context;
    context.dialect=quesail::sql::compiler::Dialect::PostgreSQL;
    showSqlOptimization(nullptr,context.dialect,
        "SELECT u.* FROM (VALUES (1,2,3,4)) s(q1,v1,q2,v2) "
        "UNPIVOT ((total,units) FOR (label,period) IN ((q1,v1),(q2,v2))) u",
        context,{},quesail::localStorePath(directory.path()),"owned.optimizer.calcite");
    QVERIFY2(failure.isEmpty(),qPrintable(failure));
    QCOMPARE(stage,3);
}

void UiTest::calciteEditorSyntaxAndCompletionFollowAnalysisContext() {
    SqlEditor editor;
    auto *completion=editor.findChild<SqlCompletionController*>();
    QVERIFY(completion);
    QSignalSpy ready(completion,&SqlCompletionController::ready);
    const auto labels=[&] {
        QStringList result;
        const auto snapshot=qvariant_cast<EditorCompletionResult>(ready.takeLast().at(0));
        for (const auto &item:snapshot.items) result.push_back(item.label);
        return result;
    };
    editor.setDiagnosticContext(quesail::DatabaseKind::PostgreSQL);
    editor.setPlainText("SELECT * FROM (VALUES (1,2,3)) s(id,q1,q2) UNPIVOT INC");
    editor.moveCursor(QTextCursor::End);
    completion->request(SqlCompletionController::Activation::Manual);
    QTRY_VERIFY(!ready.isEmpty());
    QVERIFY(!labels().contains("INCLUDE NULLS"));
    editor.setDiagnosticContext(quesail::DatabaseKind::PostgreSQL,{},{},true);
    completion->request(SqlCompletionController::Activation::Manual);
    QTRY_VERIFY(!ready.isEmpty());
    QVERIFY(labels().contains("INCLUDE NULLS"));
    editor.setPlainText("SELECT * FROM (VALUES (1,2,3)) s(id,q1,q2) "
                        "UNPIVOT INCLUDE NULLS (total FOR label IN (q1,q2)) u");
    QTRY_VERIFY_WITH_TIMEOUT(editor.diagnosticStatus().contains("未发现问题"),3000);
    QVERIFY(std::none_of(editor.diagnostics().cbegin(), editor.diagnostics().cend(),
                         [](const auto &d) { return d.ruleId.isEmpty(); }));
    editor.setDiagnosticContext(quesail::DatabaseKind::PostgreSQL);
    QTRY_VERIFY_WITH_TIMEOUT(std::any_of(editor.diagnostics().cbegin(), editor.diagnostics().cend(),
                                         [](const auto &d) { return d.ruleId.isEmpty(); }), 3000);
    editor.setDiagnosticContext(quesail::DatabaseKind::OceanBaseOracle);
    editor.setPlainText("SELECT rownu");
    editor.moveCursor(QTextCursor::End);
    completion->request(SqlCompletionController::Activation::Manual);
    QTRY_VERIFY(!ready.isEmpty());
    QVERIFY(labels().contains("ROWNUM"));
}

void UiTest::extendedEditorChecksAndCompletesNativeSyntax() {
    using quesail::DatabaseKind;
    SqlEditor editor;
    auto* completion = editor.findChild<SqlCompletionController*>();
    QVERIFY(completion);
    QSignalSpy ready(completion, &SqlCompletionController::ready);
    auto request = [&](const QString& text) {
        ready.clear();
        editor.setPlainText(text);
        editor.moveCursor(QTextCursor::End);
        completion->request(SqlCompletionController::Activation::Manual);
    };
    editor.setDiagnosticContext(DatabaseKind::MongoDb);
    request("{\"fi");
    QTRY_VERIFY(!ready.isEmpty());
    const auto commands = qvariant_cast<EditorCompletionResult>(ready.takeLast().at(0)).items;
    QVERIFY(!commands.isEmpty());
    QCOMPARE(commands.first().insertText, QString("find\": "));
    request("{\"find\": \"orders\", \"fi");
    QTRY_VERIFY(!ready.isEmpty());
    const auto options = qvariant_cast<EditorCompletionResult>(ready.takeLast().at(0)).items;
    QVERIFY(!options.isEmpty());
    QCOMPARE(options.first().label, "filter");
    editor.setPlainText("{\"find\":\"orders\",\"filter\":[]}");
    QTRY_VERIFY(!editor.diagnostics().isEmpty());
    QVERIFY(editor.diagnostics().first().message.contains("filter"));
    editor.setDiagnosticContext(DatabaseKind::ClickHouse);
    request("SELECT id FROM events PREW");
    QTRY_VERIFY(!ready.isEmpty());
    const auto sqlItems = qvariant_cast<EditorCompletionResult>(ready.takeLast().at(0)).items;
    QVERIFY(std::any_of(sqlItems.begin(), sqlItems.end(),
        [](const auto& item) { return item.label == "PREWHERE"; }));
}

void UiTest::completionUsesExplicitDatabaseScopes() {
    using namespace quesail;
    const auto makeSnapshot = [](QString database, QString table, QString column) {
        auto snapshot = std::make_shared<MetadataSnapshot>();
        snapshot->driver = DatabaseKind::MySQL;
        snapshot->database = database;
        snapshot->searchPath = {database};
        snapshot->profileId = "owned-profile";
        snapshot->identity = "owned-identity";
        snapshot->refreshedMs = QDateTime::currentMSecsSinceEpoch();
        snapshot->verified = snapshot->tablesComplete = snapshot->columnsComplete = true;
        MetadataObject object;
        object.kind = "table";
        object.database = object.schema = database;
        object.name = std::move(table);
        object.columns = {{std::move(column), "varchar(40)"}};
        snapshot->objects.push_back(std::move(object));
        return snapshot;
    };
    auto primary = makeSnapshot("active", "active_orders", "active_label");
    auto related = makeSnapshot("archive", "archived_orders", "receipt_code");
    auto unrelated = makeSnapshot("private", "private_orders", "private_number");
    unrelated->profileId = "another-profile";
    SqlEditor editor;
    editor.setDiagnosticContext(DatabaseKind::MySQL, "active", {});
    editor.setMetadataSnapshot(primary, {related, unrelated});
    auto* controller = editor.findChild<SqlCompletionController*>();
    QVERIFY(controller);
    QSignalSpy ready(controller, &SqlCompletionController::ready);
    const auto request = [&](QString text) {
        const auto end = text.indexOf('|');
        text.remove(end, 1);
        editor.setPlainText(text);
        auto cursor = editor.textCursor();
        cursor.setPosition(int(end));
        editor.setTextCursor(cursor);
        ready.clear();
        controller->request(SqlCompletionController::Activation::Manual);
    };
    const auto contains = [&](const QString &name) {
        const auto result = qvariant_cast<EditorCompletionResult>(ready.first().first());
        return std::any_of(result.items.begin(), result.items.end(),
                           [&](const auto &item) { return item.label == name; });
    };
    request("SELECT * FROM archive.arch|");
    QTRY_VERIFY(!ready.isEmpty());
    QVERIFY(contains("archived_orders"));
    request("SELECT o.rece| FROM archive.archived_orders o");
    QTRY_VERIFY(!ready.isEmpty());
    QVERIFY(contains("receipt_code"));
    request("SELECT * FROM private.pri|");
    QTRY_VERIFY(!ready.isEmpty());
    QVERIFY(!contains("private_orders"));
    request("SELECT * FROM arch|");
    QTRY_VERIFY(!ready.isEmpty());
    QVERIFY(!contains("archived_orders"));
    auto invalidated = std::make_shared<MetadataSnapshot>(*related);
    invalidated->invalidated = true;
    editor.setMetadataSnapshot(primary, {invalidated});
    request("SELECT * FROM archive.arch|");
    QTRY_VERIFY(!ready.isEmpty());
    QVERIFY(!contains("archived_orders"));
}

void UiTest::privilegeColumnsCompleteWhenOpeningTheList() {
    using namespace quesail;
    auto snapshot = std::make_shared<MetadataSnapshot>();
    snapshot->driver = DatabaseKind::PostgreSQL;
    snapshot->database = "owned";
    snapshot->schema = "public";
    snapshot->searchPath = {"public"};
    snapshot->refreshedMs = QDateTime::currentMSecsSinceEpoch();
    snapshot->verified = snapshot->tablesComplete = snapshot->columnsComplete = true;
    MetadataObject table;
    table.kind = "table";
    table.database = snapshot->database;
    table.schema = snapshot->schema;
    table.name = "orders";
    table.columns = {{"order_total", "decimal"}};
    snapshot->objects.push_back(std::move(table));

    SqlEditor editor;
    editor.setDiagnosticContext(DatabaseKind::PostgreSQL, snapshot->database, snapshot->schema);
    editor.setMetadataSnapshot(snapshot);
    const QString text = "GRANT SELECT ) ON public.orders TO auditor;";
    editor.setPlainText(text);
    auto cursor = editor.textCursor();
    cursor.setPosition(int(text.indexOf(')')));
    editor.setTextCursor(cursor);
    editor.resize(800, 500);
    editor.show();
    editor.activateWindow();
    editor.setFocus();

    auto *popup = editor.findChild<QTreeView *>("sqlCompletionPopup");
    QVERIFY(popup);
    QTest::keyClicks(&editor, "(");
    QTRY_VERIFY(popup->isVisible());
    QCOMPARE(popup->currentIndex().data().toString(), QString("order_total"));
    QTest::keyClick(&editor, Qt::Key_Tab);
    QCOMPARE(editor.toPlainText(), QString("GRANT SELECT (order_total) ON public.orders TO auditor;"));
}

void UiTest::completionReplacementPreservesUnicodeDocumentOffsets() {
    using namespace quesail;
    auto metadata=std::make_shared<MetadataSnapshot>();
    metadata->driver=DatabaseKind::PostgreSQL;
    metadata->database="owned";
    metadata->schema="public";
    metadata->searchPath={"public"};
    metadata->refreshedMs=QDateTime::currentMSecsSinceEpoch();
    metadata->verified=metadata->tablesComplete=metadata->columnsComplete=true;
    MetadataObject table;
    table.kind="table";
    table.database="owned";
    table.schema="public";
    table.name="users";
    table.columns={{"display_name","text"},{"display_order","integer"}};
    metadata->objects.push_back(table);
    SqlEditor editor;
    editor.setDiagnosticContext(DatabaseKind::PostgreSQL,"owned","public");
    editor.setMetadataSnapshot(metadata);
    const QString text="-- 中文 😀\nSELECT u.disp FROM users u";
    editor.setPlainText(text);
    auto cursor=editor.textCursor();
    const auto start=text.indexOf("disp");
    cursor.setPosition(int(start+4));
    editor.setTextCursor(cursor);
    auto *controller=editor.findChild<SqlCompletionController*>();
    QVERIFY(controller);
    QSignalSpy ready(controller,&SqlCompletionController::ready);
    controller->request(SqlCompletionController::Activation::Manual);
    QTRY_VERIFY(!ready.isEmpty());
    const auto output=qvariant_cast<EditorCompletionResult>(ready.takeFirst().at(0));
    int matches=0;
    for (const auto &item:output.items)
        if (item.label=="display_name" || item.label=="display_order") {
            QCOMPARE(item.begin,start);
            QCOMPARE(item.end,start+4);
            QCOMPARE(text.mid(item.begin,item.end-item.begin),QString("disp"));
            ++matches;
        }
    QCOMPARE(matches,2);
}

void UiTest::mysqlObjectCompletionRefreshesAsMetadataArrives() {
    using namespace quesail;
    SqlEditor editor;
    editor.setDiagnosticContext(DatabaseKind::MySQL, "owned");
    editor.setPlainText("USE owned_ne");
    editor.moveCursor(QTextCursor::End);
    auto *controller = editor.findChild<SqlCompletionController*>();
    QVERIFY(controller);
    QSignalSpy ready(controller, &SqlCompletionController::ready);
    controller->request(SqlCompletionController::Activation::Manual);
    QTRY_COMPARE(ready.count(), 1);
    const auto initial = qvariant_cast<EditorCompletionResult>(ready.takeFirst().front());
    QVERIFY(std::none_of(initial.items.begin(), initial.items.end(), [](const auto &item) {
        return item.kind == "database";
    }));

    auto snapshot = std::make_shared<MetadataSnapshot>();
    snapshot->driver = DatabaseKind::MySQL;
    snapshot->database = "owned";
    snapshot->verified = true;
    snapshot->refreshedMs = QDateTime::currentMSecsSinceEpoch();
    MetadataObject database;
    database.name = "owned_next";
    database.kind = "database";
    database.database = snapshot->database;
    snapshot->objects << database;
    editor.setMetadataSnapshot(snapshot);
    QTRY_COMPARE(ready.count(), 1);
    const auto refreshed = qvariant_cast<EditorCompletionResult>(ready.takeFirst().front());
    QVERIFY(std::any_of(refreshed.items.begin(), refreshed.items.end(), [](const auto &item) {
        return item.kind == "database" && item.label == "owned_next";
    }));
    QCOMPARE(editor.toPlainText(), QString("USE owned_ne"));
}

void UiTest::sqlServerSetHighlightsInDmlAndSessionCommands() {
    SqlEditor editor;
    editor.setDiagnosticContext(quesail::DatabaseKind::SQLServer);
    editor.setPlainText("UPDATE inventory SET title = 'SET' WHERE id = 1;\nSET NOCOUNT ON;");
    editor.resize(700,240);
    editor.show();
    const auto colorAt = [](const QTextBlock &block, int pos) {
        for (const auto &range : block.layout()->formats())
            if (range.start <= pos && pos < range.start + range.length)
                return range.format.foreground().color();
        return QColor{};
    };
    const auto first = editor.document()->firstBlock();
    const auto last = editor.document()->lastBlock();
    QTRY_VERIFY(colorAt(first,0).isValid());
    const auto keyword = colorAt(first,0);
    QTRY_COMPARE(colorAt(first,first.text().indexOf("SET")),keyword);
    QTRY_COMPARE(colorAt(last,0),keyword);
    QVERIFY(colorAt(first,first.text().lastIndexOf("SET")) != keyword);
}

void UiTest::keywordCaseOnSpaceIsImmediateAndLexicallyScoped() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    SqlEditor editor;
    editor.setDiagnosticContext(quesail::DatabaseKind::SQLServer);
    editor.applyPreferences(ApplicationSettings{});
    QTest::keyClicks(&editor,"select ");
    QCOMPARE(editor.toPlainText(),QString("select "));
    QFile file(dir.filePath("settings.json"));
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(R"({"version":1,"uppercaseKeywordsOnSpace":true})");
    file.close();
    const auto path = dir.filePath("options.sqlite");
    saveApplicationSettings(path,loadApplicationSettings(file.fileName()));
    editor.applyPreferences(loadApplicationSettings(path));
    editor.clear();
    QTest::keyClicks(&editor,"select * from records where ");
    QCOMPARE(editor.toPlainText(),QString("SELECT * FROM records WHERE "));
    editor.undo();
    QCOMPARE(editor.toPlainText(),QString("SELECT * FROM records where"));
    const auto pressSpace = [&](const QString &text, int pos = -1) {
        editor.setPlainText(text);
        auto cursor = editor.textCursor();
        cursor.setPosition(pos < 0 ? int(text.size()) : pos);
        editor.setTextCursor(cursor);
        QTest::keyClick(&editor,Qt::Key_Space);
        return editor.toPlainText();
    };
    for (const auto &text : QStringList{"-- select","/* text\nselect","SELECT 'value\nfrom",
                                       "SELECT [select","SELECT t.select","SELECT t. /*gap*/ select",
                                       "SELECT @select","SELECT #select","SELECT preselect","SELECT :select",
                                       "SELECT 1 AS select","SELECT \"select"})
        QCOMPARE(pressSpace(text),text+" ");
    QCOMPARE(pressSpace("selectable",6),QString("select able"));
    QCOMPARE(pressSpace("select*",6),QString("SELECT *"));
    QCOMPARE(pressSpace("select '订单' from"),QString("select '订单' FROM "));
    editor.setDiagnosticContext(quesail::DatabaseKind::PostgreSQL);
    QCOMPARE(pressSpace("SELECT $body$\nselect"),QString("SELECT $body$\nselect "));
    editor.setDiagnosticContext(quesail::DatabaseKind::MySQL);
    QCOMPARE(pressSpace("SELECT @select"),QString("SELECT @select "));
    QCOMPARE(pressSpace("SELECT `select"),QString("SELECT `select "));
    QCOMPARE(pressSpace("/* select */ update"),QString("/* select */ UPDATE "));
    editor.setDiagnosticContext(quesail::DatabaseKind::MongoDb);
    QCOMPARE(pressSpace("select"),QString("select "));
}

void UiTest::automaticCompletionAcceptsEnterAndResumesAfterEscape() {
    SqlEditor editor;editor.setDiagnosticContext(quesail::DatabaseKind::PostgreSQL);editor.resize(800,500);editor.show();editor.activateWindow();editor.setFocus();
    auto* popup=editor.findChild<QTreeView*>("sqlCompletionPopup");QVERIFY(popup);QSignalSpy completionReady(editor.findChild<SqlCompletionController*>(),&SqlCompletionController::ready);
    QTest::keyClicks(&editor,"S");QTRY_VERIFY(popup->isVisible());
    QCOMPARE(popup->currentIndex().data().toString(),QString("SELECT"));
    const auto caretBottom=editor.viewport()->mapToGlobal(editor.cursorRect().bottomLeft()).y();
    QVERIFY(popup->mapToGlobal(QPoint()).y()>=caretBottom+24);
    QTest::keyClicks(&editor,"EL");QTRY_VERIFY(completionReady.count()>=2);QTRY_VERIFY(popup->isVisible());QCOMPARE(editor.toPlainText(),QString("SEL"));
    auto selected=popup->currentIndex();QVERIFY(selected.isValid());
    auto expected=selected.data(Qt::UserRole).toString();
    QTest::keyClick(&editor,Qt::Key_Return);QCOMPARE(editor.toPlainText(),expected);QVERIFY(!popup->isVisible());
    editor.setPlainText({});editor.setFocus();QTest::keyClicks(&editor,"S");QTRY_VERIFY2(popup->isVisible(),qPrintable(QString("focus=%1 active=%2 text=%3 status=%4 rows=%5").arg(editor.hasFocus()).arg(editor.isActiveWindow()).arg(editor.toPlainText()).arg(editor.property("sqlCompletionStatus").toString()).arg(popup->model()->rowCount())));
    QTest::keyClick(&editor,Qt::Key_Escape);QVERIFY(!popup->isVisible());QCOMPARE(editor.toPlainText(),QString("S"));
    QTest::qWait(100);QVERIFY(!popup->isVisible());
    QTest::keyClicks(&editor,"E");QTRY_VERIFY(popup->isVisible());QCOMPARE(editor.toPlainText(),QString("SE"));
    expected=popup->currentIndex().data(Qt::UserRole).toString();
    QTest::keyClick(&editor,Qt::Key_Tab);QCOMPARE(editor.toPlainText(),expected);
    editor.setPlainText({});editor.setFocus();QTest::keyClicks(&editor,"S");QTRY_VERIFY2(popup->isVisible(),qPrintable(QString("focus=%1 active=%2 text=%3 status=%4 rows=%5").arg(editor.hasFocus()).arg(editor.isActiveWindow()).arg(editor.toPlainText()).arg(editor.property("sqlCompletionStatus").toString()).arg(popup->model()->rowCount())));
    QTest::keyClick(&editor,Qt::Key_Return,Qt::ShiftModifier);QCOMPARE(editor.toPlainText(),QString("S\n"));
    editor.setPlainText({});editor.setFocus();QTest::keyClicks(&editor,"S");QTest::keyClick(&editor,Qt::Key_Escape);QTest::qWait(150);QVERIFY(!popup->isVisible());QCOMPARE(editor.toPlainText(),QString("S"));QTest::keyClicks(&editor,"E");QTRY_VERIFY(popup->isVisible());QTest::keyClick(&editor,Qt::Key_Escape);
    editor.setPlainText("SELECT '");auto stringCursor=editor.textCursor();stringCursor.movePosition(QTextCursor::End);editor.setTextCursor(stringCursor);QTest::keyClicks(&editor,"x");QTest::qWait(150);QVERIFY(!popup->isVisible());
    editor.applyPreferences(12,4,false,false,1);editor.setPlainText({});editor.setFocus();QTest::keyClicks(&editor,"SEL");QTest::qWait(250);QVERIFY(!popup->isVisible());
}

void UiTest::projectionCompletionAfterSpaceAndSharedPreviewHighlighting() {
    SqlEditor editor;
    editor.setDiagnosticContext(quesail::DatabaseKind::MySQL);
    editor.resize(800,500);
    editor.show();
    editor.activateWindow();
    editor.setFocus();
    auto* popup=editor.findChild<QTreeView*>("sqlCompletionPopup");
    QVERIFY(popup);
    QTest::keyClicks(&editor,"SELECT ");
    QTRY_VERIFY(popup->isVisible());
    QCOMPARE(popup->currentIndex().data().toString(),QString("* FROM"));
    QTest::keyClick(&editor,Qt::Key_Tab);
    QCOMPARE(editor.toPlainText(),QString("SELECT * FROM table_name"));
    QCOMPARE(editor.textCursor().selectedText(),QString("table_name"));
    QTest::keyClicks(&editor,"items ");
    QTRY_VERIFY(popup->isVisible());
    QCOMPARE(popup->currentIndex().data().toString(),QString("WHERE"));
    QTest::keyClick(&editor,Qt::Key_Escape);
    QVERIFY(!popup->isVisible());
    QCOMPARE(editor.toPlainText(),QString("SELECT * FROM items "));

    SqlReadOnlyView preview;
    preview.setDatabaseKind(quesail::DatabaseKind::SQLServer);
    preview.setPlainText(QString::fromUtf8("CREATE TABLE [表名] (id INT);"));
    preview.show();
    QTRY_VERIFY(preview.document()->firstBlock().layout()->formats().size()>=3);
    QVERIFY(preview.isReadOnly());
    QCOMPARE(preview.document()->documentMargin(), qreal(0));
    QCOMPARE(preview.cursorRect(QTextCursor(preview.document())).topLeft(), QPoint(0, 0));
    const auto formats=preview.document()->firstBlock().layout()->formats();
    const auto typeStart=preview.toPlainText().indexOf("INT");
    QVERIFY(std::any_of(formats.begin(),formats.end(),[typeStart](const auto& format) {
        return format.start==typeStart && format.length==3;
    }));
}

void UiTest::erToolbarTogglesCommentsForAllTables() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    ErPane pane(dir.path());
    quesail::er::Project project;
    quesail::TableDefinition annotated;
    annotated.node.kind = "table";
    annotated.node.object = "annotated";
    quesail::TableColumn column;
    column.type = "INTEGER";
    column.comment = "字段说明";
    for (int i = 1; i <= 5; ++i) {
        column.name = QString("field_%1").arg(i);
        annotated.columns.push_back(column);
    }
    project.add(annotated);
    auto plain = annotated;
    plain.node.object = "plain";
    column.comment.clear();
    plain.columns = {column};
    project.add(plain);
    pane.useProject(std::move(project));
    pane.resize(1150,750);
    pane.show();

    auto* comments = pane.findChild<QToolButton*>("erToggleComments");
    auto* list = pane.findChild<QListView*>("erTableList");
    auto* canvas = static_cast<quesail::ui::er::Canvas*>(pane.findChild<QWidget*>("erCanvas"));
    QVERIFY(comments && comments->isVisible() && comments->isEnabled());
    list->setCurrentIndex(list->model()->index(0,0));
    QVERIFY(comments->isEnabled());
    const auto collapsed = canvas->arrangement().boxes[0];
    canvas->zoom(.2);
    QTest::mouseClick(comments,Qt::LeftButton);
    QCOMPARE(comments->text(),QString("隐藏注释"));
    QVERIFY(comments->isChecked());
    QVERIFY(canvas->arrangement().boxes[0].height() > collapsed.height());

    list->setCurrentIndex(list->model()->index(1,0));
    QVERIFY(comments->isEnabled());
    QVERIFY(comments->isChecked());
    QVERIFY(canvas->annotationsVisible());
    list->setCurrentIndex(list->model()->index(0,0));
    QVERIFY(comments->isChecked());
    QTest::mouseClick(comments,Qt::LeftButton);
    QCOMPARE(canvas->arrangement().boxes[0],collapsed);
    QTest::mouseClick(comments,Qt::LeftButton);
    QTest::keyClick(canvas,Qt::Key_Escape);
    QVERIFY(!comments->isChecked());
    QCOMPARE(comments->text(),QString("显示注释"));
    QVERIFY(!pane.dirty());
}

void UiTest::erDragKeepsPointerPositionWithExpandedComments() {
    quesail::er::Project project;
    for(int i=0;i<3;++i) {
        quesail::TableDefinition t;t.node.kind="table";t.node.object=QString("table_%1").arg(i);t.comment="表注释";
        for(int j=0;j<8;++j) {quesail::TableColumn c;c.name=QString("field_%1").arg(j);c.type="INTEGER";c.comment="字段注释";t.columns.push_back(c);}
        project.add(t);
    }
    auto graph=quesail::er::makeGraph(project);auto scene=quesail::er::arrange(project,graph);quesail::er::SpatialIndex index;index.reset(scene);
    quesail::ui::er::Canvas canvas;canvas.resize(1000,700);canvas.show();
    qreal scale=1;canvas.zoomed=[&](qreal value){scale=value;};
    canvas.reset(project,graph,scene,index);canvas.setAnnotationsVisible(true);canvas.select(1,true);
    const auto before=canvas.arrangement().boxes[1].topLeft();
    const QPoint start=canvas.rect().center(),delta(103,47);
    bool moved=false;
    canvas.moved=[&](int i,const QPointF& position){project.entities[i].position=position;moved=true;};
    QTest::mousePress(&canvas,Qt::LeftButton,Qt::NoModifier,start);
    QMouseEvent move(QEvent::MouseMove,start+delta,Qt::NoButton,Qt::LeftButton,Qt::NoModifier);
    QApplication::sendEvent(&canvas,&move);
    const auto during=canvas.arrangement().boxes[1].topLeft();
    QTest::mouseRelease(&canvas,Qt::LeftButton,Qt::NoModifier,start+delta);
    QVERIFY(moved);QCOMPARE(canvas.arrangement().boxes[1].topLeft(),during);
    QVERIFY(QLineF(during,before+QPointF(delta)/scale).length()<2);
    scene=quesail::er::arrange(project,graph);index.reset(scene);canvas.reset(project,graph,scene,index,true);
    QCOMPARE(canvas.arrangement().boxes[1].topLeft(),during);
}

void UiTest::erComparisonUsesOwnedDatabaseWithoutOverwritingModel() {
    using namespace quesail;
    QTemporaryDir dir;
    ConnectionProfile profile;profile.driver=DatabaseKind::SQLite;profile.database=quesail::test::sqliteFixture(dir.path());
    auto db=connectDatabase(profile);const auto token=cancellation();
    QVERIFY(db->execute("CREATE TABLE audit_er_compare(id INTEGER PRIMARY KEY)",{},token).error.isEmpty());
    CatalogNode node;node.kind="table";node.object="audit_er_compare";node.schema="main";node.database=profile.database;
    er::Project model;model.driver=profile.driver;model.schema="main";model.add(readTableDefinition(*db,profile,node,token),true);
    ErPane pane(dir.path());pane.useProject(model);pane.show();
    QVERIFY(db->execute("ALTER TABLE audit_er_compare ADD COLUMN added TEXT",{},token).error.isEmpty());
    er::ImportOptions options;options.schema="main";
    pane.compareWith(profile,options);
    QTRY_VERIFY_WITH_TIMEOUT(pane.findChild<QDialog*>("erComparisonResult"),10000);
    auto* tree=pane.findChild<QTreeWidget*>("erComparisonTree");QVERIFY(tree && tree->topLevelItemCount()>0);
    QCOMPARE(pane.project().entities[0].table.columns.size(),1);QVERIFY(!pane.dirty());
}

void UiTest::mysqlStringInsertInWhileHasNoEditorError() {
    const QString sql="CREATE PROCEDURE audit_loop() BEGIN DECLARE i INT DEFAULT 1; DECLARE s2_len INT DEFAULT 10; DECLARE cv1 VARBINARY(255) DEFAULT ''; WHILE i <= s2_len DO SET cv1 = INSERT(cv1, i + 1, 1, CHAR(i)); SET i = i + 1; END WHILE; END;";
    const auto checked=checkEditorSql(sql,quesail::DatabaseKind::MySQL,{}, {},std::make_shared<std::atomic_bool>(false));
    for(const auto& d:checked.diagnostics) QVERIFY2(!d.error,qPrintable(d.message));
}

void UiTest::erCanvasEditingWaitsForMouseRelease() {
    QTemporaryDir directory;
    ErPane pane(directory.path());
    quesail::er::Project project;
    quesail::TableDefinition table;
    table.node.kind = "table";
    table.node.object = "owned";
    project.add(table);
    pane.useProject(std::move(project));
    pane.resize(1150,750);
    pane.show();
    auto* canvas = static_cast<quesail::ui::er::Canvas*>(pane.findChild<QWidget*>("erCanvas"));
    canvas->select(0,true);
    checkDialogAfterMouseRelease(canvas,canvas->rect().center(),"编辑模型对象");
}

void UiTest::erListEditingWaitsForMouseRelease() {
    QTemporaryDir directory;
    ErPane pane(directory.path());
    quesail::er::Project project;
    quesail::TableDefinition table;
    table.node.kind = "table";
    table.node.object = "owned";
    project.add(table);
    pane.useProject(std::move(project));
    pane.show();
    auto* list = pane.findChild<QListView*>("erTableList");
    const auto point = list->visualRect(list->model()->index(0,0)).center();
    checkDialogAfterMouseRelease(list->viewport(),point,"编辑模型对象");
}

void UiTest::erWorkspaceImportsLocatesEditsAndRestores() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    {
        MainWindow window(withSqliteFixture(dir.path()));
        window.show();
        const auto p = quesail::ProfileStore(quesail::localStorePath(dir.path())).load().front();
        auto db = quesail::connectDatabase(p);
        const auto token = quesail::cancellation();
        for (const auto* sql : {"CREATE TABLE er_parent (id INTEGER PRIMARY KEY, name TEXT, address TEXT, city TEXT, postcode TEXT, phone TEXT)",
             "CREATE TABLE er_child (id INTEGER PRIMARY KEY, parent_id INTEGER REFERENCES er_parent(id))"}) {
            const auto result = db->execute(sql,{},token);
            QVERIFY2(result.error.isEmpty(),qPrintable(result.error));
        }
        auto* tabs = window.findChild<QTabWidget*>("queryTabs");
        auto* originalQuery = tabs->currentWidget();
        window.findChild<QAction*>("menuReverseErModel")->trigger();
        auto* dialog = window.findChild<QDialog*>("erImportDialog");
        QVERIFY(dialog && dialog->isVisible());
        QVERIFY(!QApplication::activeModalWidget());
        QTest::mouseClick(window.findChild<QToolButton*>("newQuery"),Qt::LeftButton);
        QVERIFY(tabs->currentWidget() != originalQuery);
        auto* names = dialog->findChild<QLineEdit*>("erImportNames");
        auto* buttons = dialog->findChild<QDialogButtonBox*>();
        QVERIFY(names && buttons);
        names->setText("er_parent, er_child");
        const QPointer<QDialog> importDialog(dialog);
        bool formGoneBeforeTab = false;
        const auto tabOpened = connect(tabs,&QTabWidget::currentChanged,&window,[&] {
            if (qobject_cast<ErPane*>(tabs->currentWidget()))
                formGoneBeforeTab = !importDialog;
        });
        auto* import = buttons->button(QDialogButtonBox::Save);
        QTest::mouseClick(import,Qt::LeftButton);
        QVERIFY(importDialog && importDialog->isVisible());
        QVERIFY(!import->isEnabled());
        QTRY_VERIFY(window.findChild<ErPane*>());
        disconnect(tabOpened);
        QVERIFY(formGoneBeforeTab);
        auto* pane = window.findChild<ErPane*>();
        QVERIFY(!QApplication::activeModalWidget());
        const auto clickTab = [&](QWidget* target) {
            auto* bar = tabs->tabBar();
            const auto tab = bar->tabRect(tabs->indexOf(target));
            QTest::mouseClick(window.windowHandle(),Qt::LeftButton,Qt::NoModifier,
                              bar->mapTo(&window,QPoint(tab.left()+12,tab.center().y())));
        };
        clickTab(originalQuery);
        QCOMPARE(tabs->currentWidget(),originalQuery);
        QTRY_COMPARE(pane->project().entities.size(),2);
        QCOMPARE(tabs->currentWidget(),originalQuery);
        clickTab(pane);
        QCOMPARE(tabs->currentWidget(),pane);
        auto* tree = window.findChild<QTreeWidget*>("connectionTree");
        auto* root = tree->topLevelItem(0);
        const auto clickDisclosure = [&](QTreeWidgetItem* item) {
            const auto row = tree->visualItemRect(item);
            const QPoint arrow(row.left()-tree->indentation()/2,row.center().y());
            QTest::mouseClick(window.windowHandle(),Qt::LeftButton,Qt::NoModifier,
                              tree->viewport()->mapTo(&window,arrow));
        };
        QVERIFY(!root->isExpanded());
        clickDisclosure(root);
        QTRY_COMPARE(root->childCount(),1);
        auto* database = root->child(0);
        clickDisclosure(database);
        QTRY_VERIFY(database->childCount() > 0);
        clickDisclosure(database);
        QVERIFY(!database->isExpanded());
        QCOMPARE(tabs->currentWidget(),pane);

#ifdef Q_OS_MACOS
        // Cocoa menus are tracked natively; the offscreen platform permits
        // a programmatic dismissal once the navigation menu is observed.
        if (QGuiApplication::platformName() != "cocoa") {
#endif
            QSignalSpy menuRequests(tree,&QWidget::customContextMenuRequested);
            QTimer closeMenu;
            connect(&closeMenu,&QTimer::timeout,&window,[] {
                auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
                if (menu && menu->objectName() == "nodeContextMenu")
                    menu->close();
            });
            closeMenu.start(10);
            const auto at = tree->viewport()->mapTo(&window,tree->visualItemRect(database).center());
            QTest::mouseClick(window.windowHandle(),Qt::RightButton,Qt::NoModifier,at);
            QTRY_VERIFY(!menuRequests.isEmpty());
            QCoreApplication::processEvents();
            QCOMPARE(menuRequests.size(),1);
            QCOMPARE(tree->currentItem(),database);
            QVERIFY(!QApplication::activePopupWidget());
#ifdef Q_OS_MACOS
        }
#endif

        auto* list = pane->findChild<QListView*>("erTableList");
        auto* search = pane->findChild<QLineEdit*>("erSearch");
        auto* canvas = static_cast<quesail::ui::er::Canvas*>(pane->findChild<QWidget*>("erCanvas"));
        search->setText("child");
        QTRY_COMPARE(list->model()->rowCount(),1);
        list->setCurrentIndex(list->model()->index(0,0));
        QCOMPARE(list->currentIndex().data().toString(),QString("er_child"));
        const auto& entities = pane->project().entities;
        const auto target = std::find_if(entities.cbegin(),entities.cend(),[](const auto& e){ return e.table.node.object == "er_parent"; });
        QVERIFY(target!=entities.cend());
        qreal zoom = 0;
        const auto updateZoom = canvas->zoomed;
        canvas->zoomed = [&](qreal scale) { zoom = scale; updateZoom(scale); };
        canvas->select(int(target-entities.cbegin()),true);
        QTest::mouseClick(canvas,Qt::LeftButton,Qt::NoModifier,canvas->rect().center());
        QCOMPARE(list->currentIndex().data().toString(),QString("er_parent"));
        QVERIFY(search->text().isEmpty());
        const int targetIndex = int(target-entities.cbegin());
        const auto collapsed = canvas->arrangement().boxes[targetIndex];
        const auto link = canvas->rect().center() + QPoint(0,qRound((quesail::er::cardHeight/2-12)*zoom));
        QTest::mouseClick(canvas,Qt::LeftButton,Qt::NoModifier,link);
        const auto expanded = canvas->arrangement().boxes[targetIndex];
        QCOMPARE(expanded.topLeft(),collapsed.topLeft());
        QCOMPARE(expanded.width(),collapsed.width());
        QVERIFY(expanded.height() > collapsed.height());
        QVERIFY(!QApplication::activePopupWidget());
        QTest::mouseClick(canvas,Qt::LeftButton,Qt::NoModifier,link+QPoint(0,qRound((expanded.height()-collapsed.height())*zoom)));
        QCOMPARE(canvas->arrangement().boxes[targetIndex],collapsed);
        canvas->zoomed = updateZoom;

        QTimer::singleShot(30,&window,[] {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (!dialog) return;
            auto* name = dialog->findChild<QLineEdit*>("tableName");
            auto* buttons = dialog->findChild<QDialogButtonBox*>();
            if (!name || !buttons) { dialog->reject(); return; }
            name->setText("sales_note");
            buttons->button(QDialogButtonBox::Save)->click();
        });
        QTest::mouseClick(pane->findChild<QToolButton*>("erNewTable"),Qt::LeftButton);
        QCOMPARE(pane->project().entities.size(),3);
        QCOMPARE(pane->project().entities.back().table.node.object,QString("sales_note"));
        QString generated;
        QElapsedTimer timeout;
        timeout.start();
        QTimer previewDriver;
        connect(&previewDriver,&QTimer::timeout,&window,[&] {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (!dialog) return;
            if (auto* text = dialog->findChild<QPlainTextEdit*>("erDdlPreview")) generated = text->toPlainText();
            if (!generated.isEmpty() || timeout.elapsed()>4000) dialog->reject();
        });
        previewDriver.start(15);
        QTest::mouseClick(pane->findChild<QToolButton*>("erDDL"),Qt::LeftButton);
        previewDriver.stop();
        QVERIFY(generated.contains("CREATE TABLE \"main\".\"sales_note\""));
        const auto capture = qEnvironmentVariable("QUESAIL_TEST_ER_WORKSPACE_SCREENSHOT");
        if (!capture.isEmpty()) {
            QTest::mouseClick(pane->findChild<QToolButton*>("erFit"),Qt::LeftButton);
            QVERIFY(pane->grab().save(capture));
        }
        QVERIFY(window.close());
    }
    MainWindow restored(withSqliteFixture(dir.path()));
    auto* pane = restored.findChild<ErPane*>();
    QVERIFY(pane);
    QTRY_COMPARE(pane->project().entities.size(),3);
    QVERIFY(pane->dirty());
}

void UiTest::tableDoubleClickKeepsWorkspaceTabsAndBranchesInteractive() {
    QTemporaryDir dir;
    MainWindow window(withSqliteFixture(dir.path()));
    window.show();
    window.activateWindow();
    auto* tabs=window.findChild<QTabWidget*>("queryTabs");
    auto* tree=window.findChild<QTreeWidget*>("connectionTree");
    auto* original=tabs->currentWidget();
    auto* root=tree->topLevelItem(0);
    root->setExpanded(true);
    QTRY_COMPARE(root->childCount(),1);
    auto* database=root->child(0);
    database->setExpanded(true);
    QTRY_VERIFY(database->childCount()>0);
    auto* folder=database->child(0);
    folder->setExpanded(true);
    QTRY_VERIFY(folder->childCount()>0);
    auto* table=folder->child(0);
    QCOMPARE(table->data(0,Qt::UserRole+2).value<quesail::CatalogNode>().kind,QString("table"));

    const auto point=tree->visualItemRect(table).center();
    QTest::mouseClick(tree->viewport(),Qt::LeftButton,Qt::NoModifier,point);
    QSignalSpy activated(tree,&QTreeWidget::itemDoubleClicked);
    QTest::mouseDClick(tree->viewport(),Qt::LeftButton,Qt::NoModifier,point);
    QCOMPARE(activated.count(),1);
    QCOMPARE(tabs->currentWidget(),original);
    QTest::mouseRelease(tree->viewport(),Qt::LeftButton,Qt::NoModifier,point);
    QTRY_VERIFY(dynamic_cast<DataPane*>(tabs->currentWidget()));
    const auto previewIndex=tabs->currentIndex();
    auto clickWindow=[&](QWidget* widget,QPoint at) {
        QTest::mouseClick(window.windowHandle(),Qt::LeftButton,Qt::NoModifier,widget->mapTo(&window,at));
    };
    auto* bar=tabs->tabBar();
    const auto initialTab=bar->tabRect(tabs->indexOf(original));
    clickWindow(bar,{initialTab.left()+12,initialTab.center().y()});
    QCOMPARE(tabs->currentWidget(),original);
    auto* close=bar->tabButton(previewIndex,QTabBar::RightSide);
    QVERIFY(close);
    clickWindow(close,close->rect().center());
    QTRY_COMPARE(tabs->count(),1);

    const auto row=tree->visualItemRect(folder);
    clickWindow(tree->viewport(),{row.left()-tree->indentation()/2,row.center().y()});
    QVERIFY(!folder->isExpanded());
    clickWindow(tree->viewport(),{row.left()-tree->indentation()/2,row.center().y()});
    QVERIFY(folder->isExpanded());
}

void UiTest::navigationRowsFillTheViewportAndKeepLongNamesScrollable() {
    QTemporaryDir directory;
    MainWindow window(withSqliteFixture(directory.path()));
    window.resize(1200, 780);
    window.show();
    auto *splitter = window.findChild<QSplitter *>("workspaceSplitter");
    auto *tree = window.findChild<QTreeWidget *>("connectionTree");
    auto *row = tree->topLevelItem(0);
    QVERIFY(row);
    row->setText(0, QStringLiteral("db"));

    for (int width : {510, 275}) {
        splitter->setSizes({width, 1200 - width});
        QTRY_COMPARE(tree->columnWidth(0), tree->viewport()->width());
        const auto farEdge = QPoint(tree->viewport()->width() - 4, tree->visualItemRect(row).center().y());
        QCOMPARE(tree->itemAt(farEdge), row);
    }

    const auto point = QPoint(tree->viewport()->width() - 4, tree->visualItemRect(row).center().y());
    tree->clearSelection();
    const auto before = tree->viewport()->grab();
    QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier, point);
    QCOMPARE(tree->currentItem(), row);
    QVERIFY(row->isSelected());
    const auto after = tree->viewport()->grab();
    const auto pixel = point * after.devicePixelRatio();
    QVERIFY(after.toImage().pixelColor(pixel) != before.toImage().pixelColor(pixel));

    const auto name = row->text(0);
    row->setText(0, QString(180, 'W'));
    QTRY_VERIFY(tree->horizontalScrollBar()->maximum() > 0);
    QVERIFY(tree->columnWidth(0) > tree->viewport()->width());
    row->setText(0, name);
    QTRY_COMPARE(tree->columnWidth(0), tree->viewport()->width());
    QTRY_COMPARE(tree->horizontalScrollBar()->maximum(), 0);
}

void UiTest::navigationDoubleClickTogglesWithoutClosingItsSession_data() {
    QTest::addColumn<bool>("connectionNode");
    QTest::newRow("connection") << true;
    QTest::newRow("database") << false;
}

void UiTest::navigationDoubleClickTogglesWithoutClosingItsSession() {
    QFETCH(bool, connectionNode);
    QTemporaryDir directory;
    MainWindow window(withSqliteFixture(directory.path()));
    window.show();
    auto *navigation = window.findChild<NavigationPane *>("navigationPane");
    auto *tree = navigation->findChild<QTreeWidget *>("connectionTree");
    auto *service = window.findChild<quesail::QueryService *>();
    auto *connection = navigation->connectionItem("sqlite-fixture");
    auto *node = connection;
    if (!connectionNode) {
        connection->setExpanded(true);
        QTRY_COMPARE(connection->childCount(), 1);
        node = connection->child(0);
    }
    const auto isOpen = [&] {
        return connectionNode ? service->isConnected("sqlite-fixture")
                              : navigation->namespaceOpen(node);
    };
    const auto doubleClickNode = [&] {
        const auto point = tree->visualItemRect(node).center();
        QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier, point);
        QTest::mouseDClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier, point);
        QTest::mouseRelease(tree->viewport(), Qt::LeftButton, Qt::NoModifier, point);
    };

    QVERIFY(!node->isExpanded());
    doubleClickNode();
    QTRY_VERIFY(node->isExpanded());
    QTRY_VERIFY(node->childCount() > 0);
    QVERIFY(isOpen());
    const auto firstChild = navigation->indexFor(node->child(0));
    const auto sessions = service->sessionCount();
    QVERIFY(sessions > 0);
    QSignalSpy catalogResults(service, &quesail::QueryService::catalogCompleted);

    doubleClickNode();
    QTRY_VERIFY(!node->isExpanded());
    QVERIFY(firstChild.isValid());
    QVERIFY(isOpen());
    QCOMPARE(service->sessionCount(), sessions);

    doubleClickNode();
    QTRY_VERIFY(node->isExpanded());
    QCOMPARE(navigation->indexFor(node->child(0)), firstChild);
    QVERIFY(!service->catalogBusy());
    QCOMPARE(catalogResults.count(), 0);
}

void UiTest::navigationIconsKeepTheirArtworkAndDimWhenClosed() {
    QTemporaryDir directory;
    MainWindow window(withSqliteFixture(directory.path()));
    window.show();
    auto *navigation = window.findChild<NavigationPane *>("navigationPane");
    auto settings = ObjectNavigationSettings{};
    settings.showCounts = false;
    navigation->setObjectNavigationSettings(settings);
    auto *tree = navigation->findChild<QTreeWidget *>("connectionTree");
    auto *service = window.findChild<quesail::QueryService *>();
    auto *connection = navigation->connectionItem("sqlite-fixture");
    QVERIFY(connection);

    const auto paintRow = [&](QTreeWidgetItem *item, QAbstractItemDelegate* delegate) {
        QStyleOptionViewItem option;
        option.initFrom(tree);
        option.widget = tree;
        option.rect = QRect(0, 0, 200, 28);
        option.decorationSize = QSize(16, 16);
        option.state = QStyle::State_Enabled;
        QImage row(option.rect.size(), QImage::Format_RGB32);
        row.fill(Qt::white);
        {
            QPainter painter(&row);
            delegate->paint(&painter, option, navigation->indexFor(item));
        }
        return row;
    };
    const auto paintIcon = [&](QTreeWidgetItem *item) {
        return paintRow(item, tree->itemDelegate()).copy(0, 0, 24, 28);
    };
    const auto contrast = [](const QImage &icon) {
        int darkness = 0;
        for (int y = 0; y < icon.height(); ++y)
            for (int x = 0; x < icon.width(); ++x)
                darkness += 255 - qGray(icon.pixel(x, y));
        return darkness;
    };

    const auto sqliteIcon = QIcon(":/database-icons/sqlite.png").pixmap(16, 16).toImage();
    QCOMPARE(connection->icon(0).pixmap(16, 16).toImage(), sqliteIcon);
    const auto connectionIcon = connection->icon(0).cacheKey();
    const auto closedConnection = paintIcon(connection);
    navigation->openConnection(connection);
    QTRY_COMPARE(connection->childCount(), 1);
    QVERIFY(service->isConnected("sqlite-fixture"));
    QCOMPARE(connection->icon(0).cacheKey(), connectionIcon);
    const auto openConnection = paintIcon(connection);
    QVERIFY(contrast(closedConnection) > 0);
    QCOMPARE(contrast(closedConnection), contrast(openConnection));
    struct StandardNavDelegate final : quesail::ui::EnlargedItemIconDelegate { int targetIconTextGap() const override { return 6; } } standardDelegate;
    const auto standard = paintRow(connection, &standardDelegate);
    const auto navigationRow = paintRow(connection, tree->itemDelegate());
    QCOMPARE(navigationRow.copy(24, 0, 176, 28), standard.copy(24, 0, 176, 28));
    QStyleOptionViewItem geometry;
    geometry.widget = tree;
    geometry.decorationSize = QSize(16, 16);
    const auto index = navigation->indexFor(connection);
    QCOMPARE(tree->itemDelegate()->sizeHint(geometry, index),
             standardDelegate.sizeHint(geometry, index));

    auto *database = connection->child(0);
    const QIcon databaseGlyph(":/navigation-icons/database.png");
    QVERIFY(!databaseGlyph.pixmap(16, 16).isNull());
    QCOMPARE(database->icon(0).pixmap(16, 16).toImage(), databaseGlyph.pixmap(16, 16).toImage());
    const auto databaseIcon = database->icon(0).cacheKey();
    const auto closedDatabase = paintIcon(database);
    navigation->openDatabase(database);
    QTRY_VERIFY(navigation->namespaceOpen(database));
    QCOMPARE(database->icon(0).cacheKey(), databaseIcon);
    const QIcon tableGlyph(":/navigation-icons/table.png");
    QVERIFY(!tableGlyph.pixmap(16, 16).isNull());
    QCOMPARE(database->child(0)->icon(0).pixmap(16, 16).toImage(), tableGlyph.pixmap(16, 16).toImage());
    const auto openDatabase = paintIcon(database);
    QVERIFY(contrast(closedDatabase) > 0);
    QVERIFY(contrast(closedDatabase) < contrast(openDatabase));

    database->setExpanded(false);
    QCOMPARE(paintIcon(database), openDatabase);
    connection->setExpanded(false);
    QCOMPARE(paintIcon(connection), openConnection);

    navigation->clearNamespace(database);
    QCOMPARE(database->icon(0).cacheKey(), databaseIcon);
    QCOMPARE(paintIcon(database), closedDatabase);
    service->disconnectProfile("sqlite-fixture");
    QTRY_VERIFY(!service->isConnected("sqlite-fixture"));
    QCOMPARE(connection->icon(0).cacheKey(), connectionIcon);
    QCOMPARE(paintIcon(connection), closedConnection);
}

void UiTest::navigationObjectFolderOpensListOnDoubleClick() {
    QTemporaryDir directory;
    MainWindow window(withSqliteFixture(directory.path()));
    window.show();
    auto *navigation = window.findChild<NavigationPane *>("navigationPane");
    auto *tree = navigation->findChild<QTreeWidget *>("connectionTree");
    auto *tabs = window.findChild<QTabWidget *>("queryTabs");
    auto *initialTab = tabs->currentWidget();

    auto *connection = navigation->connectionItem("sqlite-fixture");
    connection->setExpanded(true);
    QTRY_COMPARE(connection->childCount(), 1);
    auto *database = connection->child(0);
    database->setExpanded(true);
    QTRY_COMPARE(database->childCount(), 5);
    auto *folder = navigation->findCatalogItem("sqlite-fixture", [](const auto &node) {
        return node.kind == "tables";
    });
    QVERIFY(folder);
    const auto clickFolder = [&] {
        QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier,
                          tree->visualItemRect(folder).center());
    };
    const auto doubleClickFolder = [&] {
        clickFolder();
        const auto point = tree->visualItemRect(folder).center();
        QTest::mouseDClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier, point);
        QTest::mouseRelease(tree->viewport(), Qt::LeftButton, Qt::NoModifier, point);
    };

    clickFolder();
    QCOMPARE(tree->currentItem(), folder);
    QVERIFY(!folder->isExpanded());
    QCOMPARE(tabs->currentWidget(), initialTab);

    doubleClickFolder();
    QTRY_VERIFY(folder->isExpanded());
    auto *objects = dynamic_cast<ObjectsPane *>(tabs->currentWidget());
    QVERIFY(objects);
    QCOMPARE(objects->folder.kind, QString("tables"));
    auto* list = objects->findChild<QTableView *>("objectList");
    QTRY_COMPARE(list->model()->rowCount(), 2);
    list->selectRow(0);
    objects->findChild<QTabWidget *>("objectInspectorTabs")->setCurrentIndex(1);
    auto* definition = objects->findChild<SqlReadOnlyView *>("objectDefinitionPreview");
    QTRY_VERIFY_WITH_TIMEOUT(definition->toPlainText().contains("CREATE TABLE", Qt::CaseInsensitive), 5000);

    tabs->setCurrentWidget(initialTab);
    doubleClickFolder();
    QTRY_VERIFY(!folder->isExpanded());
    QCOMPARE(tabs->currentWidget(), initialTab);

    doubleClickFolder();
    QTRY_VERIFY(folder->isExpanded());
    QCOMPARE(tabs->currentWidget(), static_cast<QWidget *>(objects));
}

void UiTest::objectBrowserSortsStatisticsAndIgnoresStaleDefinitions() {
    using namespace quesail;
    ObjectsPane pane;
    quesail::ui::applyTheme(&pane);
    pane.resize(1450, 480);
    ConnectionProfile profile;
    profile.id = "owned";
    profile.name = "测试连接";
    profile.driver = DatabaseKind::MySQL;
    CatalogNode folder;
    folder.database = "owned";
    folder.kind = "tables";
    folder.name = "表";
    pane.setContext(profile, folder);
    auto table = folder;
    table.kind = "table";
    table.name = table.object = "delivery_slots";
    table.tableProperties = {{"TABLE_ROWS", 2}, {"DATA_LENGTH", 16384},
                             {"ENGINE", "InnoDB"}, {"TABLE_COMMENT", "预约时段"},
                             {"CREATE_TIME", "2026-10-08 13:59:23"}, {"TABLE_COLLATION", "utf8mb4_0900_ai_ci"},
                             {"ROW_FORMAT", "Dynamic"}, {"INDEX_LENGTH", 32768}};
    auto large = table;
    large.name = large.object = "orders";
    large.tableProperties["TABLE_ROWS"] = 100;
    large.tableProperties["DATA_LENGTH"] = 98304;
    large.tableProperties["TABLE_COMMENT"] = "订单归档";
    pane.setNodes({large, table}, true);
    pane.show();
    auto *list = pane.findChild<QTableView *>("objectList");
    auto *filter = pane.findChild<QLineEdit *>("objectListFilter");
    auto *inspector = pane.findChild<QTabWidget *>("objectInspectorTabs");
    auto *definition = pane.findChild<SqlReadOnlyView *>("objectDefinitionPreview");
    list->sortByColumn(1, Qt::AscendingOrder);
    QCOMPARE(list->model()->index(0, 0).data().toString(), table.name);
    list->sortByColumn(2, Qt::AscendingOrder);
    QCOMPARE(list->model()->index(0, 0).data().toString(), table.name);
    filter->setText("订单归档");
    QCOMPARE(list->model()->rowCount(), 1);
    QCOMPARE(list->model()->index(0, 0).data().toString(), large.name);
    filter->clear();

    QSignalSpy requests(&pane, &ObjectsPane::detailsRequested);
    list->selectRow(0);
    QCOMPARE(pane.findChild<QLabel *>("objectInspectorName")->text(), table.name);
    const auto statisticsVisible = [&pane] {
        const auto labels = pane.findChildren<QLabel *>("objectPropertyValue");
        return std::any_of(labels.cbegin(), labels.cend(), [](QLabel *label) {
            return label->isVisible() && label->text() == "Dynamic";
        });
    };
    QTRY_VERIFY(statisticsVisible());
    const auto image = qEnvironmentVariable("QUESAIL_TEST_OBJECT_BROWSER_SCREENSHOT");
    if (!image.isEmpty()) QVERIFY(pane.grab().save(image));
    QCOMPARE(requests.count(), 0);
    inspector->setCurrentIndex(1);
    QTRY_COMPARE(requests.count(), 1);
    list->selectRow(1);
    CatalogObjectDetails reply;
    reply.sql = "CREATE TABLE delivery_slots (id INT);";
    pane.showDetails(requests.at(0).at(1).toString(), reply);
    QVERIFY(definition->toPlainText().isEmpty());
    QTRY_COMPARE(requests.count(), 2);
    reply.sql = "CREATE TABLE orders (id INT);";
    pane.showDetails(requests.at(1).at(1).toString(), reply);
    QCOMPARE(definition->toPlainText(), reply.sql);
    QCOMPARE(pane.findChild<QLabel *>("objectInspectorName")->text(), large.name);
}

void UiTest::connectionGroupRefreshUpdatesLoadedMembersOnly() {
    using namespace quesail;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    ConnectionProfile first;
    first.id = "first";
    first.name = "First loaded";
    first.groupId = "group-a";
    first.database = quesail::test::sqliteFixture(directory.path());
    auto second = first;
    second.id = "second";
    second.name = "Second loaded";
    auto closed = first;
    closed.id = "closed";
    closed.name = "Closed";
    auto other = first;
    other.id = "other";
    other.name = "Other group";
    other.groupId = "group-b";
    ProfileStore(localStorePath(directory.path())).saveWorkspace(
        {{first, second, closed, other}, {{"group-a", "Fixtures"}, {"group-b", "Other"}}});

    MainWindow window(withSqliteFixture(directory.path()));
    window.show();
    auto *navigation = window.findChild<NavigationPane *>();
    auto *tree = window.findChild<QTreeWidget *>("connectionTree");
    auto *service = window.findChild<QueryService *>();
    QVERIFY(navigation && tree && service);
    const auto tableFolder = [&](const QString &id) {
        return navigation->findCatalogItem(id, [](const auto &node) { return node.kind == "tables"; });
    };
    for (const auto &id : {first.id, second.id, other.id}) {
        auto *root = navigation->connectionItem(id);
        QVERIFY(root);
        root->setExpanded(true);
        QTRY_COMPARE(root->childCount(), 1);
        root->child(0)->setExpanded(true);
        QTRY_VERIFY(tableFolder(id));
        tableFolder(id)->setExpanded(true);
        QTRY_VERIFY(tableFolder(id)->childCount() > 0);
    }
    auto db = connectDatabase(first);
    const auto created = db->execute("CREATE TABLE group_refresh_fixture (id INTEGER)", {}, cancellation());
    QVERIFY2(created.error.isEmpty(), qPrintable(created.error));
    const auto containsTable = [&](const QString &id) {
        return navigation->findCatalogItem(id, [](const auto &node) {
            return node.kind == "table" && node.name == "group_refresh_fixture";
        });
    };
    QVERIFY(!containsTable(first.id) && !containsTable(second.id) && !containsTable(other.id));

    auto *group = navigation->connectionItem(first.id)->parent();
    bool invoked = false;
    QTimer::singleShot(20, &window, [&] {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        if (!menu)
            return;
        for (auto *action : menu->actions()) {
            if (action->text() == "刷新" && action->isEnabled()) {
                action->trigger();
                invoked = true;
                break;
            }
        }
        menu->close();
    });
    navigation->showContextMenu(group, tree->viewport()->mapToGlobal(tree->visualItemRect(group).center()));
    QVERIFY(invoked);
    QTRY_VERIFY(containsTable(first.id) && containsTable(second.id));
    QCOMPARE(tree->currentItem(), group);
    QVERIFY(!containsTable(other.id));
    QVERIFY(!service->isConnected(closed.id));
}

void UiTest::navigationSearchUsesCacheForOpenAndClosedConnectionsAndLocatesColumns() {
    using namespace quesail;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto path = localStorePath(directory.path());
    ConnectionProfile opened, closed;
    opened.id = "owned-open";
    opened.name = "Open fixture";
    opened.database = quesail::test::sqliteFixture(directory.path());
    opened.groupId = "navigation-group";
    closed = opened;
    closed.id = "owned-closed";
    closed.name = "Closed fixture";
    ProfileStore(path).saveWorkspace({{opened, closed}, {{opened.groupId, "Fixtures"}}});
    {
        MetadataStore cache(path);
        for (const auto &profile : {opened, closed}) {
            MetadataSnapshot snapshot;
            snapshot.profileId = profile.id;
            snapshot.identity = metadataIdentity(profile);
            snapshot.key = metadataKey(profile, profile.database, "main");
            snapshot.database = profile.database;
            snapshot.schema = "main";
            snapshot.driver = profile.driver;
            snapshot.refreshedMs = QDateTime::currentMSecsSinceEpoch();
            MetadataObject orders;
            orders.key = orders.name = "orders";
            orders.database = profile.database;
            orders.schema = "main";
            orders.kind = "table";
            orders.columns = {{"order_no", "TEXT"}};
            snapshot.objects = {orders};
            cache.replace(snapshot);
        }
        CatalogNode scope;
        scope.database = scope.schema = "main";
        const QJsonObject settings{{NavigationPane::tableSettingsKey(closed.id, scope),
            QJsonObject{{"groups", QJsonArray{"Sales"}}, {"members", QJsonObject{{"orders", "Sales"}}}}}};
        LocalStore(path).putDocument("table-views", QJsonDocument(settings).toJson());
    }

    MainWindow window(withSqliteFixture(directory.path()));
    window.show();
    auto *navigation = window.findChild<NavigationPane *>();
    auto *service = window.findChild<QueryService *>();
    auto *tree = window.findChild<QTreeWidget *>("connectionTree");
    auto *results = window.findChild<QTreeWidget *>("cachedNavigationResults");
    auto *search = window.findChild<QLineEdit *>("connectionSearch");
    auto *searchBar = window.findChild<QFrame *>("navigationSearchBar");
    auto *searchOptions = window.findChild<QToolButton *>("navSearchOptions");
    auto *title = window.findChild<QLabel *>("cachedNavigationResultsTitle");
    QVERIFY(navigation && service && tree && results && search && searchBar && searchOptions && title);
    QVERIFY(searchBar->isAncestorOf(search) && searchBar->isAncestorOf(searchOptions));
    QCOMPARE(window.findChild<QToolButton *>("locateNavigationItem"), nullptr);
    auto *openRoot = navigation->connectionItem(opened.id);
    auto *closedRoot = navigation->connectionItem(closed.id);
    QVERIFY(openRoot && closedRoot);
    openRoot->parent()->setExpanded(true);
    openRoot->setExpanded(true);
    QTRY_COMPARE(openRoot->childCount(), 1);
    QVERIFY(service->isConnected(opened.id));
    auto *database = openRoot->child(0);
    database->setExpanded(true);
    QTRY_VERIFY(database->childCount() > 0);
    auto *folder = navigation->findCatalogItem(opened.id, [](const auto &n) { return n.kind == "tables"; });
    QVERIFY(folder);
    folder->setExpanded(true);
    QTRY_VERIFY(folder->childCount() > 0);
    auto *orders = navigation->findCatalogItem(opened.id, [](const auto &n) {
        return n.kind == "table" && n.name == "orders";
    });
    QVERIFY(orders);
    tree->collapseAll();

    const auto childNamed = [](QTreeWidgetItem *parent, const QString &name) -> QTreeWidgetItem * {
        if (!parent)
            return nullptr;
        for (int i = 0; i < parent->childCount(); ++i)
            if (parent->child(i)->text(0) == name)
                return parent->child(i);
        return nullptr;
    };
    QSignalSpy catalog(service, &QueryService::catalogCompleted);
    search->setText("nonexistent_cached_object");
    QTRY_COMPARE(title->text(), QString("缓存中没有匹配的对象"));
    QCOMPARE(results->topLevelItemCount(), 0);
    QCOMPARE(catalog.count(), 0);
    search->setText("order");
    QTRY_VERIFY(childNamed(results->invisibleRootItem(), "Fixtures"));
    auto *group = childNamed(results->invisibleRootItem(), "Fixtures");
    QVERIFY(group);
    QCOMPARE(group->childCount(), 2);
    auto *openBranch = childNamed(group, opened.name);
    auto *closedBranch = childNamed(group, closed.name);
    auto *openOrders = childNamed(childNamed(childNamed(openBranch, "main"), "表"), "orders");
    auto *closedGroup = childNamed(childNamed(childNamed(closedBranch, "main"), "表"), "Sales");
    auto *closedOrders = childNamed(closedGroup, "orders");
    QVERIFY(openOrders && closedOrders);
    QVERIFY(childNamed(childNamed(openOrders, "字段"), "order_no"));
    QVERIFY(childNamed(childNamed(closedOrders, "字段"), "order_no"));
    QVERIFY(!tree->isVisible());
    QVERIFY(!service->isConnected(closed.id));
    QVERIFY(!openRoot->isExpanded());
    QCOMPARE(catalog.count(), 0);

    results->scrollToItem(openOrders);
    const auto openPoint = results->visualItemRect(openOrders).center();
    QTest::mouseClick(results->viewport(), Qt::LeftButton, Qt::NoModifier, openPoint);
    QTest::mouseDClick(results->viewport(), Qt::LeftButton, Qt::NoModifier, openPoint);
    QTest::mouseRelease(results->viewport(), Qt::LeftButton, Qt::NoModifier, openPoint);
    QTRY_COMPARE(tree->currentItem(), orders);
    QVERIFY(openRoot->isExpanded() && database->isExpanded() && folder->isExpanded());
    QCOMPARE(catalog.count(), 0);

    search->setText("order_no");
    QTRY_VERIFY(childNamed(results->invisibleRootItem(), "Fixtures"));
    closedBranch = childNamed(childNamed(results->invisibleRootItem(), "Fixtures"), closed.name);
    closedGroup = childNamed(childNamed(childNamed(closedBranch, "main"), "表"), "Sales");
    auto *field = childNamed(childNamed(childNamed(closedGroup, "orders"), "字段"), "order_no");
    QVERIFY(field);
    results->scrollToItem(field);
    const auto point = results->visualItemRect(field).center();
    QTest::mouseClick(results->viewport(), Qt::LeftButton, Qt::NoModifier, point);
    QTest::mouseDClick(results->viewport(), Qt::LeftButton, Qt::NoModifier, point);
    QTest::mouseRelease(results->viewport(), Qt::LeftButton, Qt::NoModifier, point);
    const auto targetSelected = [&] {
        auto *item = tree->currentItem();
        if (!item || item->data(0, Qt::UserRole).toString() != closed.id)
            return false;
        const auto node = item->data(0, Qt::UserRole+2).value<CatalogNode>();
        return node.kind == "column" && node.name == "order_no";
    };
    QTRY_VERIFY_WITH_TIMEOUT(targetSelected(), 5000);
    QVERIFY(service->isConnected(closed.id));
    QVERIFY(search->text().isEmpty());
    QVERIFY(tree->isVisible());
    for (auto *parent = tree->currentItem()->parent(); parent; parent = parent->parent())
        QVERIFY(parent->isExpanded());
    QVERIFY(catalog.count() >= 5);
}

void UiTest::navigationSearchRebuildsCachedDatabaseAndSchemaPathWithoutConnecting() {
    using namespace quesail;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto path = localStorePath(directory.path());
    ConnectionProfile offline;
    offline.id = "offline-navigation";
    offline.name = "Offline fixture";
    offline.driver = DatabaseKind::PostgreSQL;
    offline.database = "owned";
    ProfileStore(path).save({offline});

    MetadataSnapshot snapshot;
    snapshot.profileId = offline.id;
    snapshot.identity = metadataIdentity(offline);
    snapshot.database = offline.database;
    snapshot.schema = "public";
    snapshot.driver = offline.driver;
    snapshot.key = metadataKey(offline, snapshot.database, snapshot.schema);
    snapshot.refreshedMs = QDateTime::currentMSecsSinceEpoch() - 2 * MetadataSnapshot::ttlMs;
    MetadataObject table;
    table.key = table.name = "offline_marker_offline_marker";
    table.kind = "table";
    table.database = snapshot.database;
    table.schema = snapshot.schema;
    table.columns.push_back({"offline_marker_id", "integer"});
    snapshot.objects.push_back(table);
    { MetadataStore cache(path); cache.replace(snapshot); }

    MainWindow window(withSqliteFixture(directory.path()));
    window.show();
    auto *service = window.findChild<QueryService *>();
    auto *search = window.findChild<QLineEdit *>("connectionSearch");
    auto *results = window.findChild<QTreeWidget *>("cachedNavigationResults");
    auto *resultsTitle = window.findChild<QLabel *>("cachedNavigationResultsTitle");
    QVERIFY(search && service && results && resultsTitle);
    QSignalSpy catalog(service, &QueryService::catalogCompleted);
    search->setText("OFFLINE_MARKER");
    QTRY_COMPARE(results->topLevelItemCount(), 1);
    auto *item = results->topLevelItem(0);
    QTreeWidgetItem *matchedTable = nullptr;
    const auto highlights = [](const QTreeWidgetItem *row) {
        return row->data(0, Qt::UserRole + 1).toList();
    };
    for (const auto &name : QStringList{offline.name, "owned", "public", "表", table.name, "字段"}) {
        QCOMPARE(item->text(0), name);
        if (name == table.name)
            matchedTable = item;
        else
            QVERIFY(highlights(item).isEmpty());
        QCOMPARE(item->childCount(), 1);
        item = item->child(0);
    }
    QCOMPARE(item->text(0), QString("offline_marker_id"));
    QVERIFY(matchedTable);
    QCOMPARE(highlights(matchedTable), QVariantList({QPoint(0, 14), QPoint(15, 14)}));
    QCOMPARE(highlights(item), QVariantList({QPoint(0, 14)}));

    const auto spec = quesail::activeThemeSpec(); const auto pal = quesail::ui::searchHighlightPalette();
    const auto matchOver = [&](const QColor &bg) { const qreal a = pal.matchBg.alphaF();
        return QColor(qRound(pal.matchBg.red() * a + bg.red() * (1 - a)), qRound(pal.matchBg.green() * a + bg.green() * (1 - a)), qRound(pal.matchBg.blue() * a + bg.blue() * (1 - a))); };
    const QColor expected[] = {matchOver(QColor(spec.colors.bgSurface)), matchOver(QColor(spec.colors.bgSubtle)), matchOver(QColor(spec.colors.accentSoft)), matchOver(QColor(spec.colors.bgSelected))};
    const auto hasHighlightBackground = [&](QTreeWidgetItem *row) {
        results->scrollToItem(row); const auto rect = results->visualItemRect(row); if (rect.isEmpty()) return false;
        const auto pixels = results->viewport()->grab(rect).toImage();
        for (int y = 0; y < pixels.height(); ++y) { int run = 0; for (int x = 0; x < pixels.width(); ++x) {
            const auto c = pixels.pixelColor(x, y); bool hit = false;
            for (const auto &e : expected) if (qAbs(c.red() - e.red()) <= 5 && qAbs(c.green() - e.green()) <= 5 && qAbs(c.blue() - e.blue()) <= 5) { hit = true; break; }
            if (hit) { if (++run >= 6) return true; } else run = 0; } } return false; };
    QTRY_VERIFY(hasHighlightBackground(matchedTable));
    QTRY_VERIFY(hasHighlightBackground(item));
    QVERIFY(!hasHighlightBackground(item->parent()));
    QVERIFY(!service->isConnected(offline.id));
    QCOMPARE(catalog.count(), 0);
    { MetadataStore cache(path); cache.invalidate(offline.id); }
    search->setText("offline_marker");
    QTRY_COMPARE(resultsTitle->text(), QString("缓存中没有匹配的对象"));
    QCOMPARE(results->topLevelItemCount(), 0);
    QCOMPARE(catalog.count(), 0);
}

void UiTest::closingConnectionKeepsOtherNavigationInteractive() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto database = quesail::test::sqliteFixture(dir.path());
    quesail::ProfileStore store(quesail::localStorePath(dir.path()));
    QVector<quesail::ConnectionProfile> profiles;
    for (auto name : {"owned-first", "owned-second", "owned-third"}) {
        quesail::ConnectionProfile profile;
        profile.id = profile.name = name;
        profile.database = database;
        profiles << profile;
    }
    store.save(profiles);

    MainWindow window(withSqliteFixture(dir.path()));
    window.show();
    window.activateWindow();
    auto* tree = window.findChild<QTreeWidget*>("connectionTree");
    auto* service = window.findChild<quesail::QueryService*>();
    auto* tabs = window.findChild<QTabWidget*>("queryTabs");
    auto* query = qobject_cast<QueryPane*>(tabs->currentWidget());
    QVERIFY(query);
    const auto byId = [&](const QString& id) -> QTreeWidgetItem* {
        for (int i = 0; i < tree->topLevelItemCount(); ++i)
            if (auto* root = tree->topLevelItem(i); root->data(0,Qt::UserRole).toString() == id)
                return root;
        return nullptr;
    };
    auto* first = byId("owned-first");
    auto* second = byId("owned-second");
    auto* third = byId("owned-third");
    QVERIFY(first && second && third);
    first->setExpanded(true);
    QTRY_VERIFY(service->isConnected("owned-first"));
    QTRY_COMPARE(first->childCount(),1);

    query->connection->setCurrentIndex(query->connection->findData("owned-first"));
    query->editor->setPlainText("SELECT 42;");
    QSignalSpy executed(&window,&MainWindow::queryFinished);
    window.runCurrent();
    QTRY_COMPARE(executed.count(),1);

    tree->setCurrentItem(first);
    auto* close = window.findChild<QAction*>("menuCloseConnection");
    QVERIFY(close->isEnabled());
    bool menuSelected = false;
    bool confirmed = false;
    QTimer menuDriver;
    connect(&menuDriver,&QTimer::timeout,&window,[&] {
        if (auto* box = qobject_cast<quesail::ui::MessageDialog*>(QApplication::activeModalWidget())) {
            confirmed = true;
            box->button(QMessageBox::Yes)->click();
        } else if (auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget()); menu && !menuSelected) {
            for (auto* action : menu->actions()) {
                if (action->text() != close->text()) continue;
                menuSelected = true;
                QTest::mouseClick(menu,Qt::LeftButton,Qt::NoModifier,menu->actionGeometry(action).center());
                return;
            }
            menu->close();
        }
    });
    menuDriver.start(10);
    if (QGuiApplication::platformName() == "offscreen") {
        QTest::mouseClick(tree->viewport(),Qt::RightButton,Qt::NoModifier,tree->visualItemRect(first).center());
        QTRY_VERIFY(menuSelected);
    } else {
        close->trigger();
    }
    QTRY_VERIFY(confirmed);
    menuDriver.stop();
    QTRY_VERIFY(!first->isExpanded() && !service->isConnected("owned-first")); QCOMPARE(first->childCount(), 1);

    second->setExpanded(true);
    third->setExpanded(true);
    QTRY_COMPARE(second->childCount(),1);
    QTRY_COMPARE(third->childCount(),1);
    QVERIFY(!service->isConnected("owned-first"));
    QCOMPARE(query->editor->toPlainText(),QString("SELECT 42;"));
    QCOMPARE(tabs->currentWidget(),query);

    const auto row = tree->visualItemRect(third);
    const QPoint arrow(row.left() - tree->indentation()/2,row.center().y());
    const auto clickArrow = [&] {
        QTest::mouseClick(window.windowHandle(),Qt::LeftButton,Qt::NoModifier,
                          tree->viewport()->mapTo(&window,arrow));
    };
    clickArrow();
    QVERIFY(!third->isExpanded());
    clickArrow();
    QVERIFY(third->isExpanded());

    first->setExpanded(true);
    QTRY_COMPARE(first->childCount(),1);
}

void UiTest::committedEditorDdlReconcilesLoadedTreeWithoutReopeningBranches() {
    QTemporaryDir dir;
    MainWindow window(withSqliteFixture(dir.path()));
    window.show();
    auto* tabs=window.findChild<QTabWidget*>("queryTabs");
    auto* query=dynamic_cast<QueryPane*>(tabs->currentWidget());
    QVERIFY(query);
    auto* tree=window.findChild<QTreeWidget*>("connectionTree");
    QSignalSpy executed(window.findChild<quesail::QueryService*>(),&quesail::QueryService::completed);
    QTimer confirmDdl;
    connect(&confirmDdl, &QTimer::timeout, &window, [&] {
        if (auto* dialog = window.findChild<quesail::ui::MessageDialog*>("confirmQuerySafety"); dialog && dialog->isVisible())
            dialog->findChild<QPushButton*>("executeRiskySql")->click();
    });
    confirmDdl.start(10);
    auto run=[&](const QString& sql) {
        const int before=executed.count();
        query->editor->setPlainText(sql);
        QTRY_VERIFY(query->run->isEnabled());
        query->run->click();
        QTRY_COMPARE(executed.count(),before+1);
        const auto result=executed.last().front().value<quesail::QueryOutcome>();
        QVERIFY2(result.result.error.isEmpty(),qPrintable(result.result.error));
    };
    run("CREATE TABLE owned_drop_a(id INTEGER); CREATE TABLE owned_drop_b(id INTEGER);");
    auto* root=tree->topLevelItem(0);
    root->setExpanded(true);
    QTRY_COMPARE(root->childCount(),1);
    auto* database=root->child(0);
    database->setExpanded(true);
    QTRY_VERIFY(database->childCount()>0);
    auto* folder=database->child(0);
    folder->setExpanded(true);
    const auto lookup=[&](const QString& name)->QTreeWidgetItem* {
        for(int i=0;i<folder->childCount();++i)if(folder->child(i)->text(0)==name)return folder->child(i);
        return nullptr;
    };
    QTRY_VERIFY(lookup("owned_drop_a") && lookup("owned_drop_b"));
    const QPersistentModelIndex retained=tree->indexFromItem(lookup("owned_drop_b"));
    folder->setExpanded(false);
    run("DROP TABLE owned_drop_a;");
    QTRY_VERIFY(!lookup("owned_drop_a"));
    QVERIFY(!folder->isExpanded());
    QVERIFY(retained.isValid());
    QCOMPARE(tree->itemFromIndex(retained),lookup("owned_drop_b"));

    run("BEGIN; DROP TABLE owned_drop_b;");
    QVERIFY(!executed.last().front().value<quesail::QueryOutcome>().catalogChanged);
    QVERIFY(lookup("owned_drop_b"));
    run("ROLLBACK;");
    QVERIFY(!executed.last().front().value<quesail::QueryOutcome>().catalogChanged);
    QVERIFY(lookup("owned_drop_b"));
    run("BEGIN; DROP TABLE owned_drop_b; COMMIT;");
    QVERIFY(executed.last().front().value<quesail::QueryOutcome>().catalogChanged);
    QTRY_VERIFY(!lookup("owned_drop_b"));
    QVERIFY(!retained.isValid());
    QVERIFY(!folder->isExpanded());
}

void UiTest::dangerousWritesWarnPreviewAndCancelBeforeExecution() {
    using namespace quesail;
    QTemporaryDir directory;
    ConnectionProfile profile;
    profile.id = "owned-write-review";
    profile.name = "Write review fixture";
    profile.database = quesail::test::sqliteFixture(directory.path());
    ProfileStore(localStorePath(directory.path())).save({profile});
    auto db = connectDatabase(profile);
    const auto token = cancellation();
    QVERIFY(db->execute("CREATE TABLE owned_guard(id INTEGER PRIMARY KEY, status INTEGER)", {}, token).error.isEmpty());
    QVERIFY(db->execute("INSERT INTO owned_guard VALUES (1,1),(2,1),(3,1)", {}, token).error.isEmpty());

    auto settings = loadApplicationSettings(localStorePath(directory.path()));
    settings.querySafety.previewWhileEditing = true;
    settings.querySafety.timeoutMs = 1500;
    saveApplicationSettings(localStorePath(directory.path()), settings);
    QCOMPARE(loadApplicationSettings(localStorePath(directory.path())).querySafety.timeoutMs, 1500);
    MainWindow window(withSqliteFixture(directory.path()));
    window.show();
    auto* pane = qobject_cast<QueryPane*>(window.findChild<QTabWidget*>("queryTabs")->currentWidget());
    QVERIFY(pane);
    QSignalSpy completed(window.findChild<QueryService*>(), &QueryService::completed);
    pane->editor->setPlainText("SELECT id FROM owned_guard");
    pane->run->click();
    QTRY_COMPARE(completed.size(), 1);

    pane->editor->setPlainText("DELETE FROM owned_guard");
    QTRY_VERIFY(pane->editor->diagnosticAtPosition(0).contains("缺少筛选条件"));
    pane->editor->setFocus();
    pane->editor->setPlainText("SELECT 1;\nDELETE FROM owned_guard WHERE status = 1");
    pane->editor->moveCursor(QTextCursor::End);
    QTRY_VERIFY_WITH_TIMEOUT(pane->editor->diagnosticAtPosition(10).contains("3 条 / 共 3 条"), 5000);

    QString review;
    bool accept = false;
    QTimer responder;
    connect(&responder, &QTimer::timeout, &window, [&] {
        if (auto* dialog = window.findChild<quesail::ui::MessageDialog*>("confirmQuerySafety"); dialog && dialog->isVisible()) {
            review = dialog->detailedText();
            auto* button = accept ? dialog->findChild<QPushButton*>("executeRiskySql") :
                                    dialog->button(QMessageBox::Cancel);
            button->click();
        }
    });
    responder.start(10);
    pane->editor->setPlainText("DELETE FROM owned_guard WHERE status = 1");
    pane->run->click();
    QTRY_VERIFY_WITH_TIMEOUT(review.contains("3 条 / 共 3 条"), 5000);
    QCOMPARE(completed.size(), 1);
    const auto messages = pane->messages->toPlainText();
    QVERIFY(messages.contains("执行前预查 · 第 1 条 · 匹配行数"));
    QVERIFY(messages.contains("执行前预查 · 第 1 条 · 目标总行数"));
    QVERIFY(messages.contains("SELECT COUNT(*) FROM (SELECT 1 AS quesail_row FROM owned_guard"));
    QVERIFY(!messages.contains("DELETE FROM owned_guard"));
    QCOMPARE(db->execute("SELECT COUNT(*) FROM owned_guard", {}, token).rows.front().front().toInt(), 3);
    accept = true;
    pane->run->click();
    QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 2, 5000);
    QVERIFY(pane->messages->toPlainText().contains("DELETE FROM owned_guard WHERE status = 1"));
    QCOMPARE(db->execute("SELECT COUNT(*) FROM owned_guard", {}, token).rows.front().front().toInt(), 0);

    // Safe predicates that cannot be measured (e.g. no read permission)
    // proceed unless the optional unmeasured confirmation is enabled.
    pane->editor->setPlainText("UPDATE owned_guard SET status=2 WHERE ABS(id) = 1");
    review.clear();
    pane->run->click();
    QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 3, 3000);
    QVERIFY(review.isEmpty());
}

void UiTest::oracleParseOffsetNavigatesWithinFailedStatement() {
    using namespace quesail;
    QueryPane pane({}, WorkspaceTabKind::Query);
    ConnectionProfile profile;
    profile.driver = DatabaseKind::Oracle;
    const QString prefix = "-- 文😀\n", first = "SELECT 42 FROM dual;";
    const QString query = "\n  CREATE VIEW v AS SELECT '订单😀' AS title " + QString(3000, ' ') +
                          "\nFROM \"Ops\".\"Order Detail\"";
    pane.editor->setPlainText(prefix + first + query);
    auto *doc = pane.editor->document();
    QueryMessageSource source{doc,doc->revision(),int(prefix.size()),int(first.size()+query.size())};
    QueryOutcome failure;
    failure.failedStatement = 1;
    failure.statementTrace = {{0,0,int(first.size()),first},
                              {1,int(first.size()+3),source.length,queryTraceText(query)}};
    const int offset = int(query.toUtf8().indexOf("\"Order Detail\""));
    const auto show = [&](const QString &error) {
        pane.messages->clear(); failure.result.error = error;
        pane.applyOutcome(failure,QueryPane::resultSummary(failure.result),&profile,source);
        auto *list = pane.messages->findChild<QListView *>("queryMessagesList"); int count = 0;
        if (list) for (int i = 0; i < list->model()->rowCount(); ++i) if (list->model()->index(i, 0).data(Qt::ToolTipRole).toString().contains("点击定位")) ++count;
        return count;
    };
    for (const auto &suffix : {QString("error occur at position: %1"), QString("[OCI offset=%1]")}) {
        QCOMPARE(show("ORA-00942: table or view does not exist\n"+suffix.arg(offset)),3);
        auto *list = pane.messages->findChild<QListView *>("queryMessagesList"); QVERIFY(list);
        int row = -1; for (int i = list->model()->rowCount() - 1; i >= 0; --i) { const auto idx = list->model()->index(i, 0); if (idx.data().toString().contains("ORA-00942") && idx.data(Qt::ToolTipRole).toString().contains("点击定位")) { row = i; break; } }
        QVERIFY(row >= 0); list->setCurrentIndex(list->model()->index(row, 0)); QTest::keyClick(list, Qt::Key_Return);
        QCOMPARE(pane.editor->textCursor().selectedText(), QString("\"Ops\".\"Order Detail\""));
    }
    QCOMPARE(show("ORA-00942: table or view does not exist"),2);
    failure.statementTrace.last().sql = "SELECT ? FROM other_table";
    QCOMPARE(show(QString("ORA-00942: [OCI offset=%1]").arg(offset)),2);
    failure.statementTrace.last().sql = queryTraceText(query);
    failure.failedStatement = 0;
    QCOMPARE(show(QString("ORA-00942: [OCI offset=%1]").arg(offset)),2);
    failure.failedStatement = 1;
    QCOMPARE(show("ORA-00942: [OCI offset=99999999999999]"),2);
    QCOMPARE(show("ORA-00942: [OCI offset=0]"),2);
    QCOMPARE(show("ORA-00942: [OCI offset="+QString::number(query.toUtf8().indexOf("订单"))+"]"),2);
    profile.driver = DatabaseKind::PostgreSQL;
    QCOMPARE(show(QString("ORA-00942: [OCI offset=%1]").arg(offset)),2);
    profile.driver = DatabaseKind::Oracle;
    pane.editor->insertPlainText("edited");
    QCOMPARE(show(QString("ORA-00942: [OCI offset=%1]").arg(offset)),2);
}

void UiTest::sqlMessagesShowSubmittedTextAndLocateSelection() {
    using namespace quesail;
    QTemporaryDir directory;
    MainWindow window(withSqliteFixture(directory.path()));
    window.show();
    auto* pane = qobject_cast<QueryPane*>(window.findChild<QTabWidget*>("queryTabs")->currentWidget());
    QVERIFY(pane);
    const auto first = QString::fromUtf8("SELECT '中文😀' AS marker;\n");
    const auto longStatement = QString("SELECT '") + QString(2500, QChar('x')) + "TAIL_SENTINEL' AS value";
    pane->editor->setPlainText(first + longStatement);
    QTextCursor selection(pane->editor->document()); selection.setPosition(int(first.size())); selection.movePosition(QTextCursor::End, QTextCursor::KeepAnchor); pane->editor->setTextCursor(selection);
    QSignalSpy completed(window.findChild<QueryService*>(), &QueryService::completed);
    pane->run->click();
    QTRY_COMPARE(completed.size(), 1);
    const auto output = pane->messages->toPlainText();
    QVERIFY(output.contains("执行 SQL · 第 1 条") && output.contains("第 2 行") && !output.contains("定位 SQL"));
    for (const char *n : {"queryMessagesFindBtn", "queryMessagesCopyBtn", "queryMessagesClearBtn"}) { auto *b = pane->messages->findChild<QToolButton *>(QString::fromLatin1(n)); QVERIFY(b && b->property("iconOnly").toBool() && b->iconSize() == QSize(16, 16)); }
    QVERIFY(output.contains("显示已截断"));
    QVERIFY(!output.contains("TAIL_SENTINEL"));
    QVERIFY(!output.contains("AS marker"));
    pane->resultTabs->setCurrentWidget(pane->messages);
    pane->editor->setTextCursor(QTextCursor(pane->editor->document()));
    auto *list = pane->messages->findChild<QListView *>("queryMessagesList"); QVERIFY(list);
    list->setCurrentIndex(list->model()->index(0, 0)); QTest::keyClick(list, Qt::Key_Return);
    QCOMPARE(pane->editor->textCursor().selectionStart(), int(first.size()));
    QCOMPARE(pane->editor->textCursor().selectedText(), longStatement);

    pane->editor->setPlainText(first + "SELECT 27 AS second");
    auto atSecond = pane->editor->textCursor();
    atSecond.movePosition(QTextCursor::End);
    pane->editor->setTextCursor(atSecond);
    pane->runStatement->click();
    QTRY_COMPARE(completed.size(), 2);
    QVERIFY(pane->messages->toPlainText().contains("SELECT 27 AS second"));
    int lastRow = 0; for (int i = 0; i < list->model()->rowCount(); ++i) if (list->model()->index(i, 0).data(Qt::ToolTipRole).toString().contains("点击定位")) lastRow = i;
    pane->resultTabs->setCurrentWidget(pane->messages);
    list->setCurrentIndex(list->model()->index(lastRow, 0)); QTest::keyClick(list, Qt::Key_Return);
    QCOMPARE(pane->editor->textCursor().selectedText(), QString("SELECT 27 AS second"));

    pane->editor->setPlainText("SELECT 1");
    QTest::keyClick(list, Qt::Key_Return);
    QVERIFY(!pane->editor->textCursor().hasSelection());
}

void UiTest::workspaceTabsFoldByRecencyAndKeepTheirWidgets() {
    quesail::ui::WorkspaceTabs tabs;
    quesail::ui::applyTheme(&tabs);
    QList<QLineEdit*> pages;
    for (int i = 0; i < 12; ++i) {
        auto* page = new QLineEdit(QString("draft %1").arg(i));
        tabs.insertWorkspace(page, {}, QString("query_long_%1.sql").arg(i));
        tabs.setCurrentWidget(page);
        pages.append(page);
    }
    tabs.resize(580, 320);
    tabs.show();
    QTRY_VERIFY(!tabs.isTabVisible(0));
    QVERIFY(tabs.isTabVisible(11));
    QCOMPARE(tabs.count(), 12);

    tabs.setPinned(6, true);
    QTRY_COMPARE(tabs.widget(0), pages[6]);
    QCOMPARE(tabs.tabText(0), QString("query_long_6.sql"));
    QVERIFY(tabs.tabBar()->tabText(0).isEmpty());
    QVERIFY(tabs.isTabVisible(0));
    QSignalSpy closed(&tabs, &QTabWidget::tabCloseRequested);
    QTest::mouseClick(tabs.tabBar(), Qt::MiddleButton, Qt::NoModifier, tabs.tabBar()->tabRect(0).center());
    QVERIFY(closed.isEmpty());

    tabs.showTabPicker();
    auto* search = tabs.findChild<QLineEdit*>("workspaceTabSearch");
    auto* choices = tabs.findChild<QTreeWidget*>("workspaceTabChoices");
    QVERIFY(search && choices);
    QCOMPARE(choices->topLevelItemCount(), 12);
    search->setText("qry_3");
    QCOMPARE(choices->topLevelItemCount(), 1);
    QTest::keyClick(search, Qt::Key_Return);
    QCOMPARE(tabs.currentWidget(), pages[3]);
    QCOMPARE(pages[3]->text(), QString("draft 3"));
    QVERIFY(tabs.isTabVisible(tabs.currentIndex()));
    QTest::mouseClick(tabs.tabBar(), Qt::MiddleButton, Qt::NoModifier,
                      tabs.tabBar()->tabRect(tabs.currentIndex()).center());
    QCOMPARE(closed.size(), 1);
    QCOMPARE(closed.front().front().toInt(), tabs.currentIndex());

    WorkspaceTabSettings settings;
    settings.insertion = WorkspaceTabSettings::Insertion::AfterCurrent;
    settings.newButtonOnLeft = true;
    settings.foldInactive = false;
    tabs.applyPreferences(settings);
    auto* newPage = new QWidget;
    const int index = tabs.insertWorkspace(newPage, {}, "Untitled");
    QCOMPARE(index, tabs.indexOf(pages[3]) + 1);
    QTRY_VERIFY(tabs.isTabVisible(tabs.indexOf(pages[1])));
    QVERIFY(tabs.cornerWidget(Qt::TopLeftCorner)->findChild<QToolButton*>("workspaceNewTab"));
}

void UiTest::workspaceOverflowListsOnlyFoldedTabsAndHidesWhenAllFit() {
    quesail::ui::WorkspaceTabs tabs;
    quesail::ui::applyTheme(&tabs);
    tabs.resize(480, 300);
    tabs.show();
    auto* overflow = tabs.findChild<QToolButton*>("workspaceTabPicker");
    QVERIFY(overflow);
    QVERIFY(overflow->isHidden());
    tabs.insertWorkspace(new QWidget, {}, "Single draft");
    QTRY_VERIFY(overflow->isHidden());

    const QStringList titles{"alpine-archive", "birch-report", "cedar-export", "delta-summary",
                             "elm-batch", "forest-query"};
    for (const auto& title : titles)
        tabs.insertWorkspace(new QWidget, {}, title);
    tabs.setCurrentIndex(tabs.count() - 1);
    QTRY_VERIFY(overflow->isVisible());

    QStringList folded;
    for (int i = 0; i < tabs.count(); ++i)
        if (!tabs.isTabVisible(i))
            folded << tabs.tabText(i);
    QVERIFY(!folded.isEmpty());
    QVERIFY(tabs.isTabVisible(tabs.currentIndex()));

    overflow->click();
    auto* search = tabs.findChild<QLineEdit*>("workspaceTabSearch");
    auto* choices = tabs.findChild<QTreeWidget*>("workspaceTabChoices");
    QVERIFY(search && choices);
    QStringList listed;
    for (int i = 0; i < choices->topLevelItemCount(); ++i)
        listed << choices->topLevelItem(i)->text(0);
    QCOMPARE(listed, folded);
    search->setText(tabs.tabText(tabs.currentIndex()));
    QCOMPARE(choices->topLevelItemCount(), 1);
    QVERIFY(!choices->topLevelItem(0)->data(0, Qt::UserRole).isValid());
    search->setText(folded.front());
    QCOMPARE(choices->topLevelItemCount(), 1);
    QCOMPARE(choices->topLevelItem(0)->text(0), folded.front());
    QTest::keyClick(search, Qt::Key_Return);
    QTRY_COMPARE(tabs.tabText(tabs.currentIndex()), folded.front());
    QVERIFY(tabs.isTabVisible(tabs.currentIndex()));
    QTRY_VERIFY(!tabs.findChild<QFrame*>("workspaceTabsPopup"));

    overflow->click();
    QTRY_VERIFY(tabs.findChild<QFrame*>("workspaceTabsPopup"));
    tabs.resize(2200, 300);
    QTRY_VERIFY(overflow->isHidden());
    QTRY_VERIFY(!tabs.findChild<QFrame*>("workspaceTabsPopup"));
    for (int i = 0; i < tabs.count(); ++i)
        QVERIFY(tabs.isTabVisible(i));

    tabs.showTabPicker();
    choices = tabs.findChild<QTreeWidget*>("workspaceTabChoices");
    QVERIFY(choices && choices->isVisible());
    QCOMPARE(choices->topLevelItemCount(), tabs.count());
    tabs.findChild<QFrame*>("workspaceTabsPopup")->close();
    QTRY_VERIFY(!tabs.findChild<QFrame*>("workspaceTabsPopup"));

    int fittingWidth = tabs.width() - tabs.contentsRect().width() + 8;
    fittingWidth += tabs.cornerWidget(Qt::TopRightCorner)->sizeHint().width();
    for (int i = 0; i < tabs.count(); ++i)
        fittingWidth += tabs.tabBar()->tabRect(i).width();
    tabs.resize(fittingWidth - 1, 300);
    QTRY_VERIFY(overflow->isVisible());
    tabs.resize(fittingWidth, 300);
    QTRY_VERIFY(overflow->isHidden());

    tabs.resize(480, 300);
    QTRY_VERIFY(overflow->isVisible());
    WorkspaceTabSettings settings;
    settings.foldInactive = false;
    settings.newButtonOnLeft = true;
    tabs.applyPreferences(settings);
    QTRY_VERIFY(overflow->isHidden());
    for (int i = 0; i < tabs.count(); ++i)
        QVERIFY(tabs.isTabVisible(i));
}

void UiTest::workspaceOverflowShowsCountAndUnsavedStatus() {
    quesail::ui::WorkspaceTabs tabs;
    quesail::ui::applyTheme(&tabs);
    WorkspaceTabSettings settings;
    settings.keepEditedVisible = false;
    tabs.applyPreferences(settings);
    tabs.resize(360, 300);
    tabs.show();
    auto* overflow = tabs.findChild<QToolButton*>("workspaceTabPicker");
    QVERIFY(overflow);
    QCOMPARE(overflow->toolButtonStyle(), Qt::ToolButtonTextBesideIcon);

    for (int i = 0; i < 18; ++i)
        tabs.insertWorkspace(new QWidget, {}, QString("Query draft number %1").arg(i, 2, 10, QChar('0')));
    tabs.setCurrentIndex(tabs.count() - 1);
    tabs.setTabText(tabs.currentIndex(), "Visible draft *");
    const auto foldedCount = [&] {
        int folded = 0;
        for (int i = 0; i < tabs.count(); ++i)
            folded += !tabs.isTabVisible(i);
        return folded;
    };
    QTRY_VERIFY(foldedCount() >= 10);
    QTRY_COMPARE(overflow->text(), QString::number(foldedCount()));
    QTRY_VERIFY(overflow->width() >= overflow->sizeHint().width());
    QVERIFY(!overflow->toolTip().contains("未保存"));

    int dirtyIndex = 0;
    while (tabs.isTabVisible(dirtyIndex))
        ++dirtyIndex;
    const auto title = tabs.tabText(dirtyIndex);
    tabs.setTabText(dirtyIndex, title + " *");
    overflow->click();
    auto* search = tabs.findChild<QLineEdit*>("workspaceTabSearch");
    auto* choices = tabs.findChild<QTreeWidget*>("workspaceTabChoices");
    QVERIFY(search && choices);
    QCOMPARE(choices->topLevelItemCount(), foldedCount());
    search->setText(title + " *");
    QCOMPARE(choices->topLevelItemCount(), 1);
    QCOMPARE(choices->topLevelItem(0)->text(0), title + " *");
    QVERIFY(choices->topLevelItem(0)->toolTip(0).endsWith("未保存修改"));
    QTRY_COMPARE(overflow->text(), QString::number(foldedCount()));

    search->setText(title);
    QCOMPARE(choices->topLevelItemCount(), 1);
    tabs.setTabText(dirtyIndex, title);
    QTRY_COMPARE(choices->topLevelItem(0)->text(0), title);
    QVERIFY(!choices->topLevelItem(0)->toolTip(0).contains("未保存"));
    search->clear();
    const int beforeClose = foldedCount();
    auto* foldedPane = tabs.widget(dirtyIndex);
    tabs.removeTab(dirtyIndex);
    delete foldedPane;
    QTRY_VERIFY(foldedCount() < beforeClose);
    QTRY_COMPARE(overflow->text(), QString::number(foldedCount()));
    QTRY_COMPARE(choices->topLevelItemCount(), foldedCount());
}

void UiTest::workspaceTabsPersistSettingsAndPinnedTitles() {
    using quesail::ui::WorkspaceTabs;
    struct DraftPage final : WorkspacePane {
        QJsonObject sessionState() const override { return {{"kind", "query"}}; }
    };
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto path = quesail::localStorePath(directory.path());
    ApplicationSettings preferences;
    preferences.workspaceTabs = {WorkspaceTabSettings::Insertion::Start, true, false, false, false, false};
    saveApplicationSettings(path, preferences);
    const auto saved = loadApplicationSettings(path).workspaceTabs;
    QCOMPARE(saved.insertion, WorkspaceTabSettings::Insertion::Start);
    QVERIFY(saved.newButtonOnLeft && !saved.compact && !saved.foldInactive &&
            !saved.keepEditedVisible && !saved.hoverClose);

    QMainWindow window;
    WorkspaceTabs tabs;
    tabs.addTab(new DraftPage, "Personal draft *");
    tabs.setPinned(0, true);
    tabs.setTabText(0, "Renamed draft *");
    WorkspaceSessionStore store(directory.path());
    store.save(window, tabs, true);
    const auto session = store.load();
    QVERIFY(session && session->tabs && session->tabs->size() == 1);
    const auto state = session->tabs->first().toObject();
    QVERIFY(state.value("tabPinned").toBool());
    QCOMPARE(state.value("title").toString(), QString("Renamed draft *"));
    QVERIFY(state.value("tabLastUsed").toString().toULongLong() > 0);
}

void UiTest::completionLeavesTreeBranchesAndWorkspaceTabsClickable() {
    QWidget window;
    QHBoxLayout layout(&window);
    quesail::ui::ObjectTree tree;
    tree.setHeaderHidden(true);
    auto* group = new QTreeWidgetItem(&tree, {"Owned group"});
    new QTreeWidgetItem(group, {"Owned child"});
    layout.addWidget(&tree);

    quesail::ui::WorkspaceTabs tabs;
    auto* alternate = new QWidget;
    auto* editor = new SqlEditor;
    tabs.addTab(alternate, "Alternate");
    tabs.addTab(editor, "SQL");
    tabs.setCurrentWidget(editor);
    layout.addWidget(&tabs, 3);
    connect(&tabs, &QTabWidget::tabCloseRequested, &tabs, &QTabWidget::removeTab);
    window.resize(1000, 640);
    window.show();
    window.activateWindow();
    editor->setFocus();
    QTRY_VERIFY(editor->hasFocus());
    auto* popup = editor->findChild<QTreeView*>("sqlCompletionPopup");
    QVERIFY(popup);
    auto clickWindow = [&](QWidget* target, QPoint pos) {
        QTest::mouseClick(window.windowHandle(), Qt::LeftButton, Qt::NoModifier,
                          target->mapTo(&window, pos));
    };
    const auto item = tree.visualItemRect(group);
    const QPoint arrow(item.left() - tree.indentation() / 2, item.center().y());

    QTest::keyClicks(editor, "S");
    QTRY_VERIFY(popup->isVisible());
    QVERIFY(!QApplication::activePopupWidget());
    clickWindow(tree.viewport(), arrow);
    QVERIFY(group->isExpanded());
    QVERIFY(!popup->isVisible());
    clickWindow(tree.viewport(), arrow);
    QVERIFY(!group->isExpanded());

    editor->setFocus();
    QTest::keyClicks(editor, "E");
    QTRY_VERIFY(popup->isVisible());
    auto* bar = tabs.tabBar();
    const auto alternateTab = bar->tabRect(0);
    clickWindow(bar, {alternateTab.left() + 12, alternateTab.center().y()});
    QCOMPARE(tabs.currentWidget(), alternate);
    QVERIFY(!popup->isVisible());

    tabs.setCurrentWidget(editor);
    editor->setFocus();
    QTest::keyClicks(editor, "L");
    QTRY_VERIFY(popup->isVisible());
    const auto firstCandidate = popup->model()->index(0, 0);
    const auto insertText = firstCandidate.data(Qt::UserRole).toString();
    clickWindow(popup->viewport(), popup->visualRect(firstCandidate).center());
    QCOMPARE(editor->toPlainText(), insertText);
    QVERIFY(editor->hasFocus());
    QVERIFY(!popup->isVisible());

    editor->clear();
    QTest::keyClicks(editor, "S");
    QTRY_VERIFY(popup->isVisible());
    auto* close = bar->tabButton(1, QTabBar::RightSide);
    QVERIFY(close && close->isVisible());
    clickWindow(close, close->rect().center());
    QCOMPARE(tabs.count(), 1);
    QCOMPARE(tabs.currentWidget(), alternate);
    QVERIFY(!popup->isVisible());
}

void UiTest::connectionAndWorkspaceHoverCardsShowContextWithoutSelecting() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    quesail::ConnectionProfile profile;
    profile.id = "hover-fixture";
    profile.name = "Local <dev>";
    profile.driver = quesail::DatabaseKind::MySQL;
    profile.host = "127.0.0.1";
    profile.port = 3306;
    profile.database = "sandbox";
    profile.user = "reader";
    profile.serverVersion = "8.4.9";
    quesail::ProfileStore(directory.filePath("quesail.sqlite")).save({profile});

    MainWindow window(withSqliteFixture(directory.path()));
    window.show();
    QCoreApplication::processEvents();
    auto* navigation = window.findChild<NavigationPane*>("navigationPane");
    auto* tree = window.findChild<QTreeWidget*>("connectionTree");
    auto* tabs = window.findChild<QTabWidget*>("queryTabs");
    QVERIFY(navigation && tree && tabs);
    auto* connection = navigation->connectionItem(profile.id);
    QVERIFY(connection);
    const auto originalSelection = tree->currentItem();
    const auto preview = qEnvironmentVariable("QUESAIL_HOVER_PREVIEW_DIR");

    const auto showDetails = [](QWidget* anchor, const QPoint& position) {
        QHelpEvent event(QEvent::ToolTip, position, anchor->mapToGlobal(position));
        QApplication::sendEvent(anchor, &event);
    };
    const auto hasText = [](const QWidget* card, const QString& text) {
        for (auto* label : card->findChildren<QLabel*>())
            if (label->text() == text && label->textFormat() == Qt::PlainText) return true;
        return false;
    };

    const auto connectionPoint = tree->visualItemRect(connection).center();
    showDetails(tree->viewport(), connectionPoint);
    auto* connectionCard = tree->findChild<QFrame*>("hoverDetailsCard");
    QVERIFY(connectionCard && connectionCard->isVisible());
    QVERIFY(connectionCard->windowFlags().testFlag(Qt::WindowDoesNotAcceptFocus));
    QVERIFY(hasText(connectionCard, profile.name));
    QVERIFY(hasText(connectionCard, profile.host));
    QVERIFY(hasText(connectionCard, profile.user));
    QVERIFY(hasText(connectionCard, profile.serverVersion));
    QCOMPARE(tree->currentItem(), originalSelection);
    const auto beforeMove = connectionCard->pos();
    auto* viewport = tree->viewport();
    const auto movedPoint = connectionPoint + QPoint(10, 0);
    QMouseEvent movement(QEvent::MouseMove, movedPoint, viewport->mapToGlobal(movedPoint),
                         Qt::NoButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(viewport, &movement);
    QVERIFY(connectionCard->isVisible());
    QCOMPARE(connectionCard->pos(), beforeMove + QPoint(10, 0));
    const auto previewImage = connectionCard->grab().toImage();
    QCOMPARE(previewImage.pixelColor(previewImage.width() / 2, previewImage.height() - 5), QColor(Qt::white));
    if (!preview.isEmpty())
        QVERIFY(previewImage.save(QDir(preview).filePath("connection-hover.png")));
    QEvent leave(QEvent::Leave);
    QApplication::sendEvent(tree->viewport(), &leave);
    QVERIFY(!connectionCard->isVisible());

    auto* service = window.findChild<quesail::QueryService*>();
    QVERIFY(service);
    connection->setData(0, Qt::UserRole + 3, true);
    auto addChild = [&](QTreeWidgetItem* parent, const QString& kind, const QString& name) {
        auto* item = new QTreeWidgetItem(parent, {name});
        quesail::CatalogNode node;
        node.kind = kind;
        node.name = name;
        node.database = profile.database;
        if (kind == "schema") node.schema = name;
        item->setData(0, Qt::UserRole, profile.id);
        item->setData(0, Qt::UserRole + 2, QVariant::fromValue(node));
        item->setData(0, Qt::UserRole + 3, true);
        item->setToolTip(0, "已关闭");
        item->setIcon(0, quesail::ui::objectIcon(kind, true));
        return item;
    };
    auto* database = addChild(connection, "database", profile.database);
    auto* schema = addChild(database, "schema", "reporting");
    connection->setExpanded(true);
    database->setExpanded(true);
    QCoreApplication::processEvents();
    showDetails(viewport, tree->visualItemRect(database).center());
    QVERIFY(connectionCard->isVisible());
    QVERIFY(hasText(connectionCard, profile.database));
    QVERIFY(hasText(connectionCard, profile.name));
    QVERIFY(hasText(connectionCard, "已关闭"));
    if (!preview.isEmpty())
        QVERIFY(connectionCard->grab().save(QDir(preview).filePath("database-hover.png")));
    showDetails(viewport, tree->visualItemRect(schema).center());
    QVERIFY(connectionCard->isVisible());
    QVERIFY(hasText(connectionCard, "reporting"));
    QVERIFY(hasText(connectionCard, profile.database));
    QCOMPARE(tree->currentItem(), originalSelection);
    QApplication::sendEvent(viewport, &leave);
    QVERIFY(!connectionCard->isVisible());

    auto* pane = dynamic_cast<QueryPane*>(tabs->currentWidget());
    QVERIFY(pane);
    pane->profileId = profile.id;
    pane->database = profile.database;
    pane->schema = "reporting";
    pane->script.path = directory.filePath("analytical-query.sql");
    int index = tabs->currentIndex();
    tabs->setTabText(index, "Reporting query");
    QCoreApplication::processEvents();
    auto* tabBar = tabs->tabBar();
    showDetails(tabBar, tabBar->tabRect(index).center());
    auto* tabCard = tabBar->findChild<QFrame*>("hoverDetailsCard");
    QVERIFY(tabCard && tabCard->isVisible());
    QVERIFY(hasText(tabCard, "Reporting query"));
    QVERIFY(hasText(tabCard, profile.name));
    QVERIFY(hasText(tabCard, profile.database));
    QVERIFY(hasText(tabCard, "reporting"));
    QVERIFY(hasText(tabCard, "文件"));
    QCOMPARE(tabs->currentIndex(), index);
    if (!preview.isEmpty())
        QVERIFY(tabCard->grab().save(QDir(preview).filePath("workspace-tab-hover.png")));
    QApplication::sendEvent(tabBar, &leave);
    QVERIFY(!tabCard->isVisible());
    QCOMPARE(service->sessionCount(), 0);
}

void UiTest::sharedMessageDialogKeepsSafeKeyboardDefaultsAndReadableDetails() {
    using quesail::ui::MessageDialog;
    MessageDialog prompt(QMessageBox::Question, "未保存的更改",
        "“订单查询”还有未保存修改。关闭前是否保存到文件？",
        QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel);
    prompt.show();
    QCoreApplication::processEvents();
    auto* cancel = prompt.button(QMessageBox::Cancel);
    QVERIFY(cancel->isDefault());
    QVERIFY(prompt.button(QMessageBox::Save)->property("messagePrimary").toBool());
    const auto preview = qEnvironmentVariable("QUESAIL_DIALOG_PREVIEW_DIR");
    if (!preview.isEmpty())
        QVERIFY(prompt.grab().save(QDir(preview).filePath("unsaved-dialog.png")));
    QTest::keyClick(&prompt, Qt::Key_Return);
    QCOMPARE(prompt.result(), int(QMessageBox::Cancel));

    MessageDialog update(QMessageBox::Warning, "暂时无法检查更新",
        "GitHub API 请求已达上限。可在 12:14:04 后重新检查，或直接打开发布页。",
        QMessageBox::Close);
    update.setDefaultButton(QMessageBox::Close);
    auto* release = update.addButton("查看 GitHub 发布", QMessageBox::ActionRole);
    release->setIcon(quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Link, false));
    update.show();
    QCoreApplication::processEvents();
    if (!preview.isEmpty())
        QVERIFY(update.grab().save(QDir(preview).filePath("update-dialog.png")));
    QTest::mouseClick(release, Qt::LeftButton);
    QCOMPARE(update.clickedButton(), release);
    QVERIFY(!update.isVisible());

    MessageDialog details(QMessageBox::Information, "操作详情", "查看本次操作的详细信息。",
                          QMessageBox::Ok);
    details.setDetailedText("第一项\n第二项");
    details.show();
    auto* reveal = details.findChild<QPushButton*>("showMessageDetails");
    auto* text = details.findChild<QPlainTextEdit*>();
    QVERIFY(reveal && text && !text->isVisible());
    QTest::mouseClick(reveal, Qt::LeftButton);
    QVERIFY(text->isVisible());
    QCOMPARE(text->toPlainText(), details.detailedText());
    QTest::mouseClick(reveal, Qt::LeftButton);
    QVERIFY(!text->isVisible());
}

void UiTest::diagnosticHoverCardIsBoundedEscapedAndNonActivating() {
  SqlEditor editor;editor.applyPreferences(14,2,false,false);editor.setDiagnosticContext(quesail::DatabaseKind::PostgreSQL);
  editor.setPlainText("SELECT FROM");editor.resize(780,460);editor.show();editor.activateWindow();editor.setFocus();
  QTRY_VERIFY_WITH_TIMEOUT(!editor.diagnostics().isEmpty(),4000);
  const auto mark=editor.diagnostics().front();auto cursor=editor.textCursor();cursor.setPosition(mark.begin);editor.setTextCursor(cursor);
  const auto caret=editor.cursorRect(cursor);QHelpEvent help(QEvent::ToolTip,caret.center(),editor.viewport()->mapToGlobal(caret.center()));
  QApplication::sendEvent(editor.viewport(),&help);auto *card=editor.findChild<QFrame*>("sqlDiagnosticCard");QVERIFY(card);QVERIFY(card->isVisible());
  QVERIFY(card->testAttribute(Qt::WA_ShowWithoutActivating));QVERIFY(editor.hasFocus());
  QEvent leaving(QEvent::Leave);QApplication::sendEvent(editor.viewport(),&leaving);
  QVERIFY(card->isVisible());
  auto* copy=card->findChild<QPushButton*>("copySqlDiagnostic");QVERIFY(copy);
  QTest::mouseClick(copy,Qt::LeftButton);
  QVERIFY(QApplication::clipboard()->text().contains(mark.message));
  auto *title=card->findChild<QLabel*>("diagnosticCardTitle"),*body=card->findChild<QLabel*>("diagnosticCardBody"),*footer=card->findChild<QLabel*>("diagnosticCardFooter");
  QVERIFY(title && body && footer);QVERIFY(title->text().contains("SQL"));QVERIFY(footer->text().contains("第 1 行"));QCOMPARE(body->textFormat(),Qt::PlainText);QVERIFY(card->width()<=440);
  const auto screenshot=qEnvironmentVariable("QUESAIL_TEST_HOVER_SCREENSHOT");if(!screenshot.isEmpty())QVERIFY(card->grab().save(screenshot));
  QTest::keyClick(&editor,Qt::Key_End);QVERIFY(!card->isVisible());QCOMPARE(editor.toPlainText(),QString("SELECT FROM"));
  // A completion popup above the cursor must also leave a full gap.
  QWidget hint;hint.resize(300,220);auto area=QGuiApplication::primaryScreen()->availableGeometry();
  QRect lowCaret(area.left()+30,area.bottom()-45,2,20);QVERIFY(quesail::ui::placeEditorHint(&hint,lowCaret,32));
  QVERIFY(hint.geometry().bottom()<=lowCaret.top()-32);QVERIFY(area.contains(hint.geometry()));
}

void UiTest::completionSettingsMigrateThePreviousDefault() {
    QTemporaryDir owned;const auto path=owned.filePath("settings.json");ApplicationSettings settings;QCOMPARE(settings.completionMinPrefix,1);settings.completionMinPrefix=2;saveApplicationSettings(path,settings);
    QCOMPARE(loadApplicationSettings(path).completionMinPrefix,2);
    QFile file(path);QVERIFY(file.open(QIODevice::ReadOnly));auto root=QJsonDocument::fromJson(file.readAll()).object();file.close();root.remove("completionBehaviorVersion");QVERIFY(file.open(QIODevice::WriteOnly|QIODevice::Truncate));file.write(QJsonDocument(root).toJson());file.close();QCOMPARE(loadApplicationSettings(path).completionMinPrefix,1);
    root["completionMinPrefix"]=3;QVERIFY(file.open(QIODevice::WriteOnly|QIODevice::Truncate));file.write(QJsonDocument(root).toJson());file.close();QCOMPARE(loadApplicationSettings(path).completionMinPrefix,3);
}

void UiTest::sqlEditorContextCommandsPreserveSelectionAndRouteToOwner() {
    QTemporaryDir owned;MainWindow window(withSqliteFixture(owned.path()));window.show();
    auto* tabs=window.findChild<QTabWidget*>("queryTabs");auto* pane=dynamic_cast<QueryPane*>(tabs->currentWidget());QVERIFY(pane);
    pane->editor->setPlainText("SELECT 1;\nSELECT 2;");auto cursor=pane->editor->textCursor();cursor.setPosition(10);cursor.movePosition(QTextCursor::End,QTextCursor::KeepAnchor);pane->editor->setTextCursor(cursor);
    const auto selection=pane->editor->textCursor().selectedText();
    QSignalSpy executed(&window,&MainWindow::queryFinished);QString failure;int seen=0;
    for(const auto& command:{QString("editorConvertSql"),QString("editorOptimizeSql")}) {
        QTimer poll;poll.setInterval(10);bool routed=false,selected=false;
        connect(&poll,&QTimer::timeout,[&]{
            if(auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget())){
                auto* action=menu->findChild<QAction*>(command);if(!action){failure="missing editor command";menu->close();return;}
                const auto entries = menu->actions();
                const auto copy = std::find_if(entries.cbegin(), entries.cend(), [](const QAction* entry) {
                    return entry->objectName() == "edit-copy";
                });
                if (action->icon().pixmap(16, 16).isNull() || copy == entries.cend() ||
                    (*copy)->icon().pixmap(16, 16).isNull()) {
                    failure = "missing editor menu icon";
                    menu->close();
                    return;
                }
                if(!selected){selected=true;action->trigger();menu->close();}
            }
            if(auto* dialog=qobject_cast<QDialog*>(QApplication::activeModalWidget())){
                const auto expected=command=="editorConvertSql"?QString("sqlConversionDialog"):QString("sqlOptimizationDialog");
                if(dialog->objectName()!=expected){failure="wrong editor command target";dialog->reject();return;}
                auto* source=dialog->findChild<SqlEditor*>(command=="editorConvertSql"?"conversionSource":"optimizationSource");
                routed=source && source->toPlainText()==selection;dialog->reject();++seen;
            }
        });
        QTimer deadline;deadline.setSingleShot(true);connect(&deadline,&QTimer::timeout,[&]{failure="context command timed out";if(auto* w=QApplication::activePopupWidget())w->close();if(auto* d=qobject_cast<QDialog*>(QApplication::activeModalWidget()))d->reject();});deadline.start(5000);poll.start();
        QContextMenuEvent event(QContextMenuEvent::Keyboard,QPoint(20,20),pane->editor->mapToGlobal(QPoint(20,20)));QCoreApplication::sendEvent(pane->editor,&event);
        QTRY_VERIFY_WITH_TIMEOUT(routed || !failure.isEmpty(),5000);poll.stop();deadline.stop();QVERIFY2(failure.isEmpty(),qPrintable(failure));QVERIFY(selected && routed);QCOMPARE(pane->editor->textCursor().selectedText(),selection);
    }
    QCOMPARE(seen,2);QCOMPARE(executed.count(),0);
}

void UiTest::sourceSqlToolsUseTheirOwnSelectionWhileAnotherTabIsActive() {
    QTemporaryDir directory;
    quesail::test::sqliteFixture(directory.path());
    QJsonObject node{{"kind", "view"}, {"object", "owned_view"}, {"schema", "main"}};
    QJsonObject source{{"kind", "source"}, {"profileId", "sqlite-fixture"}, {"node", node},
                       {"sql", "CREATE VIEW owned_view AS\nSELECT 271 AS value\nFROM customers;"}};
    QJsonObject query{{"kind", "query"}, {"profileId", "sqlite-fixture"}, {"sql", "SELECT 42;"}};
    quesail::LocalStore(quesail::localStorePath(directory.path())).putDocument(
        "workspace-session", QJsonDocument(QJsonObject{{"queries", QJsonArray{query, source}},
                                                        {"active", 0}}).toJson());
    MainWindow window(withSqliteFixture(directory.path()));
    window.show();
    auto *tabs = window.findChild<QTabWidget *>("queryTabs"); QVERIFY(tabs && tabs->count() >= 2);
    tabs->setCurrentIndex(1); QApplication::processEvents(); tabs->setCurrentIndex(0); QApplication::processEvents();
    auto *pane = window.findChild<SourcePane *>(); QVERIFY(pane);
    QVERIFY(qobject_cast<QueryPane *>(tabs->currentWidget()));
    auto cursor = pane->editor->textCursor();
    cursor.setPosition(QString("CREATE VIEW owned_view AS\n").size());
    cursor.movePosition(QTextCursor::End, QTextCursor::KeepAnchor);
    pane->editor->setTextCursor(cursor);
    const QString selected = "SELECT 271 AS value\nFROM customers;";
    QCOMPARE(pane->editor->selectedSqlOrAll(), selected);

    QSignalSpy executed(&window, &MainWindow::queryFinished);
    for (const auto convert : {true, false}) {
        QString dialogName, input;
        QTimer closeDialog;
        connect(&closeDialog, &QTimer::timeout, &window, [&] {
            if (auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget())) {
                dialogName = dialog->objectName();
                if (auto *editor = dialog->findChild<SqlEditor *>(
                        convert ? "conversionSource" : "optimizationSource"))
                    input = editor->toPlainText();
                dialog->reject();
            }
        });
        closeDialog.start(10);
        QVERIFY(QMetaObject::invokeMethod(pane->editor,
            convert ? "conversionRequested" : "optimizationRequested", Qt::DirectConnection));
        QCOMPARE(dialogName, QString(convert ? "sqlConversionDialog" : "sqlOptimizationDialog"));
        QCOMPARE(input, selected);
    }
    QCOMPARE(executed.count(), 0);
    QVERIFY(qobject_cast<QueryPane *>(tabs->currentWidget()));
}

void UiTest::contextualCompletionInsertsColumnsAndTemplates() {
    using namespace quesail;
    SqlEditor editor;editor.setDiagnosticContext(DatabaseKind::PostgreSQL,"owned","public");
    auto metadata=std::make_shared<MetadataSnapshot>();metadata->driver=DatabaseKind::PostgreSQL;metadata->database="owned";metadata->schema="public";metadata->verified=true;metadata->refreshedMs=QDateTime::currentMSecsSinceEpoch();metadata->tablesComplete=metadata->columnsComplete=true;metadata->searchPath={"public"};
    MetadataObject object;object.kind="table";object.database="owned";object.schema="public";object.name="owned_users";object.columns={{"name","text",{},0,true,false,false},{"id","integer",{},1,true,false,false}};metadata->objects.push_back(object);editor.setMetadataSnapshot(metadata);
    editor.resize(800,500);editor.show();editor.activateWindow();editor.setFocus();editor.setPlainText("SELECT u.na FROM owned_users u;");auto cursor=editor.textCursor();cursor.setPosition(11);editor.setTextCursor(cursor);
    auto* popup=editor.findChild<QTreeView*>("sqlCompletionPopup");QVERIFY(popup);QTest::keyClick(&editor,Qt::Key_Space,Qt::ControlModifier);QTRY_VERIFY(popup->isVisible());
    auto index=popup->model()->index(0,0);QCOMPARE(index.data().toString(),QString("name"));QTest::keyClick(&editor,Qt::Key_Tab);QCOMPARE(editor.toPlainText(),QString("SELECT u.name FROM owned_users u;"));editor.undo();QCOMPARE(editor.toPlainText(),QString("SELECT u.na FROM owned_users u;"));
    editor.setPlainText("CREATE TA");cursor=editor.textCursor();cursor.movePosition(QTextCursor::End);editor.setTextCursor(cursor);editor.activateWindow();editor.setFocus();QTest::keyClick(&editor,Qt::Key_Space,Qt::ControlModifier);QTRY_VERIFY2(popup->isVisible(),qPrintable(QString("focus=%1 rows=%2 status=%3").arg(editor.hasFocus()).arg(popup->model()->rowCount()).arg(editor.property("sqlCompletionStatus").toString())));
    QModelIndex selected;for(int i=0;i<popup->model()->rowCount();++i){auto item=popup->model()->index(i,0);if(item.data(Qt::UserRole).toString().startsWith("CREATE TABLE"))selected=item;}QVERIFY(selected.isValid());popup->setCurrentIndex(selected);QTest::keyClick(&editor,Qt::Key_Return);QVERIFY(editor.toPlainText().startsWith("CREATE TABLE object_name"));QCOMPARE(editor.textCursor().selectedText(),QString("object_name"));
    editor.setPlainText("SELECT u. FROM owned_users u;");cursor=editor.textCursor();cursor.setPosition(9);editor.setTextCursor(cursor);editor.activateWindow();editor.setFocus();QInputMethodEvent composition;composition.setCommitString("n");QCoreApplication::sendEvent(&editor,&composition);QTRY_VERIFY(popup->isVisible());QTest::keyClick(&editor,Qt::Key_Tab);QCOMPARE(editor.toPlainText(),QString("SELECT u.name FROM owned_users u;"));
    const auto completeColumn = [&](const QString &source, const QString &tail, const QString &expected) {
        editor.setPlainText(source + tail);
        auto at = editor.textCursor();
        at.setPosition(source.size());
        editor.setTextCursor(at);
        editor.activateWindow();
        editor.setFocus();
        QTest::keyClick(&editor,Qt::Key_Space,Qt::ControlModifier);
        QTRY_VERIFY(popup->isVisible());
        QCOMPARE(popup->model()->rowCount(),1);
        QCOMPARE(popup->model()->index(0,0).data().toString(),QString("name"));
        QTest::keyClick(&editor,Qt::Key_Tab);
        QCOMPARE(editor.toPlainText(),expected);
    };
    completeColumn("INSERT INTO owned_users(id, na",") VALUES (1, 'n');",
                   "INSERT INTO owned_users(id, name) VALUES (1, 'n');");
    completeColumn("SELECT * FROM owned_users u JOIN owned_users v USING (id, na",");",
                   "SELECT * FROM owned_users u JOIN owned_users v USING (id, name);");
    auto typePunctuation = [&](const QString &text, const char *punctuation) {
        editor.setPlainText(text);
        auto at = editor.textCursor();
        at.movePosition(QTextCursor::End);
        editor.setTextCursor(at);
        editor.setFocus();
        QTest::keyClicks(&editor,punctuation);
    };
    typePunctuation("INSERT INTO owned_users", "(");
    QTRY_VERIFY(popup->isVisible());
    QCOMPARE(popup->model()->rowCount(),2);
    // With zero document margin the caret can reach the viewport edge
    // when the editor scrolls horizontally to the newly inserted comma.
    editor.resize(400, 500);
    typePunctuation("SELECT * FROM owned_users u JOIN owned_users v USING (id", ",");
    QTRY_VERIFY(popup->isVisible());
    QCOMPARE(popup->model()->rowCount(),1);
    QCOMPARE(popup->model()->index(0,0).data().toString(),QString("name"));
    editor.resize(800, 500);
    QSignalSpy punctuationReady(editor.findChild<SqlCompletionController*>(),&SqlCompletionController::ready);
    typePunctuation("CREATE TABLE own_ref(id int REFERENCES owned_users", "(");
    QTRY_VERIFY(popup->isVisible());
    QCOMPARE(popup->model()->rowCount(),2);
    typePunctuation("SELECT COUNT(*) OVER ", "(");
    QTRY_VERIFY(popup->isVisible());
    QCOMPARE(popup->model()->rowCount(),2);
    QStringList windowChoices;
    for (int row=0;row<popup->model()->rowCount();++row)
        windowChoices.push_back(popup->model()->index(row,0).data().toString());
    QVERIFY(windowChoices.contains("PARTITION BY") && windowChoices.contains("ORDER BY"));
    punctuationReady.clear();
    typePunctuation("SELECT id FROM owned_users WHERE COALESCE", "(");
    QTRY_VERIFY(!punctuationReady.isEmpty());
    QTRY_VERIFY(popup->isVisible());
    QStringList argumentChoices;
    for (int row = 0; row < popup->model()->rowCount(); ++row)
        argumentChoices.push_back(popup->model()->index(row, 0).data().toString());
    QVERIFY(argumentChoices.contains("id") && argumentChoices.contains("name"));
    editor.setDiagnosticContext(DatabaseKind::MySQL,"different",{});editor.setPlainText("SELECT * FROM own");cursor=editor.textCursor();cursor.movePosition(QTextCursor::End);editor.setTextCursor(cursor);QTest::keyClick(&editor,Qt::Key_Space,Qt::ControlModifier);QTest::qWait(300);QVERIFY(!popup->isVisible());
}

void UiTest::completionPopupStylingAndDirectTriggers() {
    using namespace quesail;
    SqlEditor editor;
    editor.setDiagnosticContext(DatabaseKind::PostgreSQL, "owned", "public");
    auto metadata = std::make_shared<MetadataSnapshot>();
    metadata->driver = DatabaseKind::PostgreSQL;
    metadata->database = "owned";
    metadata->schema = "public";
    metadata->verified = true;
    metadata->refreshedMs = QDateTime::currentMSecsSinceEpoch();
    metadata->tablesComplete = metadata->columnsComplete = true;
    metadata->searchPath = {"public"};
    MetadataObject object;
    object.kind = "table";
    object.database = "owned";
    object.schema = "public";
    object.name = "owned_users";
    object.columns = {{"name", "text", {}, 0, true, false, false},
                      {"id", "integer", {}, 1, true, false, false}};
    metadata->objects.push_back(object);
    editor.setMetadataSnapshot(metadata);
    editor.resize(900, 520);
    editor.show();
    editor.activateWindow();
    editor.setFocus();
    QTRY_VERIFY(editor.hasFocus());

    auto *popup = qobject_cast<SqlCompletionPopup *>(editor.findChild<QTreeView *>("sqlCompletionPopup"));
    QVERIFY(popup);
    QVERIFY(popup->isColumnHidden(1));

    auto *controller = editor.findChild<SqlCompletionController *>();
    QVERIFY(controller);
    QSignalSpy ready(controller, &SqlCompletionController::ready);

    const QString base = QStringLiteral("SELECT u. FROM owned_users u;");
    auto resetAtDot = [&] {
        editor.setPlainText(base);
        auto cursor = editor.textCursor();
        cursor.setPosition(9);
        editor.setTextCursor(cursor);
        editor.setFocus();
        ready.clear();
    };

    // Direct trigger: Alt+/
    resetAtDot();
    QTest::keyClick(&editor, Qt::Key_Slash, Qt::AltModifier);
    QTRY_VERIFY(!ready.isEmpty());
    QTRY_VERIFY(popup->isVisible());
    QCOMPARE(editor.toPlainText(), base);
    QVERIFY(popup->width() >= 420 && popup->width() <= 680);
    QVERIFY(popup->showFooter());
    QVERIFY(popup->viewport()->geometry().top() >= 5);
    QVERIFY(popup->viewport()->geometry().bottom() <= popup->height() - 26);
    QVERIFY(!popup->model()->index(0, 0).data(CompletionKindRole).toString().isEmpty());
    QVERIFY(!popup->model()->index(0, 0).data(CompletionKindLabelRole).toString().isEmpty());
    const QPixmap rendered = popup->grab();
    QVERIFY(!rendered.isNull());
    QTest::keyClick(&editor, Qt::Key_Escape);
    QVERIFY(!popup->isVisible());

    // Direct trigger: Option+/ reporting Qt::Key_division on macOS US layout
    resetAtDot();
    QTest::keyClick(&editor, Qt::Key_division, Qt::AltModifier);
    QTRY_VERIFY(!ready.isEmpty());
    QTRY_VERIFY(popup->isVisible());
    QCOMPARE(editor.toPlainText(), base);
    QTest::keyClick(&editor, Qt::Key_Escape);
    QVERIFY(!popup->isVisible());

    // Direct trigger: Alt+Escape (while plain Escape dismisses)
    resetAtDot();
    QTest::keyClick(&editor, Qt::Key_Escape, Qt::AltModifier);
    QTRY_VERIFY(!ready.isEmpty());
    QTRY_VERIFY(popup->isVisible());
    QTest::keyClick(&editor, Qt::Key_Escape);
    QVERIFY(!popup->isVisible());

#ifdef Q_OS_MACOS
    // Direct trigger: Option+Space on macOS without inserting NBSP
    resetAtDot();
    QTest::keyClick(&editor, Qt::Key_Space, Qt::AltModifier);
    QTRY_VERIFY(!ready.isEmpty());
    QTRY_VERIFY(popup->isVisible());
    QCOMPARE(editor.toPlainText(), base);
    QTest::keyClick(&editor, Qt::Key_Escape);
    QVERIFY(!popup->isVisible());
#endif

    // Direct trigger: editor context menu action ("补全 SQL", no ellipsis)
    resetAtDot();
    QString menuFailure;
    bool triggeredMenuAction = false;
    QTimer poll;
    poll.setInterval(10);
    connect(&poll, &QTimer::timeout, this, [&] {
        if (auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget())) {
            auto *action = menu->findChild<QAction *>("editorCompleteSql");
            if (!action) {
                menuFailure = QStringLiteral("missing editorCompleteSql action");
                menu->close();
                return;
            }
            if (action->text() != QStringLiteral("补全 SQL") || action->text().contains(QStringLiteral("…"))) {
                menuFailure = QStringLiteral("unexpected menu text: ") + action->text();
                menu->close();
                return;
            }
            triggeredMenuAction = true;
            action->trigger();
            menu->close();
            editor.activateWindow();
            editor.setFocus();
        }
    });
    QTimer deadline;
    deadline.setSingleShot(true);
    connect(&deadline, &QTimer::timeout, this, [&] {
        menuFailure = QStringLiteral("context menu timed out");
        if (auto *w = QApplication::activePopupWidget()) w->close();
    });
    deadline.start(3000);
    poll.start();
    QContextMenuEvent menuEvent(QContextMenuEvent::Keyboard, QPoint(20, 20), editor.mapToGlobal(QPoint(20, 20)));
    QCoreApplication::sendEvent(&editor, &menuEvent);
    QTRY_VERIFY_WITH_TIMEOUT(triggeredMenuAction || !menuFailure.isEmpty(), 3000);
    poll.stop();
    deadline.stop();
    QVERIFY2(menuFailure.isEmpty(), qPrintable(menuFailure));
    QTRY_VERIFY2(popup->isVisible(),
                 qPrintable(QString("ready=%1 focus=%2 active=%3 rows=%4 status=%5")
                                .arg(ready.count())
                                .arg(editor.hasFocus())
                                .arg(editor.isActiveWindow())
                                .arg(popup->model()->rowCount())
                                .arg(editor.property("sqlCompletionStatus").toString())));

    // Backspace keeps refreshing completion while popup is open
    QTest::keyClicks(&editor, "nam");
    QTRY_VERIFY(popup->isVisible());
    QCOMPARE(popup->model()->index(0, 0).data(CompletionMatchPrefixRole).toString(), QStringLiteral("nam"));
    ready.clear();
    QTest::keyClick(&editor, Qt::Key_Backspace);
    QCOMPARE(editor.toPlainText(), QStringLiteral("SELECT u.na FROM owned_users u;"));
    QTRY_VERIFY(!ready.isEmpty());
    QTRY_VERIFY(popup->isVisible());
    QCOMPARE(popup->model()->index(0, 0).data(Qt::DisplayRole).toString(), QStringLiteral("name"));
    QCOMPARE(popup->model()->index(0, 0).data(CompletionMatchPrefixRole).toString(), QStringLiteral("na"));
    QTest::keyClick(&editor, Qt::Key_Tab);
    QCOMPARE(editor.toPlainText(), QStringLiteral("SELECT u.name FROM owned_users u;"));
    QVERIFY(!popup->isVisible());

    // Backspace when popup is closed should not open completion unexpectedly
    editor.setPlainText(QStringLiteral("SELECT 1"));
    editor.moveCursor(QTextCursor::End);
    ready.clear();
    QTest::keyClick(&editor, Qt::Key_Backspace);
    QTest::qWait(150);
    QVERIFY(!popup->isVisible());
}

void UiTest::conversionDoesNotRequireTablesInAFreshDirectorySnapshot() {
    using namespace quesail;using namespace quesail::sql::compiler;
    auto snapshot=std::make_shared<MetadataSnapshot>();snapshot->driver=DatabaseKind::PostgreSQL;snapshot->database="owned";snapshot->schema="public";snapshot->searchPath={"public"};snapshot->verified=true;snapshot->refreshedMs=QDateTime::currentMSecsSinceEpoch();snapshot->tablesComplete=snapshot->columnsComplete=snapshot->routinesComplete=true;
    NameResolutionContext names;names.dialect=Dialect::PostgreSQL;names.database="owned";names.schema="public";
    const QString text="SELECT id FROM future_orders;";auto cancelled=std::make_shared<std::atomic_bool>(false);
    auto checked=checkEditorSql(text,DatabaseKind::PostgreSQL,"owned","public",cancelled,snapshot);QVERIFY(std::any_of(checked.diagnostics.begin(),checked.diagnostics.end(),[](const auto& d){return d.metadata;}));
    QTimer poll;poll.setInterval(10);bool started=false,converted=false;QString failure;
    connect(&poll,&QTimer::timeout,[&]{if(auto* d=qobject_cast<QDialog*>(QApplication::activeModalWidget())){
        if(d->objectName()!="sqlConversionDialog")return;auto* run=d->findChild<QToolButton*>("convertSqlNow");auto* output=d->findChild<QPlainTextEdit*>("conversionOutput");
        if(!started){started=true;run->click();return;}
        if(!run->isEnabled())return;
        converted=output->toPlainText().contains("future_orders");if(!converted)failure=d->findChild<QLabel*>("conversionStatus")->text();d->reject();
    }});
    QTimer deadline;deadline.setSingleShot(true);connect(&deadline,&QTimer::timeout,[&]{failure="conversion timed out";if(auto* d=qobject_cast<QDialog*>(QApplication::activeModalWidget()))d->reject();});deadline.start(5000);poll.start();showSqlConversion(nullptr,Dialect::PostgreSQL,text,names,snapshot);poll.stop();deadline.stop();QVERIFY2(failure.isEmpty(),qPrintable(failure));QVERIFY(converted);
}

void UiTest::sqlConversionDialogIsAtomicAndInvalidatesEditedResults() {
    using namespace quesail::sql::compiler;
    const QString original="CREATE FUNCTION f(p INTEGER) RETURNS INTEGER DETERMINISTIC SQL SECURITY INVOKER BEGIN DECLARE v INTEGER DEFAULT p+1; RETURN v; END;";
    QTimer poll;poll.setInterval(10);int stage=0;bool success=false,scope=false,cleared=false,failed=false,explained=false,highlighted=false;QPointer<QDialog> active;
    connect(&poll,&QTimer::timeout,[&]{
        auto* d=qobject_cast<QDialog*>(QApplication::activeModalWidget());if(!d||d->objectName()!="sqlConversionDialog")return;active=d;
        auto* input=d->findChild<SqlEditor*>("conversionSource");auto* output=d->findChild<QPlainTextEdit*>("conversionOutput");auto* model=d->findChild<QPlainTextEdit*>("conversionModel");auto* run=d->findChild<QToolButton*>("convertSqlNow");auto* copy=d->findChild<QToolButton*>("copyConvertedSql");auto* errors=d->findChild<QListWidget*>("conversionDiagnostics");
        auto* changes=d->findChild<QListWidget*>("conversionChanges");
        if(stage==0){stage=1;run->click();}
        else if(stage==1 && !output->toPlainText().isEmpty()) {success=input->toPlainText()==original;scope=model->toPlainText().contains("boundSymbols");explained=changes->count()>0 && changes->item(0)->text().contains("作用域");highlighted=output->isReadOnly() && !output->document()->firstBlock().layout()->formats().isEmpty();copy->click();success=success && QApplication::clipboard()->text()==output->toPlainText();input->setPlainText("SELECT NOW();");cleared=output->toPlainText().isEmpty() && model->toPlainText().isEmpty() && !copy->isEnabled() && changes->count()==0;stage=2;run->click();}
        else if(stage==2 && run->isEnabled() && errors->count()>0){failed=output->toPlainText().isEmpty() && !copy->isEnabled();stage=3;d->reject();}
    });
    poll.start();QTimer watchdog;watchdog.setSingleShot(true);connect(&watchdog,&QTimer::timeout,[&]{if(active)active->reject();else if(auto* d=qobject_cast<QDialog*>(QApplication::activeModalWidget()))d->reject();});watchdog.start(5000);
    showSqlConversion(nullptr,Dialect::MySQL,original);poll.stop();QCOMPARE(stage,3);QVERIFY(success);QVERIFY(scope);QVERIFY(explained);QVERIFY(highlighted);QVERIFY(cleared);QVERIFY(failed);
}

void UiTest::sqlConversionUsesSelectedSqlServerNullMode() {
    using namespace quesail::sql::compiler;
    QString failure;
    int stage = 0;
    QTimer poll;
    poll.setInterval(15);
    connect(&poll, &QTimer::timeout, this, [&] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog || dialog->objectName() != "sqlConversionDialog") return;
        auto *mode = dialog->findChild<QComboBox *>("conversionSourceAnsiNulls");
        auto *targetMode = dialog->findChild<QComboBox *>("conversionTargetAnsiNulls");
        auto *run = dialog->findChild<QToolButton *>("convertSqlNow");
        auto *output = dialog->findChild<QPlainTextEdit *>("conversionOutput");
        auto *diagnostics = dialog->findChild<QListWidget *>("conversionDiagnostics");
        if (!mode || !mode->isVisible() || !targetMode || targetMode->isVisible() || !run || !output || !diagnostics) {
            failure = "SQL Server source mode control is missing or visible for the wrong dialect";
            dialog->reject();
            return;
        }
        if (!run->isEnabled()) return;
        if (stage == 0) {
            ++stage;
            run->click();
        } else if (stage == 1) {
            if (diagnostics->count() == 0 || !output->toPlainText().isEmpty()) {
                failure = "conversion accepted unknown ANSI_NULLS";
                dialog->reject();
                return;
            }
            ++stage;
            mode->setCurrentIndex(mode->findText("OFF"));
            run->click();
        } else {
            if (!output->toPlainText().contains("NULL IS NULL"))
                failure = "conversion did not use the selected ANSI_NULLS OFF mode";
            ++stage;
            dialog->reject();
        }
    });
    QTimer watchdog;
    watchdog.setSingleShot(true);
    connect(&watchdog, &QTimer::timeout, this, [&] {
        failure = "SQL Server mode conversion timed out";
        if (auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget())) dialog->reject();
    });
    watchdog.start(5000);
    poll.start();
    showSqlConversion(nullptr, Dialect::SQLServer, "SELECT 1 WHERE NULL = NULL;");
    poll.stop();
    watchdog.stop();
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    QCOMPARE(stage, 3);
}

void UiTest::sqlConversionVersionsAreIndependent() {
    using namespace quesail::sql::compiler;
    using quesail::DatabaseKind;
    using quesail::DatabaseVersion;
    const QString source = "COPY (SELECT 1 AS id) TO STDOUT WITH (FORMAT CSV, FORCE_ARRAY FALSE);";
    ServerVersionOptions versions;
    versions.postgresMajor = 19;
    int stage = 0;
    QString failure;
    QTimer poll;
    poll.setInterval(15);
    connect(&poll, &QTimer::timeout, this, [&] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog || dialog->objectName() != "sqlConversionDialog") return;
        auto *dialect = dialog->findChild<QComboBox *>("conversionTargetDialect");
        auto *target = dialog->findChild<QComboBox *>("conversionTargetVersion");
        auto *editor = dialog->findChild<SqlEditor *>("conversionSource");
        auto *output = dialog->findChild<QPlainTextEdit *>("conversionOutput");
        auto *start = dialog->findChild<QToolButton *>("convertSqlNow");
        auto *changes = dialog->findChild<QListWidget *>("conversionChanges");
        if (!dialect || !target || !editor || !output || !start || !changes ||
            editor->serverVersions().postgresMajor != 19) {
            failure = "missing conversion version controls";
            dialog->reject();
            return;
        }
        if (!start->isEnabled()) return;
        const auto choose = [&](DatabaseVersion version) {
            const auto index = target->findData(QVariant::fromValue(version));
            if (index < 0) {
                failure = "requested PostgreSQL version was unavailable";
                dialog->reject();
                return false;
            }
            target->setCurrentIndex(index);
            return true;
        };
        if (stage == 0) {
            dialect->setCurrentIndex(dialect->findData(int(Dialect::PostgreSQL)));
            if (!choose(DatabaseVersion::PostgreSQL18)) return;
            stage = 1;
            start->click();
        } else if (stage == 1) {
            if (output->toPlainText().isEmpty() || output->toPlainText().contains("FORCE_ARRAY") ||
                !changes->count() || !changes->item(0)->text().contains("FORCE_ARRAY FALSE")) {
                failure = "PostgreSQL 18 downgrade lost the output or option change";
                dialog->reject();
                return;
            }
            if (!choose(DatabaseVersion::PostgreSQL19)) return;
            if (!output->toPlainText().isEmpty()) {
                failure = "target version change retained invalidated output";
                dialog->reject();
                return;
            }
            stage = 2;
            start->click();
        } else {
            if (output->toPlainText().contains("FORCE_ARRAY FALSE")) stage = 3;
            else failure = "PostgreSQL 19 output did not retain FORCE_ARRAY";
            dialog->accept();
        }
    });
    QTimer deadline;
    deadline.setSingleShot(true);
    connect(&deadline, &QTimer::timeout, this, [&] {
        failure = "version-specific conversion timed out";
        if (auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget())) dialog->reject();
    });
    poll.start();
    deadline.start(8000);
    showSqlConversion(nullptr, Dialect::PostgreSQL, source, {}, {}, {}, {},
                      DatabaseKind::PostgreSQL, versions);
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    QCOMPARE(stage, 3);
}

void UiTest::sqlConversionShowsFidelityReportAndCanonicalMatrix() {
    using namespace quesail::sql::compiler;
    const QString source = QStringLiteral("SELECT IFNULL(NULL, 1);");
    int stage = 0;
    QString failure;
    QTimer poll;
    poll.setInterval(15);
    connect(&poll, &QTimer::timeout, this, [&] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog || dialog->objectName() != "sqlConversionDialog") return;
        auto *dialect = dialog->findChild<QComboBox *>("conversionTargetDialect");
        auto *matrix = dialog->findChild<QCheckBox *>("conversionCanonicalFunctionMatrix");
        auto *fidelity = dialog->findChild<QLabel *>("conversionFidelitySummary");
        auto *start = dialog->findChild<QToolButton *>("convertSqlNow");
        auto *output = dialog->findChild<QPlainTextEdit *>("conversionOutput");
        auto *changes = dialog->findChild<QListWidget *>("conversionChanges");
        if (!dialect || !matrix || !fidelity || !start || !output || !changes) {
            failure = "missing canonical matrix or fidelity controls";
            dialog->reject();
            return;
        }
        if (!start->isEnabled()) return;
        if (stage == 0) {
            dialect->setCurrentIndex(dialect->findData(int(Dialect::PostgreSQL)));
            matrix->setChecked(true);
            stage = 1;
            start->click();
        } else {
            if (!output->toPlainText().contains("COALESCE", Qt::CaseInsensitive)) {
                failure = "canonical matrix did not rewrite IFNULL to COALESCE";
            } else if (fidelity->text().isEmpty() || changes->count() == 0) {
                failure = "missing fidelity summary or entry in changes list";
            } else {
                stage = 2;
            }
            dialog->accept();
        }
    });
    QTimer deadline;
    deadline.setSingleShot(true);
    connect(&deadline, &QTimer::timeout, this, [&] {
        failure = "canonical conversion fidelity test timed out";
        if (auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget())) dialog->reject();
    });
    poll.start();
    deadline.start(8000);
    showSqlConversion(nullptr, Dialect::MySQL, source);
    poll.stop();
    deadline.stop();
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    QCOMPARE(stage, 2);

    // Phase 57 + 闭环 1: verify Portable mode + topological schema conversion in SqlConversionDialog
    const QString dmTopoSql = QStringLiteral(
        "CREATE VIEW v_ord AS SELECT id, cust_id FROM orders;\n"
        "CREATE TABLE orders (\n"
        "  id NUMBER(10,0) NOT NULL PRIMARY KEY,\n"
        "  cust_id NUMBER(10,0) NOT NULL,\n"
        "  CONSTRAINT fk_ord_cust FOREIGN KEY (cust_id) REFERENCES customers (id)\n"
        ") STORAGE(ON \"MAIN\", CLUSTERBTR);\n"
        "CREATE TABLE customers (\n"
        "  id NUMBER(10,0) NOT NULL PRIMARY KEY,\n"
        "  last_order_id NUMBER(10,0),\n"
        "  CONSTRAINT fk_cust_ord FOREIGN KEY (last_order_id) REFERENCES orders (id)\n"
        ");\n");
    int topoStage = 0;
    QString topoFailure;
    QTimer topoPoll;
    topoPoll.setInterval(15);
    connect(&topoPoll, &QTimer::timeout, this, [&] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog || dialog->objectName() != "sqlConversionDialog") return;
        auto *dialect = dialog->findChild<QComboBox *>("conversionTargetDialect");
        auto *modeBox = dialog->findChild<QComboBox *>("conversionMode");
        auto *topoCheck = dialog->findChild<QCheckBox *>("conversionTopologicalSchema");
        auto *fidelity = dialog->findChild<QLabel *>("conversionFidelitySummary");
        auto *start = dialog->findChild<QToolButton *>("convertSqlNow");
        auto *output = dialog->findChild<QPlainTextEdit *>("conversionOutput");
        if (!dialect || !modeBox || !topoCheck || !fidelity || !start || !output) {
            topoFailure = "missing Portable/topological conversion controls";
            dialog->reject();
            return;
        }
        if (!start->isEnabled()) return;
        if (topoStage == 0) {
            dialect->setCurrentIndex(dialect->findData(int(Dialect::PostgreSQL)));
            modeBox->setCurrentIndex(modeBox->findData(int(ConversionMode::Portable)));
            topoCheck->setChecked(true);
            topoStage = 1;
            start->click();
        } else {
            const QString outSql = output->toPlainText();
            if (!outSql.contains("Stage 2") || !outSql.contains("ALTER TABLE") ||
                !outSql.contains("FOREIGN KEY") || fidelity->text().isEmpty()) {
                topoFailure = "topological Portable output missing Stage 2 / deferred FK / fidelity";
            } else {
                topoStage = 2;
            }
            dialog->accept();
        }
    });
    QTimer topoDeadline;
    topoDeadline.setSingleShot(true);
    connect(&topoDeadline, &QTimer::timeout, this, [&] {
        topoFailure = "Portable topological conversion test timed out";
        if (auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget())) dialog->reject();
    });
    topoPoll.start();
    topoDeadline.start(8000);
    showSqlConversion(nullptr, Dialect::Oracle, dmTopoSql, {}, {}, {}, {},
                      quesail::DatabaseKind::Dameng, {});
    topoPoll.stop();
    topoDeadline.stop();
    QVERIFY2(topoFailure.isEmpty(), qPrintable(topoFailure));
    QCOMPARE(topoStage, 2);

    // Phase 56/58 + 闭环 1: verify multi-tab SafeRenameSymbol via SqlWorkspaceStubIndex + SqlRefactoringPreviewDialog
    SqlEditor tab1;
    SqlEditor tab2;
    tab1.setDiagnosticContext(quesail::DatabaseKind::PostgreSQL, "app", "public");
    tab2.setDiagnosticContext(quesail::DatabaseKind::PostgreSQL, "app", "public");
    tab1.setPlainText(QStringLiteral("SELECT c.id FROM customers c;"));
    tab2.setPlainText(QStringLiteral("SELECT count(*) FROM customers;"));
    {
        auto c = tab1.textCursor();
        c.setPosition(tab1.toPlainText().indexOf(QStringLiteral("customers")));
        tab1.setTextCursor(c);
    }
    auto provider = [&]() {
        QVector<WorkspaceSqlDocument> docs;
        for (int i = 0; i < 2; ++i) {
            WorkspaceSqlDocument doc;
            SqlEditor *ed = (i == 0) ? &tab1 : &tab2;
            doc.uri = QStringLiteral("query://tab%1").arg(i + 1);
            doc.title = doc.uri;
            doc.kind = WorkspaceDocKind::QueryTab;
            doc.dialect = Dialect::PostgreSQL;
            doc.sql = ed->toPlainText();
            doc.editor = ed;
            docs.push_back(std::move(doc));
        }
        return docs;
    };
    tab1.setWorkspaceDocumentProvider(provider);
    tab2.setWorkspaceDocumentProvider(provider);

    bool renameInputHandled = false;
    bool renamePreviewHandled = false;
    QTimer renamePoll;
    renamePoll.setInterval(15);
    connect(&renamePoll, &QTimer::timeout, this, [&] {
        auto *w = QApplication::activeModalWidget();
        if (!w) return;
        if (!renameInputHandled) {
            if (auto *input = qobject_cast<QInputDialog *>(w)) {
                renameInputHandled = true;
                input->setTextValue(QStringLiteral("clients"));
                input->accept();
                return;
            }
        }
        if (auto *preview = qobject_cast<QDialog *>(w);
            preview && preview->objectName() == QLatin1String("sqlRefactoringPreviewDialog")) {
            auto *applyBtn = preview->findChild<QPushButton *>(QStringLiteral("refactoringApplyButton"));
            if (!applyBtn || !applyBtn->isEnabled()) {
                preview->reject();
                return;
            }
            renamePreviewHandled = true;
            applyBtn->click();
        }
    });
    renamePoll.start();
    const bool renamed = tab1.runRefactoring(RefactoringKind::SafeRenameSymbol);
    renamePoll.stop();
    QVERIFY(renameInputHandled);
    QVERIFY(renamePreviewHandled);
    QVERIFY(renamed);
    QVERIFY(tab1.toPlainText().contains(QStringLiteral("FROM clients c")));
    QVERIFY(tab2.toPlainText().contains(QStringLiteral("FROM clients;")));
}

void UiTest::localOptimizationUsesTheQueryServerVersion() {
    using namespace quesail::sql::compiler;
    ServerVersionOptions versions;
    versions.postgresMajor = 18;
    NameResolutionContext context;
    context.dialect = Dialect::PostgreSQL;
    int stage = 0;
    QString failure;
    QTimer poll;
    poll.setInterval(15);
    connect(&poll, &QTimer::timeout, this, [&] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog || dialog->objectName() != "sqlOptimizationDialog") return;
        auto *start = dialog->findChild<QToolButton *>("optimizeSqlNow");
        auto *advice = dialog->findChild<QListWidget *>("optimizationAdvice");
        auto *editor = dialog->findChild<SqlEditor *>("optimizationSource");
        if (!start || !advice || !editor || editor->serverVersions().postgresMajor != 18) {
            failure = "optimization editor has no connection version";
            dialog->reject();
            return;
        }
        if (!start->isEnabled()) return;
        if (stage == 0) {
            stage = 1;
            start->click();
        } else {
            if (advice->count() && advice->item(0)->text().contains("PostgreSQL 19")) stage = 2;
            else failure = "optimization parser did not enforce the PostgreSQL version";
            dialog->accept();
        }
    });
    QTimer deadline;
    deadline.setSingleShot(true);
    connect(&deadline, &QTimer::timeout, this, [&] {
        failure = "version-specific optimization timed out";
        if (auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget())) dialog->reject();
    });
    poll.start();
    deadline.start(8000);
    showSqlOptimization(nullptr, Dialect::PostgreSQL,
        "SELECT FIRST_VALUE(v) IGNORE NULLS OVER (ORDER BY v) FROM (VALUES (1)) t(v);",
        context, {}, {}, {}, {}, {}, quesail::DatabaseKind::PostgreSQL, versions);
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    QCOMPARE(stage, 2);
}

void UiTest::localOptimizationComparesLiveExplainPlan() {
    using namespace quesail::sql::compiler;
    NameResolutionContext context;
    context.dialect = Dialect::PostgreSQL;
    int stage = 0;
    QString failure;
    QTimer poll;
    poll.setInterval(15);
    connect(&poll, &QTimer::timeout, this, [&] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog || dialog->objectName() != "sqlOptimizationDialog") return;
        auto *start = dialog->findChild<QToolButton *>("optimizeSqlNow");
        auto *explainInput = dialog->findChild<QPlainTextEdit *>("optimizationLiveExplainInput");
        auto *compareBtn = dialog->findChild<QToolButton *>("compareLiveExplainNow");
        auto *compareStatus = dialog->findChild<QLabel *>("optimizationLiveCompareStatus");
        auto *compareFindings = dialog->findChild<QListWidget *>("optimizationLiveCompareFindings");
        if (!start || !explainInput || !compareBtn || !compareStatus || !compareFindings) {
            failure = "missing live explain comparison controls";
            dialog->reject();
            return;
        }
        if (!start->isEnabled()) return;
        if (stage == 0) {
            stage = 1;
            start->click();
        } else {
            if (!compareBtn->isEnabled()) {
                failure = "compareLiveExplainNow remained disabled after analysis";
                dialog->reject();
                return;
            }
            explainInput->setPlainText(QStringLiteral(
                "[{\"Plan\":{\"Node Type\":\"Seq Scan\",\"Relation Name\":\"users\","
                "\"Plan Rows\":1000,\"Actual Rows\":50000,\"Total Cost\":125.0}}]"));
            compareBtn->click();
            if (compareStatus->text().isEmpty() || compareFindings->count() == 0) {
                failure = "live EXPLAIN compare did not populate status or findings";
            } else {
                stage = 2;
            }
            dialog->accept();
        }
    });
    QTimer deadline;
    deadline.setSingleShot(true);
    connect(&deadline, &QTimer::timeout, this, [&] {
        failure = "live EXPLAIN comparison test timed out";
        if (auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget())) dialog->reject();
    });
    poll.start();
    deadline.start(8000);
    showSqlOptimization(nullptr, Dialect::PostgreSQL,
        "SELECT u.id FROM (VALUES (1)) u(id);",
        context, {}, {}, {}, {}, {}, quesail::DatabaseKind::PostgreSQL, {});
    poll.stop();
    deadline.stop();
    QVERIFY2(failure.isEmpty(), qPrintable(failure));
    QCOMPARE(stage, 2);
}

void UiTest::sqlDocumentSnapshotSharesArtifactsAcrossConsumers() {
    using namespace quesail::sql::compiler;
    SqlEditor editor;
    editor.setDiagnosticContext(quesail::DatabaseKind::PostgreSQL, "app", "public", false, {});
    const QString sql = QStringLiteral("SELECT '中文' AS label, id FROM users;\nSELECT total FROM orders;");
    editor.setPlainText(sql);

    const auto snap1 = editor.documentSnapshot();
    const auto snap2 = editor.documentSnapshot();
    QVERIFY(snap1 != nullptr);
    QCOMPARE(snap1.get(), snap2.get());
    QCOMPARE(snap1->revision(), snap2->revision());

    LanguageOptions opts;
    const auto outline1 = snap1->outline(opts);
    const auto outline2 = snap1->outline(opts);
    QVERIFY(outline1 != nullptr);
    QCOMPARE(outline1.get(), outline2.get());
    QCOMPARE(snap1->outlineComputations(), std::uint64_t(1));

    const NameResolutionContext ctx{"app", "public", Dialect::PostgreSQL};
    const auto comp1 = snap1->syntaxCompilation(opts, ctx);
    QVERIFY(comp1 != nullptr);
    QCOMPARE(snap1->syntaxComputations(), std::uint64_t(1));

    const auto cancel = std::make_shared<std::atomic_bool>(false);
    const auto checked = checkEditorSql(sql, quesail::DatabaseKind::PostgreSQL, "app", "public",
                                        cancel, {}, false, {}, {}, true, {}, snap1);
    QVERIFY(checked.diagnostics.isEmpty());
    // checkEditorSql reuses the shared syntax compilation when language options match,
    // or caches a matching syntaxCompilation variant cleanly on the snapshot.
    const auto countAfterCheck = snap1->syntaxComputations();
    QVERIFY(countAfterCheck >= std::uint64_t(1));
    const auto checkedAgain = checkEditorSql(sql, quesail::DatabaseKind::PostgreSQL, "app", "public",
                                             cancel, {}, false, {}, {}, true, {}, snap1);
    QVERIFY(checkedAgain.diagnostics.isEmpty());
    QCOMPARE(snap1->syntaxComputations(), countAfterCheck);

    // Multi-byte UTF-8 byte offset -> UTF-16 offset accuracy around '中文'
    const QByteArray utf8 = snap1->utf8();
    const int labelByteOffset = utf8.indexOf("label");
    QVERIFY(labelByteOffset > 0);
    QCOMPARE(snap1->utf16OffsetForByte(std::size_t(labelByteOffset)), sql.indexOf("label"));

    // Editing invalidates snapshot and increments revision
    editor.setPlainText(sql + QStringLiteral("\nSELECT 1;"));
    const auto snap3 = editor.documentSnapshot();
    QVERIFY(snap3 != nullptr);
    QVERIFY(snap3.get() != snap1.get());
    QVERIFY(snap3->revision() != snap1->revision());
}

void UiTest::queryToolbarHitTargetsFollowTheVisibleTab() {
    QTemporaryDir owned;MainWindow window(withSqliteFixture(owned.path()));window.resize(1728,970);window.show();
    auto* tabs=window.findChild<QTabWidget*>("queryTabs");
    window.findChild<QToolButton*>("newQuery")->click();
    QTest::qWait(50);
    auto* pane=dynamic_cast<QueryPane*>(tabs->currentWidget());QVERIFY(pane);
    QVERIFY(!pane->findChild<QToolButton*>("formatSettings"));
    for(auto* widget:QList<QWidget*>{pane->run,pane->format,pane->connection,pane->databaseContext}) {
        const auto center=widget->mapTo(&window,widget->rect().center());
        auto* target=window.childAt(center);
        QVERIFY2(target==widget || widget->isAncestorOf(target),qPrintable(QString("%1 hit %2 (%3)").arg(widget->objectName(),target?target->objectName():"null",target?target->metaObject()->className():"null")));
    }
}

void UiTest::mysqlAndMariaDbTriggerNavigationMenusCreateDrafts() {
    using namespace quesail;
    for(auto driver:{DatabaseKind::MySQL,DatabaseKind::MariaDB}) {
        QTemporaryDir own;
        ConnectionProfile profile;profile.id="owned-trigger-menu";profile.name="Owned trigger menu";
        profile.driver=driver;profile.database="owned";profile.host="127.0.0.1";
        ProfileStore store(localStorePath(own.path()));store.save({profile});
        MainWindow window(withSqliteFixture(own.path()));window.resize(1200,800);window.show();
        auto* tree=window.findChild<QTreeWidget*>("connectionTree");QVERIFY(tree);
        auto* root=tree->topLevelItem(0);QVERIFY(root);
        // Synthetic catalog nodes exercise menu routing without a live server.
        CatalogNode folder;folder.kind="triggers";folder.name="触发器";folder.database="owned";
        folder.object="owned_table";folder.expandable=false;
        auto* item=new QTreeWidgetItem(root,{folder.name});item->setData(0,Qt::UserRole,profile.id);
        item->setData(0,Qt::UserRole+2,QVariant::fromValue(folder));
        {QSignalBlocker block(tree);root->setExpanded(true);}
        tree->setCurrentItem(item);
        bool created=false;
        QTimer::singleShot(20,&window,[&]{
            auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;
            for(auto* action:menu->actions())if(action->text()=="新建触发器"){
                QVERIFY(action->isEnabled());created=true;action->trigger();break;
            }
            menu->close();
        });
        QMetaObject::invokeMethod(tree,"customContextMenuRequested",Qt::DirectConnection,
                                  Q_ARG(QPoint,tree->visualItemRect(item).center()));
        QVERIFY(created);
        auto* pane=window.findChild<SourcePane*>("sourceDesigner");QVERIFY(pane);
        QVERIFY(pane->editor->toPlainText().contains("ON `owned`.`owned_table`"));
        QVERIFY(pane->run->isHidden());QVERIFY(!pane->debugger);
        CatalogNode trigger;trigger.kind="trigger";trigger.name=trigger.object="audit_owned";
        trigger.database="owned";trigger.key="owned_table";trigger.expandable=false;
        item->setData(0,Qt::UserRole+2,QVariant::fromValue(trigger));
        QSet<QString> labels;
        QTimer::singleShot(20,&window,[&]{
            if(auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget())){
                for(auto* action:menu->actions())labels.insert(action->text());menu->close();
            }
        });
        QMetaObject::invokeMethod(tree,"customContextMenuRequested",Qt::DirectConnection,
                                  Q_ARG(QPoint,tree->visualItemRect(item).center()));
        for(const auto& expected:{"设计 / 编辑定义","删除触发器","复制名称","刷新"})
            QVERIFY2(labels.contains(expected),expected);
        QVERIFY(!labels.contains("启用触发器"));QVERIFY(!labels.contains("生成调用 SQL"));
        window.close();
    }
}

void UiTest::crossDatabaseTriggerEditorsRestoreTheirOwnDrafts() {
    using namespace quesail;
    for(auto kind:{DatabaseKind::SQLite,DatabaseKind::PostgreSQL,DatabaseKind::Oracle,
                   DatabaseKind::SQLServer,DatabaseKind::Db2,DatabaseKind::H2,
                   DatabaseKind::Dameng,DatabaseKind::OpenGauss}) {
        ConnectionProfile p;p.id="trigger-ui-owned";p.driver=kind;p.database="owned";
        CatalogNode n;n.kind="trigger";n.object=n.name="owned_trigger";n.schema="owned_schema";n.key="owned_table";
        SourcePane pane(p,n,false);pane.resize(1100,700);pane.show();
        QVERIFY(pane.run->isHidden());QVERIFY(pane.debug->isHidden());
        QVERIFY(pane.editor->toPlainText().contains("owned_table"));
        pane.name->setText("renamed_trigger");
        QVERIFY(pane.editor->toPlainText().contains("renamed_trigger"));
        QVERIFY(pane.editor->toPlainText().contains("owned_table"));
        if(usesPostgresTriggers(kind))QVERIFY(pane.editor->toPlainText().contains("RETURNS trigger"));
        auto definition=pane.baseline;definition.node=pane.desiredNode();definition.exists=true;
        definition.sql=pane.editor->toPlainText();definition.creationContext={{"state","R"},{"enabled",true}};
        pane.acceptDefinition(definition);pane.editor->appendPlainText("-- local draft");
        SourcePane restored(p,n,true);restored.restoreState(pane.sessionState());
        QCOMPARE(restored.editor->toPlainText(),pane.editor->toPlainText());
        QCOMPARE(restored.baseline.creationContext,definition.creationContext);
        QVERIFY(restored.dirty());
    }
}

void UiTest::mysqlAndMariaDbTriggerEditorAndObjectBrowser() {
    using namespace quesail;
    for(auto driver:{DatabaseKind::MySQL,DatabaseKind::MariaDB}) {
        ConnectionProfile profile;profile.id="owned-trigger-ui";profile.name="Owned trigger UI";
        profile.driver=driver;profile.database="owned";
        CatalogNode trigger;trigger.kind="trigger";trigger.name=trigger.object="new_trigger";
        trigger.database="owned";trigger.key="owned_table";
        SourcePane draft(profile,trigger,false);draft.resize(1100,700);draft.show();
        QVERIFY(draft.editor->toPlainText().contains("ON `owned`.`owned_table`"));
        QVERIFY(draft.run->isHidden());QVERIFY(draft.debug->isHidden());
        QVERIFY(draft.save->isEnabled());
        draft.name->setText("audit_insert");
        QVERIFY(draft.editor->toPlainText().contains("TRIGGER `owned`.`audit_insert`"));
        QVERIFY(draft.editor->toPlainText().contains("ON `owned`.`owned_table`"));
        auto definition=draft.baseline;definition.node=draft.desiredNode();definition.exists=true;
        definition.sql=draft.editor->toPlainText();
        definition.creationContext={{"table","owned_table"},{"next","another_trigger"},{"charset","utf8mb4"}};
        draft.acceptDefinition(definition);QVERIFY(!draft.dirty());
        draft.editor->appendPlainText("-- local draft");
        SourcePane restored(profile,trigger,true);restored.restoreState(draft.sessionState());
        QCOMPARE(restored.baseline.creationContext,definition.creationContext);QVERIFY(restored.dirty());
        auto readonly=profile;readonly.readOnly=true;
        SourcePane readOnlyPane(readonly,trigger,true);readOnlyPane.acceptDefinition(definition);
        readOnlyPane.editor->appendPlainText("-- unsaved");QVERIFY(!readOnlyPane.save->isEnabled());
        CatalogNode folder;folder.kind="triggers";folder.name="触发器";folder.database="owned";
        ObjectsPane browser;browser.setContext(profile,folder);browser.setNodes({definition.node},true);
        auto* list=browser.findChild<QTableView*>("objectList");
        QVERIFY(list);list->setCurrentIndex(list->model()->index(0,0));
        QCOMPARE(browser.findChild<QToolButton*>("newBrowserObject")->text(),QString("新建触发器"));
        QVERIFY(browser.findChild<QToolButton*>("designBrowserObject")->isEnabled());
        QVERIFY(browser.findChild<QToolButton*>("deleteBrowserObject")->isEnabled());
    }
}

void UiTest::sourceDesignerOffersLocalFormatting() {
    quesail::ConnectionProfile profile;
    profile.driver = quesail::DatabaseKind::PostgreSQL;
    profile.id = "format-test";
    for (const auto* kind : {"function", "procedure", "trigger", "view"}) {
        quesail::CatalogNode node;
        node.kind = kind;
        node.object = "example";
        SourcePane pane(profile, node, false);
        QSignalSpy format(&pane, &SourcePane::formatRequested);
        auto* button = pane.findChild<QToolButton*>("formatSource");
        QVERIFY(button);
        button->click();
        QCOMPARE(format.count(), 1);
        QVERIFY(!pane.findChild<QToolButton*>("formatSourceSettings"));
        QVERIFY(!pane.save->icon().isNull());
        auto* outline = pane.findChild<QToolButton*>("toggleSqlOutline");
        QVERIFY(outline && !outline->icon().isNull());
    }
}

void UiTest::restoredDefinitionKeepsTextClearOfLineNumbers() {
    using namespace quesail;
    ConnectionProfile profile;
    profile.driver = DatabaseKind::MySQL;
    CatalogNode node;
    node.kind = "function";
    node.object = "f_get_quantity";
    SourcePane pane(profile, node, false);
    auto* editor = pane.editor;
    auto* gutter = editor->findChild<QWidget*>("sqlLineNumbers");
    QVERIFY(gutter);
    editor->applyPreferences(15, 2, false);
    pane.resize(900, 690);

    auto draft = pane.sessionState();
    const QString sql =
        "DELIMITER $$\nCREATE FUNCTION f_get_quantity(_id INT) RETURNS INT\nBEGIN\n" +
        QString("  -- restored draft\n").repeated(27) + "  RETURN _id;\nEND$$";
    draft["sql"] = sql;
    pane.restoreState(draft);
    pane.show();
    QTRY_VERIFY(editor->viewport()->isVisible());
    QCOMPARE(editor->toPlainText(), sql);
    QCOMPARE(gutter->geometry().right() + 1, editor->viewport()->geometry().left());
    QCOMPARE(gutter->width(), editor->gutterWidth());
    QCOMPARE(editor->document()->documentMargin(), qreal(0));
    const auto caret = editor->cursorRect(QTextCursor(editor->document()));
    QCOMPARE(caret.topLeft(), QPoint(0, 0));

    draft["sql"] = "SELECT 1;";
    pane.restoreState(draft);
    QCOMPARE(gutter->geometry().right() + 1, editor->viewport()->geometry().left());
    QCOMPARE(gutter->width(), editor->gutterWidth());
    editor->applyPreferences(20, 2, true);
    QCOMPARE(gutter->geometry().right() + 1, editor->viewport()->geometry().left());
}

void UiTest::mysqlFunctionDesignerCompletesParameterInDelimitedDraft() {
    quesail::ConnectionProfile profile;
    profile.driver = quesail::DatabaseKind::MySQL;
    quesail::CatalogNode node;
    node.kind = "function";
    node.object = "f_get_quantity";
    SourcePane pane(profile, node, false);
    pane.resize(900, 660);
    pane.show();
    pane.activateWindow();
    auto* editor = pane.editor;
    editor->setFocus();
    QTRY_VERIFY(editor->hasFocus());
    const QString prefix =
        "DELIMITER $$\nCREATE FUNCTION f_get_quantity(_id INT) RETURNS INT READS SQL DATA\n"
        "BEGIN\n  IF _id > 0 THEN\n    ";
    const QString suffix =
        "\n    RETURN (SELECT SUM(id) FROM t_activity WHERE id = _id);\n"
        "  ELSE\n    RETURN (SELECT SUM(id) FROM t_activity);\n  END IF;\nEND$$";
    editor->setPlainText(prefix + suffix);
    auto cursor = editor->textCursor();
    cursor.setPosition(prefix.size());
    editor->setTextCursor(cursor);
    QTest::keyClicks(editor, "_i");
    auto* popup = editor->findChild<QTreeView*>("sqlCompletionPopup");
    QVERIFY(popup);
    QTRY_VERIFY2(popup->isVisible(), qPrintable(editor->property("sqlCompletionStatus").toString()));
    QCOMPARE(popup->currentIndex().data().toString(), QString("_id"));
    QTest::keyClick(editor, Qt::Key_Tab);
    QCOMPARE(editor->toPlainText(), prefix + "SET _id = " + suffix);

    const QString branch = prefix + "RETURN 1;\n  ";
    const QString tail = "\nEND$$";
    editor->setPlainText(branch + tail);
    cursor = editor->textCursor();
    cursor.setPosition(branch.size());
    editor->setTextCursor(cursor);
    QTest::keyClicks(editor, "end");
    QTRY_VERIFY(popup->isVisible());
    QCOMPARE(popup->currentIndex().data().toString(), QString("END IF;"));
    QTest::keyClick(editor, Qt::Key_Tab);
    QCOMPARE(editor->toPlainText(), branch + "END IF;" + tail);

    editor->setPlainText(branch + tail);
    cursor = editor->textCursor();
    cursor.setPosition(branch.size());
    editor->setTextCursor(cursor);
    QTest::keyClicks(editor, "end i");
    QTRY_VERIFY(popup->isVisible());
    QCOMPARE(popup->currentIndex().data().toString(), QString("END IF;"));
    QTest::keyClick(editor, Qt::Key_Tab);
    QCOMPARE(editor->toPlainText(), branch + "END IF;" + tail);

    const QString nextStatement = branch + "END IF;\n  ";
    editor->setPlainText(nextStatement + tail);
    cursor = editor->textCursor();
    cursor.setPosition(nextStatement.size());
    editor->setTextCursor(cursor);
    QTest::keyClicks(editor, "if");
    QTRY_VERIFY(popup->isVisible());
    QCOMPARE(popup->currentIndex().data().toString(), QString("IF"));
    QTest::keyClick(editor, Qt::Key_Tab);
    QCOMPARE(editor->toPlainText(),
             nextStatement + "IF condition THEN\n    \n  END IF;" + tail);
    QCOMPARE(editor->textCursor().selectedText(), QString("condition"));
}

void UiTest::sqlEditorCompletesFuzzyNamesWithOriginalSpelling() {
    using namespace quesail;
    auto snapshot = std::make_shared<MetadataSnapshot>();
    snapshot->driver = DatabaseKind::MySQL;
    snapshot->database = snapshot->schema = "owned";
    snapshot->searchPath = {"owned"};
    snapshot->verified = true;
    snapshot->refreshedMs = QDateTime::currentMSecsSinceEpoch();
    snapshot->tablesComplete = snapshot->columnsComplete = true;
    MetadataObject object;
    object.key = object.name = "order_items";
    object.kind = "table";
    object.database = object.schema = "owned";
    object.columns = {{"user_id", "int"}};
    snapshot->objects.append(object);
    SqlEditor editor;
    editor.resize(900, 440);
    editor.setDiagnosticContext(DatabaseKind::MySQL, "owned", "owned");
    editor.setMetadataSnapshot(snapshot);
    editor.show();
    editor.activateWindow();
    editor.setFocus();
    QTRY_VERIFY(editor.hasFocus());
    auto* popup = editor.findChild<QTreeView*>("sqlCompletionPopup");
    QVERIFY(popup);
    editor.setPlainText("SELECT * FROM ");
    editor.moveCursor(QTextCursor::End);
    QTest::keyClicks(&editor, "orderitems");
    QTRY_VERIFY(popup->isVisible());
    QCOMPARE(popup->currentIndex().data().toString(), QString("order_items"));
    QTest::keyClick(&editor, Qt::Key_Tab);
    QCOMPARE(editor.toPlainText(), QString("SELECT * FROM order_items"));

    editor.setPlainText("SELECT o. FROM order_items o");
    auto cursor = editor.textCursor();
    cursor.setPosition(QString("SELECT o.").size());
    editor.setTextCursor(cursor);
    QTest::keyClicks(&editor, "usrid");
    QTRY_VERIFY(popup->isVisible());
    QCOMPARE(popup->currentIndex().data().toString(), QString("user_id"));
    QTest::keyClick(&editor, Qt::Key_Tab);
    QCOMPARE(editor.toPlainText(), QString("SELECT o.user_id FROM order_items o"));
}

void UiTest::sqlServerEditorUsesTheSelectedDatabaseCompatibility() {
    using namespace quesail;
    sql::compiler::ServerVersionOptions options;
    options.sqlServerMajor = 16;
    SqlEditor editor;
    editor.setDiagnosticContext(DatabaseKind::SQLServer, "legacy", "dbo", false, options);
    auto metadata = std::make_shared<MetadataSnapshot>();
    metadata->driver = DatabaseKind::SQLServer;
    metadata->database = "legacy";
    metadata->schema = "dbo";
    metadata->caseSensitive = true;
    metadata->sqlServerCompatibilityLevel = 150;
    metadata->verified = true;
    metadata->refreshedMs = QDateTime::currentMSecsSinceEpoch();
    editor.setMetadataSnapshot(metadata);
    QCOMPARE(editor.serverVersions().sqlServerCompatibilityLevel.value_or(0), 150);
    QVERIFY(editor.serverVersions().sqlServerCaseSensitiveIdentifiers.value_or(false));
    editor.setDiagnosticContext(DatabaseKind::SQLServer, "modern", "dbo", false, options);
    QVERIFY(editor.serverVersions() == options);
    editor.setMetadataSnapshot(metadata);
    QVERIFY(editor.serverVersions() == options);
}

void UiTest::procedureDesignerCompletesVariablesAndCachedRelations() {
    using namespace quesail;
    QTemporaryDir directory;
    const auto path = localStorePath(directory.path());
    ConnectionProfile profile;
    profile.id = "owned-routine-pg";
    profile.name = "Offline routine fixture";
    profile.driver = DatabaseKind::PostgreSQL;
    profile.database = "owned";
    ProfileStore(path).save({profile});

    MetadataSnapshot snapshot;
    snapshot.database = profile.database;
    snapshot.schema = "public";
    snapshot.driver = profile.driver;
    snapshot.profileId = profile.id;
    snapshot.identity = metadataIdentity(profile);
    snapshot.key = metadataKey(profile, snapshot.database, snapshot.schema);
    snapshot.refreshedMs = QDateTime::currentMSecsSinceEpoch();
    MetadataObject object;
    object.name = "owned_relation";
    object.key = object.name;
    object.kind = "table";
    object.database = snapshot.database;
    object.schema = snapshot.schema;
    snapshot.objects.append(object);
    { MetadataStore cache(path); cache.replace(snapshot); }

    const QJsonObject node{{"kind", "procedure"}, {"object", "p"},
                           {"database", "owned"}, {"schema", "public"}};
    const QJsonObject tab{{"kind", "source"}, {"profileId", profile.id},
                         {"database", profile.database}, {"node", node},
                         {"baselineNode", node}, {"exists", false}};
    LocalStore(path).putDocument("workspace-session",
        QJsonDocument(QJsonObject{{"version", 3}, {"queries", QJsonArray{tab}},
                                  {"active", 0}}).toJson());

    MainWindow window(withSqliteFixture(directory.path()));
    auto* service = window.findChild<QueryService*>();
    QSignalSpy metadataReady(service, &QueryService::metadataCompleted);
    window.show();
    window.activateWindow();
    QTRY_VERIFY(!metadataReady.isEmpty());
    auto* pane = window.findChild<SourcePane*>("sourceDesigner");
    QVERIFY(pane);
    auto* editor = pane->editor;
    editor->setFocus();
    QTRY_VERIFY(editor->hasFocus());
    auto* popup = editor->findChild<QTreeView*>("sqlCompletionPopup");
    QVERIFY(popup);
    QSignalSpy ready(editor->findChild<SqlCompletionController*>(), &SqlCompletionController::ready);
    const auto prefix = QString("CREATE PROCEDURE p(p_value INT) LANGUAGE plpgsql AS $$\n"
                                "DECLARE local_value INT := p_value;\nBEGIN\n  ");
    editor->setPlainText(prefix + "local_value := ");
    editor->moveCursor(QTextCursor::End);
    QTest::keyClicks(editor, "loc");
    QCOMPARE(editor->toPlainText(), prefix + "local_value := loc");
    QCOMPARE(editor->textCursor().position(), editor->toPlainText().size());
    QTRY_VERIFY_WITH_TIMEOUT(!ready.isEmpty(), 3000);
    QTRY_VERIFY2(popup->isVisible(), qPrintable(editor->property("sqlCompletionStatus").toString()));
    const auto completion = qvariant_cast<EditorCompletionResult>(ready.back().at(0));
    QStringList candidates;
    for (const auto &item : completion.items) candidates << item.label;
    QVERIFY2(candidates.contains("local_value"), qPrintable(candidates.join(", ") + " · " + completion.status));
    QCOMPARE(popup->currentIndex().data().toString(), QString("local_value"));
    QTest::keyClick(editor, Qt::Key_Tab);
    QVERIFY(editor->toPlainText().endsWith("local_value := local_value"));

    QTRY_VERIFY(std::any_of(metadataReady.begin(), metadataReady.end(), [&](const auto &entry) {
        const auto metadata = qvariant_cast<MetadataResult>(entry.at(1));
        return metadata.snapshot && metadata.snapshot->key == snapshot.key;
    }));
    editor->setPlainText(prefix + "SELECT * FROM ");
    editor->moveCursor(QTextCursor::End);
    QTest::keyClicks(editor, "owned_rel");
    QTRY_VERIFY2(popup->isVisible(), qPrintable(editor->property("sqlCompletionStatus").toString()));
    QCOMPARE(popup->currentIndex().data().toString(), QString("owned_relation"));
    QVERIFY(ready.count() >= 2);
    const auto cte = prefix + "RAISE NOTICE 'editing';\n"
        "WITH staged AS (SELECT 1 AS staged_id) SELECT s. INTO local_value FROM staged s;\nEND; $$;";
    editor->setPlainText(cte);
    auto caret = editor->textCursor();
    caret.setPosition(cte.indexOf("s. INTO") + 2);
    editor->setTextCursor(caret);
    QTest::keyClicks(editor, "sta");
    QTRY_VERIFY2(popup->isVisible(), qPrintable(editor->property("sqlCompletionStatus").toString()));
    QCOMPARE(popup->currentIndex().data().toString(), QString("staged_id"));
    QTest::keyClick(editor, Qt::Key_Tab);
    QVERIFY(editor->toPlainText().contains("s.staged_id INTO"));
    const auto bad = prefix + "missing := p_value;\nEND; $$;";
    editor->setPlainText(bad);
    QTRY_VERIFY(!editor->diagnostics().isEmpty());
    const auto error = editor->diagnostics().front();
    QVERIFY(error.error && !error.metadata);
    QCOMPARE(bad.mid(error.begin, error.end - error.begin), QString("missing"));
    QCOMPARE(service->sessionCount(), 0);
}

void UiTest::sqlPreviewFormatsAndCopiesWithoutLosingNewerSource() {
    using namespace quesail::sql::compiler;
    QTemporaryDir directory;
    const auto path = quesail::localStorePath(directory.path());
    ApplicationSettings settings;
    settings.formatting.keywordCase = KeywordCase::Lower;
    saveApplicationSettings(path, settings);
    QWidget owner;
    setSqlPreviewFormattingPath(owner, path);
    auto *preview = new SqlReadOnlyView(&owner);
    preview->setDialect(Dialect::SQLite);
    auto *panel = preview->withActions();
    auto *format = panel->findChild<QToolButton *>("formatSqlPreview");
    auto *copy = panel->findChild<QToolButton *>("copySqlPreview");
    QVERIFY(format && copy);
    auto *status = panel->findChild<QLabel *>("sqlPreviewStatus");
    QVERIFY(status);
    QVERIFY(!format->icon().isNull() && !copy->icon().isNull());
    QVERIFY(preview->isReadOnly());
    QCOMPARE(preview->fontMetrics().horizontalAdvance('i'),
             preview->fontMetrics().horizontalAdvance('W'));
    QVERIFY(!format->isEnabled() && !copy->isEnabled());

    const QString original = "SELECT a,b FROM owned_items WHERE a=1";
    preview->setSourceSql(original);
    QVERIFY(format->isEnabled() && copy->isEnabled());
    format->click();
    QTRY_VERIFY_WITH_TIMEOUT(format->isEnabled(), 3000);
    const auto formatted = preview->toPlainText();
    QVERIFY(formatted.startsWith("select a, b"));
    QVERIFY(formatted.contains("\nfrom owned_items"));
    QVERIFY(formatted.contains("a = 1"));
    QVERIFY(status->text().isEmpty());
    preview->setSourceSql(original);
    QCOMPARE(preview->toPlainText(), formatted);
    copy->click();
    QCOMPARE(QApplication::clipboard()->text(), formatted);

    format->click();
    QTRY_VERIFY_WITH_TIMEOUT(format->isEnabled(), 3000);
    QCOMPARE(preview->toPlainText(), formatted);
    QVERIFY(status->text().isEmpty());

    format->click();
    const QString replacement = "SELECT 421";
    preview->setSourceSql(replacement);
    QTRY_VERIFY_WITH_TIMEOUT(format->isEnabled(), 3000);
    QCOMPARE(preview->toPlainText(), replacement);

    preview->setDialect(Dialect::MySQL);
    preview->setSourceSql("ALTER TABLE t CHANGE COLUMN a label varchar(\n256\n) NULL, "
                          "MODIFY COLUMN amount decimal(18,4) NOT NULL;");
    format->click();
    QTRY_VERIFY_WITH_TIMEOUT(format->isEnabled(), 3000);
    QVERIFY(preview->toPlainText().contains("varchar(256) null,\n"));
    QVERIFY(preview->toPlainText().contains("decimal(18, 4)"));

    QueryPane definition({}, quesail::WorkspaceTabKind::Definition);
    definition.setConnectionCapabilities(quesail::DatabaseKind::SQLite, true);
    quesail::QueryOutcome outcome;
    outcome.result.columns = {"sql"};
    outcome.result.rows = {{original}};
    outcome.results = {outcome.result};
    definition.applyOutcome(outcome, {}, nullptr);
    auto *definitionPage = definition.resultTabs->currentWidget();
    QVERIFY(definitionPage->findChild<SqlReadOnlyView *>("returnedDefinitionSql"));
    QVERIFY(definitionPage->findChild<QToolButton *>("formatSqlPreview")->isEnabled());
    QVERIFY(definitionPage->findChild<QToolButton *>("copySqlPreview")->isEnabled());
}

void UiTest::formatterSelectionUndoAndStaleResult() {
    QTemporaryDir dir;SqlEditor editor;
    const QString original="-- preserve prefix\nselect a,b from t where a=1 and b=2;\n-- preserve suffix";
    editor.setPlainText(original);auto cursor=editor.textCursor();const auto start=original.indexOf("select");const auto finish=original.indexOf(";",start)+1;cursor.setPosition(start);cursor.setPosition(finish,QTextCursor::KeepAnchor);editor.setTextCursor(cursor);
    QString message;formatEditorAsync(&editor,quesail::sql::compiler::Dialect::SQLite,dir.filePath("style"),{},[]{return true;},[&](const QString& s){message=s;});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.property("sqlFormatting").toBool(),5000);
    QVERIFY(message.isEmpty());
    QVERIFY(editor.toPlainText().startsWith("-- preserve prefix\nSELECT"));QVERIFY(editor.toPlainText().endsWith("\n-- preserve suffix"));QVERIFY(editor.toPlainText().contains("\nFROM t"));editor.undo();QCOMPARE(editor.toPlainText(),original);
    cursor=editor.textCursor();cursor.clearSelection();editor.setTextCursor(cursor);
    formatEditorAsync(&editor,quesail::sql::compiler::Dialect::SQLite,dir.filePath("style"),{},[]{return true;},[&](const QString& s){message=s;});
    editor.insertPlainText("changed");const auto changed=editor.toPlainText();
    QTRY_VERIFY_WITH_TIMEOUT(!editor.property("sqlFormatting").toBool(),5000);QCOMPARE(editor.toPlainText(),changed);QVERIFY(message.contains("忽略"));
    editor.setPlainText("SELECT 1;");
    formatEditorAsync(&editor,quesail::sql::compiler::Dialect::SQLite,dir.filePath("style"),{},[]{return true;},[&](const QString& s){message=s;});
    QTRY_VERIFY_WITH_TIMEOUT(!editor.property("sqlFormatting").toBool(),5000);
    QCOMPARE(editor.toPlainText(), QString("SELECT 1;"));
    QVERIFY(message.isEmpty());
}

void UiTest::editorFormatsUnfinishedFinalExpression() {
    QTemporaryDir dir;
    SqlEditor editor;
    const QString draft = "select a,b from events where id in (1,2";
    editor.setPlainText(draft);
    QString message;
    formatEditorAsync(&editor, quesail::sql::compiler::Dialect::MySQL, dir.filePath("style"), {},
                      []{ return true; }, [&](const QString &error) { message = error; });
    QTRY_VERIFY_WITH_TIMEOUT(!editor.property("sqlFormatting").toBool(), 5000);
    QVERIFY2(message.isEmpty(), qPrintable(message));
    QVERIFY2(editor.toPlainText().endsWith("(1, 2"), qPrintable(editor.toPlainText()));
    QVERIFY(editor.toPlainText().contains("a, b"));
    editor.undo();
    QCOMPARE(editor.toPlainText(), draft);
}

void UiTest::unifiedSettingsCategoriesTabsAndAtomicSave() {
    QTemporaryDir dir;const auto path=dir.filePath("settings.json");QFile legacy(dir.filePath("sql-format.yaml"));QVERIFY(legacy.open(QIODevice::WriteOnly));legacy.write("IndentWidth: 3\n");legacy.close();QCOMPARE(loadApplicationSettings(path).formatting.indentWidth,3u);
    bool saw=false;
    QTimer::singleShot(0, [&] {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (!dialog) return;
        auto* categories = dialog->findChild<QListWidget*>("settingsCategories");
        auto* pages = dialog->findChild<QStackedWidget*>("settingsPages");
        auto* tabs = dialog->findChild<QTabWidget*>("formatCategoryTabs");
        auto* spin = dialog->findChild<QSpinBox*>("formatIndentWidth");
        auto* search = dialog->findChild<QLineEdit*>("settingsSearch");
        auto* searchResults = dialog->findChild<QListWidget*>("settingsSearchResults");
        auto* split = dialog->findChild<QSplitter*>("preferencePreviewSplit");
        if (categories && pages && tabs && spin && search && searchResults && split) {
            saw = true;
            const auto check = [&](bool passed, const char* detail) {
                if (!passed) qWarning("Settings check failed: %s", detail);
                saw &= passed;
            };
            check(dialog->windowTitle() == "首选项" && categories->count() == 13 && pages->count() == 13 &&
                  categories->item(9)->text() == "对象导航" &&
                  categories->item(aiSettingsCategory)->text() == "AI" &&
                  categories->item(aboutSettingsCategory)->text() == "关于我们" &&
                  tabs->count() == 4 && categories->currentRow() == 3 &&
                  !categories->item(3)->icon().pixmap(16, 16).isNull(), "initial format page and category icons");
            dialog->resize(1120, 700);
            QCoreApplication::processEvents();
            check(split->orientation() == Qt::Horizontal, "wide preview alignment");
            const auto screenshot = qEnvironmentVariable("QUESAIL_SETTINGS_SCREENSHOT");
            if (!screenshot.isEmpty()) {
                QTest::qWait(350);
                check(dialog->grab().save(screenshot), "save preview screenshot");
            }
            dialog->resize(800, 650);
            QCoreApplication::processEvents();
            check(split->orientation() == Qt::Vertical, "narrow preview alignment");
            search->setFocus();
            search->setText("函数 / 过程参数");
            check(searchResults->isVisible() && searchResults->count() == 1, "find format parameter setting");
            QTest::keyClick(search, Qt::Key_Return);
            check(pages->currentIndex() == 3 && tabs->currentIndex() == 3, "jump to format subcategory");
            QCoreApplication::processEvents();
            search->setFocus();
            search->setText("自动补全的最短前缀");
            check(searchResults->count() == 1, "find editor field from formatting");
            check(searchResults->currentItem() &&
                  searchResults->currentItem()->text().startsWith("自动补全的最短前缀"),
                  "select the matching editor field");
            QTest::keyClick(search, Qt::Key_Return);
            check(pages->currentIndex() == 1 && search->text().isEmpty(), "jump from formatting to editor field");
            dialog->findChild<QSpinBox*>("settingsEditorFontSize")->setValue(16);
            dialog->findChild<QSpinBox*>("settingsEditorIndentWidth")->setValue(2);
            auto* wrap = dialog->findChild<QCheckBox*>("settingsEditorWordWrap");
            QTest::mouseClick(wrap, Qt::LeftButton);
            check(wrap->isChecked(), "toggle changes the setting");
            spin->setValue(4);
            auto *semis = dialog->findChild<QCheckBox*>("formatBreakBeforeSemicolon");
            check(semis && !semis->isChecked(), "keep semicolons inline by default");
            if (semis) semis->setChecked(true);
            dialog->findChild<QCheckBox*>("settingsEditorCompletion")->setChecked(false);
            auto *acceptOnEnter = dialog->findChild<QCheckBox*>("settingsCompletionAcceptOnEnter");
            check(acceptOnEnter && acceptOnEnter->isChecked(), "Enter accepts candidates by default");
            if (acceptOnEnter) acceptOnEnter->setChecked(false);
            auto *uppercase = dialog->findChild<QCheckBox*>("settingsUppercaseKeywordsOnSpace");
            check(uppercase && !uppercase->isChecked(), "keyword capitalization on space is opt-in");
            if (uppercase) uppercase->setChecked(true);
            auto *qualify = dialog->findChild<QCheckBox*>("settingsCompletionQualifyWithAlias");
            check(qualify && !qualify->isChecked(), "optional alias qualification is off by default");
            if (qualify) qualify->setChecked(true);
            auto *sequences = dialog->findChild<QCheckBox*>("settingsCompletionSequenceNames");
            check(sequences && sequences->isChecked(), "sequence suggestions enabled by default");
            if (sequences) sequences->setChecked(false);
            auto *prefixOnly = dialog->findChild<QCheckBox*>("settingsCompletionPrefixOnly");
            check(prefixOnly && !prefixOnly->isChecked(), "prefix-only completion is opt-in");
            if (prefixOnly) prefixOnly->setChecked(true);
            dialog->findChild<QSpinBox*>("settingsCompletionMinPrefix")->setValue(3);
            auto *queryStatements = dialog->findChild<QSpinBox*>("settingsQueryStatementLimit");
            auto *fileStatements = dialog->findChild<QSpinBox*>("settingsSqlFileStatementLimit");
            check(queryStatements->value() == 200, "default query batch limit");
            check(fileStatements->value() == 100000, "default SQL file statement limit");
            queryStatements->setValue(240);
            fileStatements->setValue(4096);
            dialog->findChild<QSpinBox*>("settingsOptimizerAssumedRows")->setValue(33333);
            dialog->findChild<QSpinBox*>("settingsOptimizerTimeMs")->setValue(1500);
            dialog->findChild<QCheckBox*>("settingsOptimizerHep")->setChecked(false);
            search->setText("保活间隔");
            check(searchResults->count() == 1, "find SSH keepalive setting");
            QTest::keyClick(search, Qt::Key_Return);
            check(categories->currentItem()->text() == "SSH" && pages->currentIndex() == 7,
                  "jump to SSH preferences");
            dialog->findChild<QSpinBox*>("settingsSshKeepAlive")->setValue(55);
            auto *cursor = dialog->findChild<QComboBox*>("settingsSshCursorStyle");
            cursor->setCurrentIndex(cursor->findData(int(SshCursorStyle::Bar)));
            dialog->findChild<QCheckBox*>("settingsSshCursorBlink")->setChecked(false);
            search->setText("输出字号");
            check(searchResults->count() == 1, "find console output font");
            QTest::keyClick(search, Qt::Key_Return);
            check(categories->currentItem()->text() == "数据库命令行" && pages->currentIndex() == 8,
                  "jump to database console preferences");
            dialog->findChild<QSpinBox*>("settingsConsoleInputFontSize")->setValue(15);
            dialog->findChild<QSpinBox*>("settingsConsoleOutputFontSize")->setValue(18);
            dialog->findChild<QSpinBox*>("settingsConsoleInputLines")->setValue(410);
            dialog->findChild<QSpinBox*>("settingsConsoleResultRows")->setValue(750);
            dialog->findChild<QSpinBox*>("settingsConsoleRetainedLines")->setValue(850);
        }
        dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Save)->click();
    });
    QVERIFY(editApplicationSettings(nullptr,path,quesail::sql::compiler::Dialect::PostgreSQL,"select a,b from t;",3));QVERIFY(saw);auto saved=loadApplicationSettings(path);QCOMPARE(saved.formatting.indentWidth,4u);QCOMPARE(saved.editorFontSize,16);QCOMPARE(saved.editorIndentWidth,2);QVERIFY(saved.editorWordWrap);QVERIFY(!saved.editorCompletion);QCOMPARE(saved.completionMinPrefix,3);QCOMPARE(saved.optimizerAssumedRows,33333);QVERIFY(!saved.optimizerHep);QVERIFY(!optimizationOptions(saved).heuristic.enabled);QCOMPARE(optimizationOptions(saved).maxTimeMs,std::size_t(1500));
    QVERIFY(saved.formatting.breakBeforeSemicolon);
    QCOMPARE(saved.queryStatementLimit, 240);
    QCOMPARE(saved.sqlFileStatementLimit, 4096);
    QCOMPARE(saved.sshDefaults.keepAliveSeconds,55);
    QCOMPARE(saved.sshCursorStyle,SshCursorStyle::Bar);
    QVERIFY(!saved.sshCursorBlink);
    QVERIFY(!saved.completionAcceptOnEnter);
    QVERIFY(saved.uppercaseKeywordsOnSpace);
    QVERIFY(saved.completionQualifyWithAlias);
    QVERIFY(!saved.completionSequenceNames);
    QVERIFY(saved.completionPrefixOnly);
    QCOMPARE(saved.databaseConsole.inputFontSize, 15);
    QCOMPARE(saved.databaseConsole.outputFontSize, 18);
    QCOMPARE(saved.databaseConsole.inputLines, 410);
    QCOMPARE(saved.databaseConsole.resultRows, 750);
    QCOMPARE(saved.databaseConsole.retainedLines, 850);
    QFile file(path);QVERIFY(file.open(QIODevice::ReadOnly));const auto bytes=file.readAll();file.close();
    QTimer::singleShot(0,[&]{auto* dialog=qobject_cast<QDialog*>(QApplication::activeModalWidget());if(!dialog)return;dialog->findChild<QSpinBox*>("formatIndentWidth")->setValue(7);dialog->reject();});
    QVERIFY(!editApplicationSettings(nullptr,path,quesail::sql::compiler::Dialect::PostgreSQL,"select 1;"));QVERIFY(file.open(QIODevice::ReadOnly));QCOMPARE(file.readAll(),bytes);file.close();
    MainWindow window(withSqliteFixture(dir.path()));auto* pane=dynamic_cast<QueryPane*>(window.findChild<QTabWidget*>("queryTabs")->currentWidget());QVERIFY(pane);QCOMPARE(pane->editor->font().pointSize(),16);QCOMPARE(pane->editor->lineWrapMode(),QPlainTextEdit::WidgetWidth);pane->editor->setPlainText("select 1");pane->editor->indentLines();QVERIFY(pane->editor->toPlainText().startsWith("  select"));
    QVERIFY(window.findChild<QAction*>("applicationSettingsAction"));QVERIFY(!window.findChild<QAction*>("sqlFormatSettingsAction"));
}

void UiTest::sqlFontSettingUpdatesOpenAndNewSqlViews() {
    QTemporaryDir dir;
    MainWindow window(withSqliteFixture(dir.path()));
    window.show();
    auto *tabs = window.findChild<QTabWidget *>("queryTabs");
    auto *pane = qobject_cast<QueryPane *>(tabs->currentWidget());
    auto *settings = window.findChild<QAction *>("applicationSettingsAction");
    QVERIFY(pane);
    QVERIFY(settings);
    const auto restoreUiFont = qScopeGuard([] { quesail::ui::setActiveUiFont({}, 12); });
    const auto bundled = quesail::ui::bundledUiFontFamilies();
    QVERIFY(bundled.contains(QStringLiteral("Inter")));
    QVERIFY(bundled.contains(QStringLiteral("LXGW Neo XiHei")));
    QVERIFY(quesail::ui::resolvedUiFontFamilyCss(QString{}).contains(QStringLiteral("LXGW Neo XiHei")));
    QVERIFY(quesail::ui::resolvedUiFontFamilyCss(QStringLiteral("Inter")).startsWith(QStringLiteral("\"Inter\",")));
    const auto oldFont = pane->editor->font();
    const auto oldText = pane->editor->toPlainText();
    QString chosen;
    bool previewMatches = false;
    QTimer::singleShot(0, &window, [&] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog)
            return;
        auto *families = dialog->findChild<QComboBox *>("settingsEditorFontFamily");
        auto *preview = dialog->findChild<SqlReadOnlyView *>("settingsSqlAppearancePreview");
        if (!families || !preview) {
            dialog->reject();
            return;
        }
        for (int i = 1; i < families->count(); ++i)
            if (families->itemData(i).toString().compare(oldFont.family(), Qt::CaseInsensitive)) {
                families->setCurrentIndex(i);
                chosen = families->currentData().toString();
                break;
            }
        dialog->findChild<QSpinBox *>("settingsEditorFontSize")->setValue(19);
        auto *uiFamilies = dialog->findChild<QComboBox *>("settingsUiFontFamily");
        auto *uiSize = dialog->findChild<QSpinBox *>("settingsUiFontSize");
        auto *uiImport = dialog->findChild<QPushButton *>("settingsImportUiFont");
        if (!uiFamilies || !uiSize || !uiImport) {
            dialog->reject();
            return;
        }
        const int xihaiIdx = uiFamilies->findData(QStringLiteral("LXGW Neo XiHei"));
        if (xihaiIdx < 0) {
            dialog->reject();
            return;
        }
        uiFamilies->setCurrentIndex(xihaiIdx);
        uiSize->setValue(14);
        previewMatches = preview->font().pointSize() == 19 &&
            preview->font().family().compare(chosen, Qt::CaseInsensitive) == 0 &&
            pane->editor->font() == oldFont;
        dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
    });
    settings->trigger();
    QVERIFY(!chosen.isEmpty());
    QVERIFY(previewMatches);
    const auto savedPrefs = loadApplicationSettings(quesail::localStorePath(dir.path()));
    QCOMPARE(savedPrefs.editorFontFamily, chosen);
    QCOMPARE(savedPrefs.uiFontFamily, QStringLiteral("LXGW Neo XiHei"));
    QCOMPARE(savedPrefs.uiFontSize, 14);
    QCOMPARE(quesail::ui::currentUiFontFamily(), QStringLiteral("LXGW Neo XiHei"));
    QCOMPARE(quesail::ui::currentUiFontSizePx(), 14);
    QCOMPARE(pane->editor->font().pointSize(), 19);
    QCOMPARE(pane->editor->font().family().compare(chosen, Qt::CaseInsensitive), 0);
    QCOMPARE(pane->editor->toPlainText(), oldText);
    QCOMPARE(pane->generatedSql->document()->defaultFont().pointSize(), 19);
    QVERIFY(pane->messages != nullptr);

    QDialog lateDialog(&window);
    auto *latePreview = new SqlReadOnlyView(&lateDialog);
    QCOMPARE(latePreview->font().pointSize(), 19);
    latePreview->setSourceSql("SELECT 42;");
    pane->messages->appendSql("SQL trace", "SELECT 42;");
    pane->messages->appendPlainText("SELECT here is ordinary status text");
    QVERIFY(pane->messages->toPlainText().contains("SELECT 42;"));
    QTRY_VERIFY(!latePreview->document()->firstBlock().layout()->formats().isEmpty());
    QVERIFY(pane->messages->toPlainText().contains("SELECT here is ordinary status text"));
}

void UiTest::pgCronTasksOpenFromTheEventsDesigner() {
    using namespace quesail;
    bool configured = false;
    const auto port = qEnvironmentVariableIntValue("QUESAIL_TEST_PG_CRON_PORT", &configured);
    if (!configured || port <= 0 || port > 65535)
        QSKIP("Set QUESAIL_TEST_PG_CRON_PORT to a disposable localhost pg_cron instance");
    ConnectionProfile profile;
    profile.id = "owned-pg-cron-ui";
    profile.driver = DatabaseKind::PostgreSQL;
    profile.host = "127.0.0.1";
    profile.port = port;
    profile.user = "postgres";
    profile.database = "postgres";
    profile.tls = false;
    profile.advanced.connectTimeout = 3;
    auto database = connectDatabase(profile);
    const auto extension = database->execute("CREATE EXTENSION IF NOT EXISTS pg_cron", {}, cancellation());
    QVERIFY2(extension.error.isEmpty(), qPrintable(extension.error));
    QTemporaryDir directory;
    profile.name = "Owned pg_cron";
    profile.credentialSource = CredentialSource::Passwordless;
    ProfileStore(localStorePath(directory.path())).save({profile});
    const auto name = "quesail_ui_" + QUuid::createUuid().toString(QUuid::Id128).left(8);
    const QString sql = "SELECT 'owned fixture';";
    {
        MainWindow window(withSqliteFixture(directory.path()));
        window.resize(1300, 720);
        window.show();
        auto *workbench = window.findChild<QTabWidget *>("queryTabs");
        auto *entry = window.findChild<QToolButton *>("browse_events");
        auto *connections = window.findChild<QTreeWidget *>("connectionTree");
        QVERIFY(workbench && entry && connections);
        QTreeWidgetItem *target = nullptr;
        for (int i = 0; i < connections->topLevelItemCount(); ++i) {
            auto *item = connections->topLevelItem(i);
            if (item->data(0, Qt::UserRole).toString() == profile.id) target = item;
        }
        QVERIFY(target);
        connections->setCurrentItem(target);
        const auto initialCount = workbench->count();
        QTRY_VERIFY(entry->isEnabled());
        entry->click();
        QTRY_VERIFY(dynamic_cast<ScheduledJobsPane *>(workbench->currentWidget()));
        auto *list = static_cast<ScheduledJobsPane *>(workbench->currentWidget());
        auto *create = list->findChild<QToolButton *>("newScheduledJob");
        QVERIFY(create);
        QTRY_VERIFY(create->isEnabled());
        create->click();
        auto *draft = dynamic_cast<ScheduledJobEditor *>(workbench->currentWidget());
        QVERIFY(draft);
        QCOMPARE(workbench->count(), initialCount + 2);
        QVERIFY(!QApplication::activeModalWidget());
        auto *body = draft->findChild<SqlEditor *>("scheduledJobBody");
        auto *save = draft->findChild<QPushButton *>("saveScheduledJob");
        QVERIFY(body && save);
        QVERIFY(!save->isEnabled());
        QVERIFY(!draft->hasDraftChanges());
        draft->findChild<QLineEdit *>("scheduledJobName")->setText(name);
        body->setPlainText(sql);
        workbench->setCurrentWidget(list);
        workbench->setCurrentWidget(draft);
        QVERIFY(draft->hasDraftChanges());
        QCOMPARE(body->toPlainText(), sql);
        QVERIFY(window.close());
    }
    {
        MainWindow window(withSqliteFixture(directory.path()));
        window.show();
        auto *workbench = window.findChild<QTabWidget *>("queryTabs");
        auto *draft = dynamic_cast<ScheduledJobEditor *>(window.findChild<QWidget *>("scheduledJobPane"));
        auto *list = dynamic_cast<ScheduledJobsPane *>(window.findChild<QWidget *>("scheduledJobsPane"));
        QVERIFY(workbench && draft && list);
        const auto originalCount = workbench->count();
        QCOMPARE(workbench->currentWidget(), draft);
        QCOMPARE(draft->findChild<SqlEditor *>("scheduledJobBody")->toPlainText(), sql);
        auto *editor = draft->findChild<QTabWidget *>("scheduledJobEditor");
        auto *preview = draft->findChild<SqlReadOnlyView *>("scheduledJobSqlPreview");
        auto *save = draft->findChild<QPushButton *>("saveScheduledJob");
        QVERIFY(editor && preview && save);
        editor->setCurrentWidget(preview->parentWidget());
        auto *lineNumbers = preview->findChild<QWidget *>("sqlLineNumbers");
        QVERIFY(lineNumbers && lineNumbers->isVisible());
        QVERIFY(preview->toPlainText().contains("cron.schedule_in_database"));
        QVERIFY(save->isEnabled());
        save->click();
        QTRY_COMPARE(workbench->count(), originalCount - 1);
        workbench->setCurrentWidget(list);
        list->findChild<QToolButton *>("refreshScheduledJobs")->click();
        auto *table = list->findChild<QTableView *>("scheduledJobsTable");
        QVERIFY(table);
        const auto hasJob = [&] {
            for (int row = 0; row < table->model()->rowCount(); ++row)
                if (table->model()->index(row, 0).data().toString() == name)
                    return true;
            return false;
        };
        QTRY_VERIFY_WITH_TIMEOUT(hasJob(), 10000);
    }
    const auto cleanup = database->execute("SELECT cron.unschedule('" + name + "')", {}, cancellation());
    QVERIFY2(cleanup.error.isEmpty(), qPrintable(cleanup.error));
}

void UiTest::restoredMysqlEventListShowsCommandIconsWithoutConnecting() {
    using namespace quesail;
    QTemporaryDir directory;
    const auto path = localStorePath(directory.path());
    ConnectionProfile profile;
    profile.id = "owned-event-toolbar";
    profile.name = "Owned event toolbar";
    profile.driver = DatabaseKind::MySQL;
    profile.host = "127.0.0.1";
    profile.port = 9;
    profile.database = "owned";
    ProfileStore(path).save({profile});
    const QJsonObject tab{{"kind", "mysqlEventList"}, {"profileId", profile.id}, {"database", profile.database}};
    LocalStore(path).putDocument("workspace-session",
        QJsonDocument(QJsonObject{{"queries", QJsonArray{tab}}, {"active", 0}}).toJson());

    MainWindow window(withSqliteFixture(directory.path()));
    const auto* tabs = window.findChild<QTabWidget*>("queryTabs");
    auto* pane = qobject_cast<QueryPane*>(tabs->currentWidget());
    QVERIFY(pane && pane->property("mysqlEventList").toBool());
    QCOMPARE(pane->run->icon().cacheKey(),
             quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Refresh, false, Qt::white).cacheKey());
    for (const auto* name : {"newServerEvent", "viewServerEventDefinition", "editServerEvent",
                              "eventENABLE", "eventDISABLE", "eventDROP"}) {
        const auto* button = pane->findChild<QToolButton*>(name);
        QVERIFY2(button && !button->icon().isNull(), name);
    }
    QCOMPARE(window.findChild<QueryService*>()->sessionCount(), 0);
}

void UiTest::mysqlEventFormValidatesAndPreviewsSql() {
    using namespace quesail;
    ConnectionProfile profile;
    profile.driver = DatabaseKind::MySQL;
    profile.database = "owned_schema";
    MysqlEventDefinition original;
    original.database = profile.database;
    original.timeZone = "+00:00";
    QueryService service;
    QTabWidget workbench;
    auto *eventPane = new MysqlEventPane(profile, original, service);
    workbench.addTab(eventPane, "新建事件");
    workbench.resize(800, 600);
    workbench.show();
    auto &dialog = *eventPane;
    QCOMPARE(workbench.currentWidget(), eventPane);
    QVERIFY(!QApplication::activeModalWidget());
    QVERIFY(!eventPane->hasDraftChanges());
    auto *tabs = dialog.findChild<QTabWidget *>("mysqlEventTabs");
    auto *preview = dialog.findChild<SqlReadOnlyView *>("mysqlEventSqlPreview");
    auto *save = dialog.findChild<QAbstractButton *>("saveMysqlEvent");
    QVERIFY(tabs && preview && save);
    QStringList names;
    for (int i = 0; i < tabs->count(); ++i)
        names << tabs->tabText(i);
    QCOMPARE(names, QStringList({"定义", "计划", "注释", "SQL 预览"}));
    QVERIFY(!save->isEnabled());
    dialog.findChild<QLineEdit *>("mysqlEventName")->setText("event_with_`_quote");
    dialog.findChild<SqlEditor *>("mysqlEventBody")->setPlainText("BEGIN\n  SET @owned = 1;\nEND;");
    QVERIFY(save->isEnabled());
    QVERIFY(preview->toPlainText().contains("CREATE EVENT `owned_schema`.`event_with_``_quote`"));
    QVERIFY(preview->toPlainText().contains("EVERY 1 DAY"));
    QVERIFY(preview->toPlainText().contains("\nDISABLE\n"));
    tabs->setCurrentIndex(1);
    auto *schedule = dialog.findChild<QComboBox *>("mysqlEventSchedule");
    schedule->setCurrentIndex(schedule->findData(int(MysqlEventSchedule::Once)));
    auto *executeAt = dialog.findChild<QLineEdit *>("mysqlEventExecuteAt");
    QVERIFY(executeAt->isVisible());
    QVERIFY(!dialog.findChild<QLineEdit *>("mysqlEventInterval")->isVisible());
    executeAt->setText("2032-02-30 09:00:00");
    QVERIFY(!save->isEnabled());
    executeAt->setText("2032-02-29 09:00:00");
    QVERIFY(save->isEnabled());
    dialog.findChild<QPlainTextEdit *>("mysqlEventComment")->setPlainText("owner's note");
    tabs->setCurrentIndex(3);
    QVERIFY(preview->findChild<QWidget *>("sqlLineNumbers")->isVisible());
    QVERIFY(preview->toPlainText().contains("ON SCHEDULE AT '2032-02-29 09:00:00'"));
    QVERIFY(preview->toPlainText().contains("COMMENT 'owner''s note'"));
    dialog.findChild<QToolButton *>("copyMysqlEventSql")->click();
    QCOMPARE(QApplication::clipboard()->text(), preview->toPlainText());
}

void UiTest::queryEditorPaintsContinuousMultilineSelection() {
    SqlEditor editor;
    quesail::ui::applyTheme(&editor);
    const QString sql = QStringLiteral("            DO $sample$\n            DECLARE\n            n integer;\n            sequence_name text;\n            -- 注释\n");
    editor.setPlainText(sql);
    editor.resize(510, 260);
    editor.show();
    QApplication::setActiveWindow(&editor);
    editor.setFocus();
    const QColor selected(quesail::activeThemeSpec().editor.selectionBg);
    editor.selectAll();
    QCoreApplication::processEvents();
    const auto image = editor.viewport()->grab().toImage();
    const auto scale = image.devicePixelRatio();
    const auto first = editor.cursorRect(QTextCursor(editor.document()->firstBlock()));
    QTextCursor whitespace(editor.document()->firstBlock());
    whitespace.movePosition(QTextCursor::Right, QTextCursor::MoveAnchor, 6);
    const auto x = qRound(editor.cursorRect(whitespace).left() * scale);
    const auto top = first.top();
    const auto end = editor.cursorRect(QTextCursor(editor.document()->findBlockByNumber(4))).top();
    QVERIFY(end > top);
    if (const auto path = qEnvironmentVariable("QUESAIL_SQL_UI_CAPTURE"); !path.isEmpty())
        QVERIFY(editor.grab().save(QDir(path).filePath("multiline-selection.png")));
    for (int y = qCeil((top + 1) * scale); y < qFloor(end * scale); ++y) {
        const auto color = image.pixelColor(x, y);
        QVERIFY2(color == selected, qPrintable(QString("Unexpected selection color %1 at y=%2 (top=%3)")
            .arg(color.name()).arg(y).arg(top)));
    }
    editor.copy();
    QCOMPARE(QApplication::clipboard()->text(), sql);
}

void UiTest::queryFailureDetailsStayInMessagesWithRedMarkers() {
    QTemporaryDir directory;
    MainWindow window(directory.path(), nullptr, nullptr, false);
    window.show();
    auto *tabs = window.findChild<QTabWidget *>("queryTabs");
    auto *pane = qobject_cast<QueryPane *>(tabs->currentWidget());
    QVERIFY(pane);
    const QString serverError = QStringLiteral("ERROR:  syntax error at or near \"PACKAGE\"\n"
        "LINE 1: CREATE PACKAGE sample AS\n"
        "        ^\n"
        "CONTEXT:  PL/pgSQL function inline_code_block line 118 at EXECUTE");
    quesail::QueryOutcome failure;
    failure.result.error = QStringLiteral("第 1 条语句失败：\n") + serverError;
    pane->applyOutcome(failure, QueryPane::resultSummary(failure.result), nullptr);
    QVERIFY(pane->summary->text().isEmpty());
    QCOMPARE(pane->resultTabs->currentWidget(), static_cast<QWidget *>(pane->messages));
    QVERIFY(pane->messages->toPlainText().contains(serverError));
    pane->messages->setFilterMode(QueryMessages::FilterMode::Failed);
    QCOMPARE(pane->messages->visibleMessageCount(), 1);
    pane->messages->setFilterMode(QueryMessages::FilterMode::Success);
    QCOMPARE(pane->messages->visibleMessageCount(), 0);
    pane->messages->setFilterMode(QueryMessages::FilterMode::All);
    if (const auto path = qEnvironmentVariable("QUESAIL_SQL_UI_CAPTURE"); !path.isEmpty())
        QVERIFY(pane->resultArea->grab().save(QDir(path).filePath("query-failure.png")));

    quesail::QueryOutcome success;
    success.result.affectedRows = 3;
    pane->applyOutcome(success, QueryPane::resultSummary(success.result), nullptr);
    QVERIFY(pane->summary->text().contains("影响 3 行"));
    pane->messages->setFilterMode(QueryMessages::FilterMode::Success);
    QCOMPARE(pane->messages->visibleMessageCount(), 1);
    pane->messages->setFilterMode(QueryMessages::FilterMode::All);
}

void UiTest::queryEditorFoldsSqlWithoutChangingTheDocument() {
    SqlEditor editor;
    const QString sql = "SELECT *\nFROM (\n  SELECT\n    42 AS answer\n) AS item;\nSELECT 7;";
    editor.setPlainText(sql);
    editor.resize(600, 280);
    editor.show();
    auto *gutter = editor.findChild<QWidget *>("sqlLineNumbers");
    QVERIFY(gutter && gutter->isVisible());
    auto *document = editor.document();
    document->setModified(false);
    const auto revision = document->revision();
    QSignalSpy changed(&editor, &QPlainTextEdit::textChanged);
    const auto clickFold = [&](int line) {
        const QTextCursor cursor(document->findBlockByNumber(line));
        const auto y = editor.cursorRect(cursor).center().y();
        QTest::mouseClick(gutter, Qt::LeftButton, Qt::NoModifier, {gutter->width() - 7, y});
    };
    const auto visible = [document](int line) { return document->findBlockByNumber(line).isVisible(); };
    const auto collapse = [&](int header, int body) {
        if (visible(body))
            clickFold(header);
        return !visible(body);
    };
    QTRY_VERIFY(collapse(1, 3));
    QVERIFY(!visible(2));
    QTRY_VERIFY(collapse(0, 1));
    QVERIFY(visible(5));
    QCOMPARE(document->findBlockByNumber(5).blockNumber(), 5);
    clickFold(0);
    QVERIFY(visible(1));
    QVERIFY(!visible(3));
    editor.setTextCursor(QTextCursor(document->findBlockByNumber(3)));
    QVERIFY(visible(3));
    QCOMPARE(editor.textCursor().blockNumber(), 3);
    QCOMPARE(editor.selectedSqlOrAll(), sql);
    QVERIFY(!document->isModified());
    QCOMPARE(document->revision(), revision);
    QCOMPARE(changed.size(), 0);
    QVERIFY(!document->isUndoAvailable());

    const auto start = document->findBlockByNumber(2).position();
    const auto end = document->findBlockByNumber(4).position();
    QTextCursor selection(document);
    selection.setPosition(start);
    selection.setPosition(end, QTextCursor::KeepAnchor);
    editor.setTextCursor(selection);
    QTRY_VERIFY(collapse(0, 3));
    QCOMPARE(editor.textCursor().selectionStart(), start);
    QCOMPARE(editor.textCursor().selectionEnd(), end);
    QCOMPARE(editor.selectedSqlOrAll(), sql.mid(start, end - start));
    QTextCursor tail(document->lastBlock());
    tail.movePosition(QTextCursor::EndOfBlock);
    tail.insertText(" -- independent edit");
    QTest::qWait(250);
    QVERIFY(!visible(3));
    editor.setPlainText("SELECT 21;\nSELECT 22;");
    QVERIFY(visible(1));
}

void UiTest::sqlPreviewsShowLineNumbersAndFoldWithoutLosingSql() {
    SqlReadOnlyView preview;
    const QString sql = "/* 注释\n   detail\n*/\nSELECT\n  42;\nSELECT 9;";
    preview.setSourceSql(sql);
    preview.resize(600, 240);
    preview.show();
    QVERIFY(preview.isReadOnly());
    auto *gutter = preview.findChild<QWidget *>("sqlLineNumbers");
    QVERIFY(gutter && gutter->isVisible());
    QVERIFY(gutter->geometry().right() < preview.viewport()->geometry().left());
    const auto commentBody = preview.document()->findBlockByNumber(1);
    const auto last = preview.document()->lastBlock();
    const auto unfoldedY = preview.cursorRect(QTextCursor(last)).top();
    const auto toggleComment = [&] {
        QTest::mouseClick(gutter, Qt::LeftButton, Qt::NoModifier,
                          {gutter->width() - 7, preview.cursorRect(QTextCursor(preview.document()->firstBlock())).center().y()});
    };
    const auto collapseComment = [&] {
        if (commentBody.isVisible())
            toggleComment();
        return !commentBody.isVisible();
    };
    QTRY_VERIFY(collapseComment());
    QVERIFY(last.isVisible());
    QCOMPARE(last.blockNumber(), 5);
    QTRY_VERIFY(preview.cursorRect(QTextCursor(last)).top() < unfoldedY);
    preview.copySql();
    QCOMPARE(QApplication::clipboard()->text(), sql);
    toggleComment();
    QVERIFY(commentBody.isVisible());
    QTRY_COMPARE(preview.cursorRect(QTextCursor(last)).top(), unfoldedY);

    const auto menuAction = [&](const QString &label) {
        bool triggered = false;
        QTimer choose;
        connect(&choose, &QTimer::timeout, &preview, [&] {
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            if (!menu)
                return;
            for (auto *action : menu->actions()) {
                if (action->text() == label && action->isEnabled()) {
                    action->trigger();
                    triggered = true;
                    break;
                }
            }
            menu->close();
        });
        choose.start(10);
        const QPoint position(10, 10);
        QContextMenuEvent event(QContextMenuEvent::Keyboard, position, preview.viewport()->mapToGlobal(position));
        QCoreApplication::sendEvent(preview.viewport(), &event);
        return triggered;
    };
    QVERIFY(menuAction("折叠全部代码块"));
    QVERIFY(!commentBody.isVisible());
    QVERIFY(!preview.document()->findBlockByNumber(4).isVisible());
    QVERIFY(menuAction("展开全部代码块"));
    QVERIFY(commentBody.isVisible());
    QVERIFY(preview.document()->findBlockByNumber(4).isVisible());
}

void UiTest::objectNavigationPreferencesUpdateLoadedTree() {
    using namespace quesail;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto storePath = localStorePath(directory.path());
    ConnectionProfile profile;
    profile.id = "navigation-fixture";
    profile.name = "Fixture";
    profile.groupId = "navigation-group";
    profile.database = quesail::test::sqliteFixture(directory.path());
    ProfileStore(storePath).saveWorkspace({{profile}, {{profile.groupId, "Owned connections"}}});

    MainWindow window(withSqliteFixture(directory.path()));
    window.show();
    auto *navigation = window.findChild<NavigationPane *>();
    QVERIFY(navigation);
    auto *root = navigation->connectionItem(profile.id);
    QVERIFY(root && root->parent());
    const auto suffix = [](QTreeWidgetItem *item) {
        return item->data(0, Qt::AccessibleDescriptionRole).toString().trimmed();
    };
    QCOMPARE(suffix(root->parent()), QString("(0/1)"));
    const auto defaultNav = loadApplicationSettings(storePath).objectNavigation;
    QVERIFY(defaultNav.showCounts && !defaultNav.showComments && defaultNav.prefetchCounts);
    QVERIFY(!defaultNav.showTableRowCounts);
    ObjectNavigationSettings manualCounts;
    manualCounts.prefetchCounts = false;
    navigation->setObjectNavigationSettings(manualCounts);

    root->parent()->setExpanded(true);
    root->setExpanded(true);
    QTRY_COMPARE(root->childCount(), 1);
    QVERIFY(suffix(root).isEmpty());
    auto *database = root->child(0);
    database->setExpanded(true);
    QTRY_VERIFY(database->childCount() > 0);
    const auto find = [&](const QString &kind) {
        return navigation->findCatalogItem(profile.id, [&](const CatalogNode &n) { return n.kind == kind; });
    };
    auto *tables = find("tables");
    QVERIFY(tables);
    QVERIFY(suffix(tables).isEmpty());
    tables->setExpanded(true);
    QTRY_COMPARE(suffix(tables), QString("2"));
    {
        auto db = connectDatabase(profile);
        const auto result = db->execute("CREATE TABLE owned_navigation_count(id INTEGER)", {}, cancellation());
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
    }
    navigation->expandCatalog(tables, true);
    QTRY_COMPARE(suffix(tables), QString("3"));
    auto *table = find("table");
    QVERIFY(table);
    table->setExpanded(true);
    QTRY_VERIFY(find("columns"));
    auto *columns = find("columns");
    auto *functions = find("functions");
    QVERIFY(columns && functions && !columns->isHidden());
    functions->setExpanded(true);
    QTRY_VERIFY(functions->childCount() > 0);
    auto *builtin = navigation->findCatalogItem(profile.id, [](const CatalogNode &n) {
        return n.kind == "builtin" && n.tableProperties.value("builtin").toBool();
    });
    QVERIFY(builtin && !builtin->isHidden());

    auto *preferences = window.findChild<QAction *>("applicationSettingsAction");
    QVERIFY(preferences);
    bool categoryVisible = false;
    QTimer::singleShot(0, &window, [&] {
        auto *dialog = window.findChild<QDialog *>("applicationSettings");
        if (!dialog) return;
        auto *categories = dialog->findChild<QListWidget *>("settingsCategories");
        auto *system = dialog->findChild<QAbstractButton *>("settingsNavigationShowSystemObjects");
        auto *fields = dialog->findChild<QAbstractButton *>("settingsNavigationShowColumns");
        auto *counts = dialog->findChild<QAbstractButton *>("settingsNavigationShowCounts");
        auto *prefetch = dialog->findChild<QAbstractButton *>("settingsNavigationPrefetchCounts");
        auto *comments = dialog->findChild<QAbstractButton *>("settingsNavigationShowComments");
        auto *buttons = dialog->findChild<QDialogButtonBox *>();
        if (!categories || !system || !fields || !counts || !prefetch || !comments || !buttons) {
            dialog->reject();
            return;
        }
        const auto items = categories->findItems("对象导航", Qt::MatchExactly);
        if (items.isEmpty()) {
            dialog->reject();
            return;
        }
        categories->setCurrentItem(items.first());
        categoryVisible = system->isVisible() && fields->isVisible() &&
                          counts->isVisible() && prefetch->isVisible() && comments->isVisible();
        prefetch->setChecked(false);
        system->setChecked(false);
        fields->setChecked(false);
        counts->setChecked(false);
        comments->setChecked(true);
        buttons->button(QDialogButtonBox::Save)->click();
    });
    preferences->trigger();
    QVERIFY(categoryVisible);
    QCOMPARE(suffix(root->parent()), QString("(1/1)"));
    QVERIFY(suffix(tables).isEmpty());
    QVERIFY(columns->isHidden());
    QVERIFY(builtin->isHidden());
    const auto saved = loadApplicationSettings(storePath).objectNavigation;
    QVERIFY(!saved.showCounts && !saved.showColumns && !saved.showSystemObjects && saved.showComments);
    QVERIFY(!saved.prefetchCounts);

    navigation->setObjectNavigationSettings({});
    QVERIFY(!columns->isHidden() && !builtin->isHidden());
    QCOMPARE(suffix(tables), QString("3"));

    auto *tree = navigation->findChild<QTreeWidget *>("connectionTree");
    QVERIFY(tree);
    const auto tableName = table->text(0);
    QVERIFY(suffix(table).isEmpty());
    columns->setExpanded(true);
    QTRY_VERIFY(!suffix(columns).isEmpty());
    auto node = table->data(0, Qt::UserRole + 2).value<CatalogNode>();
    node.comment = "Catalog annotation";
    table->setData(0, Qt::UserRole + 2, QVariant::fromValue(node));
    ObjectNavigationSettings display;
    display.showComments = true;
    navigation->setObjectNavigationSettings(display);
    QCOMPARE(table->text(0), tableName);
    QCOMPARE(suffix(table), QString("Catalog annotation"));

    auto font = table->font(0);
    font.setPixelSize(16);
    font.setBold(true);
    table->setFont(0, font);
    columns->setFont(0, font);
    QStyleOptionViewItem option;
    option.initFrom(tree);
    option.widget = tree;
    option.rect = QRect(0, 0, 450, 28);
    option.decorationSize = QSize(16, 16);
    QImage row(option.rect.size(), QImage::Format_RGB32);
    const auto containsColor = [&](const QColor &color) {
        for (int y = 0; y < row.height(); ++y)
            for (int x = 0; x < row.width(); ++x) {
                const auto pixel = row.pixelColor(x, y);
                if (qAbs(pixel.red() - color.red()) <= 4 &&
                    qAbs(pixel.green() - color.green()) <= 4 &&
                    qAbs(pixel.blue() - color.blue()) <= 4)
                    return true;
            }
        return false;
    };
    const auto paintRow = [&](QTreeWidgetItem *item) {
        row.fill(Qt::white);
        QPainter painter(&row);
        tree->itemDelegate()->paint(&painter, option, navigation->indexFor(item));
    };
    const auto &themeColors = quesail::activeThemeSpec().colors;
    for (const bool selected : {false, true}) {
        option.state = QStyle::State_Enabled;
        option.state.setFlag(QStyle::State_Selected, selected);
        paintRow(table);
        QVERIFY(containsColor(QColor(themeColors.textMuted)));
        paintRow(columns);
        QVERIFY(containsColor(QColor(themeColors.accentText)));
    }
}

void UiTest::navigationPrefetchesCountsWhileChildFoldersRemainCollapsed() {
    using namespace quesail;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    MainWindow window(withSqliteFixture(directory.path()));
    window.show();
    auto *navigation = window.findChild<NavigationPane *>();
    auto *service = window.findChild<QueryService *>();
    QVERIFY(navigation && service);
    auto *connection = navigation->connectionItem("sqlite-fixture");
    QVERIFY(connection);
    const auto countText = [](const QTreeWidgetItem *item) {
        return item->data(0, Qt::AccessibleDescriptionRole).toString();
    };
    const auto childByKind = [](QTreeWidgetItem *parent, const QString &kind) -> QTreeWidgetItem * {
        for (int i = 0; i < parent->childCount(); ++i) {
            auto *child = parent->child(i);
            if (child->data(0, Qt::UserRole + 2).value<CatalogNode>().kind == kind)
                return child;
        }
        return nullptr;
    };

    connection->setExpanded(true);
    QTRY_COMPARE(connection->childCount(), 1);
    auto *database = connection->child(0);
    database->setExpanded(true);
    QTRY_VERIFY(childByKind(database, "tables"));
    QVERIFY(countText(connection).isEmpty());
    QVERIFY(countText(database).isEmpty());
    auto *tables = childByKind(database, "tables");
    QTRY_COMPARE(countText(tables), QString("2"));
    QVERIFY(!tables->isExpanded());
    QCOMPARE(tables->childCount(), 0);
    const auto sessionCount = service->sessionCount();

    tables->setExpanded(true);
    QTRY_COMPARE(tables->childCount(), 2);
    auto *customers = navigation->findCatalogItem("sqlite-fixture", [](const auto &node) {
        return node.kind == "table" && node.name == "customers";
    });
    QVERIFY(customers);
    customers->setExpanded(true);
    QTRY_VERIFY(childByKind(customers, "columns"));
    QVERIFY(countText(customers).isEmpty());
    auto *columns = childByKind(customers, "columns");
    auto *foreignKeys = childByKind(customers, "foreignKeys");
    QVERIFY(foreignKeys);
    QTRY_COMPARE(countText(columns), QString("4"));
    QTRY_COMPARE(countText(foreignKeys), QString("0"));
    QVERIFY(!columns->isExpanded());
    QCOMPARE(columns->childCount(), 0);
    QCOMPARE(service->sessionCount(), sessionCount);

    ObjectNavigationSettings settings;
    settings.prefetchCounts = false;
    navigation->setObjectNavigationSettings(settings);
    QVERIFY(countText(columns).isEmpty());
    QVERIFY(countText(foreignKeys).isEmpty());
    QCOMPARE(countText(tables), QString("2"));
    customers->setExpanded(false);
    customers->setExpanded(true);
    QVERIFY(countText(columns).isEmpty());

    navigation->setObjectNavigationSettings({});
    QTRY_COMPARE(countText(columns), QString("4"));
    columns->setExpanded(true);
    QTRY_COMPARE(columns->childCount(), 4);
    QCOMPARE(countText(columns), QString("4"));
}

void UiTest::navigationCountsActualObjectsRatherThanFixedSections() {
    using namespace quesail;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    MainWindow window(withSqliteFixture(directory.path()));
    auto *navigation = window.findChild<NavigationPane *>();
    auto *tree = window.findChild<QTreeWidget *>("connectionTree");
    QVERIFY(navigation && tree);
    auto *connection = navigation->connectionItem("sqlite-fixture");
    QVERIFY(connection);
    const auto child = [](QTreeWidgetItem *parent, const QString &kind, const QString &name) {
        CatalogNode node;
        node.kind = kind;
        node.name = name;
        auto *item = new QTreeWidgetItem(parent, {name});
        item->setData(0, Qt::UserRole + 2, QVariant::fromValue(node));
        item->setData(0, Qt::UserRole + 3, true);
        return item;
    };
    const auto countText = [](const QTreeWidgetItem *item) {
        return item->data(0, Qt::AccessibleDescriptionRole).toString();
    };

    auto *schema = child(connection, "schema", "TEST");
    auto *tables = child(schema, "tables", "表");
    auto *group = child(tables, "tableGroup", "Grouped tables");
    child(group, "table", "first_table");
    child(group, "table", "second_table");
    auto *views = child(schema, "views", "视图");
    auto *packages = child(schema, "packages", "包");
    auto *package = child(packages, "package", "NEW_PACKAGE");
    child(package, "packageSpec", "包头");
    child(package, "packageBody", "包体");
    child(schema, "queryLibrary", "查询库");
    auto *service = child(tree->invisibleRootItem(), "connection", "NATS");
    auto *streams = child(service, "natsStreams", "Streams");
    child(streams, "natsStream", "TEST_STREAM");

    navigation->setObjectNavigationSettings({});
    QVERIFY(countText(schema).isEmpty());
    QVERIFY(countText(package).isEmpty());
    QCOMPARE(countText(packages), QString("1"));
    QCOMPARE(countText(tables), QString("2"));
    QCOMPARE(countText(group), QString("2"));
    QCOMPARE(countText(views), QString("0"));
    QVERIFY(countText(service).isEmpty());
    QCOMPARE(countText(streams), QString("1"));
}

void UiTest::exportPreferencesApplyToOpenQueryAndFileFormat() {
    using namespace quesail::ui;
    const QDateTime time(QDate(2026, 11, 27), QTime(21, 2, 3));
    QCOMPARE(exportStem({"QA:/East", {}, "public"}, "查询:结果", time),
             QString("QA__East-public-查询_结果-20261127-210203"));
    QCOMPARE(exportStem({}, "查询脚本", time), QString("Quesail-查询脚本-20261127-210203"));

    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto organization = QCoreApplication::organizationName();
    const auto format = QSettings::defaultFormat();
    const auto restoreSettings = qScopeGuard([&] {
        QCoreApplication::setOrganizationName(organization);
        QSettings::setDefaultFormat(format);
    });
    QCoreApplication::setOrganizationName("Quesail-ExportPrefs-UI-Test");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory.path());
    QVERIFY(QDir(directory.path()).mkdir("exports"));
    const auto folder = directory.filePath("exports");
    MainWindow window(withSqliteFixture(directory.path()));
    window.show();
    auto *tabs = window.findChild<QTabWidget *>("queryTabs");
    QVERIFY(tabs);
    auto *pane = dynamic_cast<QueryPane *>(tabs->currentWidget());
    QVERIFY(pane);
    QCOMPARE(exportDirectory(pane), resolveDownloadDirectory({}, systemDownloadDirectory(), true));

    auto *settings = window.findChild<QAction *>("applicationSettingsAction");
    QVERIFY(settings);
    auto setPreference = [&](bool reset) {
        QTimer::singleShot(0, &window, [&window, folder, reset] {
            auto *dialog = window.findChild<QDialog *>("applicationSettings");
            if (!dialog) return;
            auto *edit = dialog->findChild<QLineEdit *>("settingsExportDirectory");
            auto *resetButton = dialog->findChild<QPushButton *>("settingsResetExportDirectory");
            auto *buttons = dialog->findChild<QDialogButtonBox *>();
            if (!edit || !resetButton || !buttons) { dialog->reject(); return; }
            if (reset) resetButton->click();
            else edit->setText(folder);
            buttons->button(QDialogButtonBox::Save)->click();
        });
        settings->trigger();
    };
    setPreference(false);
    QCOMPARE(exportDirectory(pane), folder);
    const auto storePath = quesail::localStorePath(directory.path());
    QCOMPARE(loadApplicationSettings(storePath).exportDirectory, folder);

    pane->editor->setPlainText("SELECT 7 AS number");
    QSignalSpy complete(&window, &MainWindow::queryFinished);
    window.runCurrent();
    QTRY_COMPARE_WITH_TIMEOUT(complete.size(), 1, 4000);
    QString suggested, initialDirectory;
    QTimer::singleShot(0, &window, [&] {
        auto *dlg = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dlg) dlg = window.findChild<QDialog *>(QStringLiteral("resultExportDialog"));
        if (!dlg) return;
        auto *pathInput = dlg->findChild<QLineEdit *>(QStringLiteral("resultExportPath"));
        auto *fmtBox = dlg->findChild<QComboBox *>(QStringLiteral("resultExportFormat"));
        if (!pathInput || !fmtBox) return;
        const QFileInfo fi(pathInput->text());
        initialDirectory = fi.absolutePath();
        suggested = fi.fileName();
        if (const int idx = fmtBox->findData(QStringLiteral("JSON (*.json)")); idx >= 0)
            fmtBox->setCurrentIndex(idx);
        QMetaObject::invokeMethod(dlg, "accept", Qt::DirectConnection);
    });
    auto *footerExport = pane->findChild<QToolButton *>(QStringLiteral("exportResultFooter")); QVERIFY(footerExport); footerExport->click();
    QCOMPARE(initialDirectory, folder);
    QVERIFY(QRegularExpression(R"(^SQLite test fixture-sqlite-fixture-查询结果-\d{8}-\d{6}\.csv$)").match(suggested).hasMatch());
    auto expected = suggested;
    expected.chop(4);
    expected += ".json";
    QFile result(QDir(folder).filePath(expected));
    QTRY_VERIFY_WITH_TIMEOUT(result.exists(), 4000);
    QVERIFY(result.open(QIODevice::ReadOnly));
    QVERIFY(result.readAll().contains("\"number\""));

    setPreference(true);
    QVERIFY(loadApplicationSettings(storePath).exportDirectory.isEmpty());
    QCOMPARE(exportDirectory(pane), resolveDownloadDirectory({}, systemDownloadDirectory(), true));
}

void UiTest::mysqlWindowsAndDialectErrorsDoNotSuppressOtherStatementCatalogChecks(){
    using namespace quesail;auto snapshot=std::make_shared<MetadataSnapshot>();snapshot->driver=DatabaseKind::MySQL;snapshot->database=snapshot->schema="owned";snapshot->searchPath={"owned"};snapshot->verified=true;snapshot->refreshedMs=QDateTime::currentMSecsSinceEpoch();snapshot->tablesComplete=snapshot->columnsComplete=snapshot->routinesComplete=true;
    MetadataObject table;table.kind="table";table.name="orders";table.schema=table.database="owned";table.key="orders";table.columns={{"id","int",{},1},{"user_id","int",{},2}};snapshot->objects<<table;
    const QString sql="INSERT INTO missing_target(id) SELECT ROW_NUMBER() OVER (ORDER BY id) FROM orders ON CONFLICT(id) DO UPDATE SET id=EXCLUDED.id;\nWITH q AS(SELECT ROW_NUMBER() OVER(PARTITION BY absent ORDER BY id) AS rn FROM orders) SELECT * FROM q JOIN absent_table t ON t.id=q.rn;";
    auto result=checkEditorSql(sql,DatabaseKind::MySQL,"owned","owned",std::make_shared<std::atomic_bool>(false),snapshot);bool dialect=false,tableMissing=false,columnMissing=false;for(const auto& mark:result.diagnostics){if(mark.error && mark.message.contains("ON DUPLICATE"))dialect=true;if(mark.metadata && mark.message.contains("未找到该表"))tableMissing=true;if(mark.metadata && mark.message.contains("absent"))columnMissing=true;QVERIFY(mark.begin>=0 && mark.end<=sql.size());}QVERIFY(dialect);QVERIFY(tableMissing);QVERIFY(columnMissing);
    auto offline=checkEditorSql("SELECT ROW_NUMBER() OVER(ORDER BY id) FROM absent",DatabaseKind::MySQL,"owned","owned",std::make_shared<std::atomic_bool>(false));QVERIFY(offline.diagnostics.isEmpty());QVERIFY(offline.status.contains("表/字段未校验"));
}

void UiTest::mergeChecksBothRelationsUsingCurrentCatalog(){
    using namespace quesail;auto snapshot=std::make_shared<MetadataSnapshot>();snapshot->driver=DatabaseKind::PostgreSQL;snapshot->database="owned";snapshot->schema="public";snapshot->searchPath={"public"};snapshot->verified=true;snapshot->refreshedMs=QDateTime::currentMSecsSinceEpoch();snapshot->tablesComplete=snapshot->columnsComplete=true;
    const QString sql="MERGE INTO missing_target t USING missing_source s ON t.id=s.id WHEN MATCHED THEN UPDATE SET n=s.n;";
    auto result=checkEditorSql(sql,DatabaseKind::PostgreSQL,"owned","public",std::make_shared<std::atomic_bool>(false),snapshot);QStringList missing;
    for(const auto &mark:result.diagnostics)if(mark.metadata && mark.message.contains("未找到该表"))missing<<sql.mid(mark.begin,mark.end-mark.begin);
    QVERIFY(missing.contains("missing_target"));QVERIFY(missing.contains("missing_source"));
}

void UiTest::connectionDialogOffersEncryptedRememberingWithoutKeychain(){
    using namespace quesail;ConnectionProfile legacy;legacy.id="owned-ui-password";legacy.name="Owned";legacy.driver=DatabaseKind::MySQL;legacy.credentialSource=CredentialSource::SystemStore;legacy.savePassword=true;legacy.password="owned-runtime-only";QueryService service;ConnectionDialog dialog(legacy,true,{},service);dialog.show();auto* control=dialog.findChild<QCheckBox*>("saveConnectionPassword");QVERIFY(control && control->isVisible() && control->isEnabled());QVERIFY(!control->isChecked());control->setChecked(true);auto profile=dialog.profile();QCOMPARE(profile.password,legacy.password);QCOMPARE(profile.credentialSource,CredentialSource::LocalEncrypted);QVERIFY(profile.savePassword);control->setChecked(false);QVERIFY(!dialog.profile().savePassword);
}
