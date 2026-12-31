#include "ui_test.hpp"

void UiTest::renameDialogDoesNotClaimUnreadableSavedPasswordWasLoaded(){
    quesail::ConnectionProfile saved;saved.id="owned-unloaded";saved.name="Owned";saved.driver=quesail::DatabaseKind::MySQL;saved.credentialSource=quesail::CredentialSource::LocalEncrypted;saved.savePassword=true;
    quesail::QueryService service;ConnectionDialog dialog(saved,true,{},service);auto result=dialog.profile();QVERIFY(result.savePassword);QVERIFY(result.password.isEmpty());QVERIFY(!result.secretsLoaded);
}

void UiTest::sqliteMigrationKeepsLegacyFilesAndWorkspaceDrafts(){
    using namespace quesail;QTemporaryDir owned;ConnectionProfile p;p.id="owned-migration";p.name="Legacy connection";p.database=quesail::test::sqliteFixture(owned.path());p.groupId="legacy-group";ProfileStore legacy(owned.filePath("connections.json"));legacy.saveWorkspace({{p},{{"legacy-group","Legacy group"}}});ApplicationSettings preferences;preferences.editorFontSize=15;saveApplicationSettings(owned.filePath("settings.json"),preferences);
    QJsonObject draft{{"version",3},{"active",0},{"queries",QJsonArray{QJsonObject{{"kind","query"},{"title","Original draft"},{"profileId",p.id},{"sql","SELECT migration_owned_draft"}}}}};QFile session(owned.filePath("session.json"));QVERIFY(session.open(QIODevice::WriteOnly));const auto sessionBytes=QJsonDocument(draft).toJson();session.write(sessionBytes);session.close();QFile oldProfiles(owned.filePath("connections.json"));QVERIFY(oldProfiles.open(QIODevice::ReadOnly));const auto profileBytes=oldProfiles.readAll();oldProfiles.close();
    {MainWindow window(owned.path());auto* pane=dynamic_cast<QueryPane*>(window.findChild<QTabWidget*>("queryTabs")->currentWidget());QVERIFY(pane);QCOMPARE(pane->editor->toPlainText(),QString("SELECT migration_owned_draft"));QCOMPARE(pane->editor->font().pointSize(),15);QVERIFY(window.close());}
    LocalStore central(localStorePath(owned.path()));QVERIFY(central.document("connections"));QVERIFY(central.document("application-settings"));QVERIFY(central.document("workspace-session"));QVERIFY(session.open(QIODevice::ReadOnly));QCOMPARE(session.readAll(),sessionBytes);QVERIFY(oldProfiles.open(QIODevice::ReadOnly));QCOMPARE(oldProfiles.readAll(),profileBytes);
    auto loaded=ProfileStore(localStorePath(owned.path())).loadWorkspace();QVERIFY(!loaded.groups.isEmpty());QCOMPARE(loaded.groups.front().name,QString("Legacy group"));
}

void UiTest::queryContextHidesRedundantMySqlSchemaAndDropdownStillOpens(){
    using namespace quesail;QTemporaryDir owned;ConnectionProfile mysql;mysql.id="owned-dropdown";mysql.name="Owned MySQL";mysql.driver=DatabaseKind::MySQL;mysql.database="owned";ProfileStore(localStorePath(owned.path())).save({mysql});MainWindow window(withSqliteFixture(owned.path()));window.show();auto* pane=dynamic_cast<QueryPane*>(window.findChild<QTabWidget*>("queryTabs")->currentWidget());pane->connection->setCurrentIndex(pane->connection->findData(mysql.id));QVERIFY(pane->schemaContext->isHidden());QVERIFY(!pane->databaseContext->isHidden());QVERIFY(!window.findChild<QToolButton*>("syncMetadata"));QCOMPARE(window.findChild<QueryService*>()->sessionCount(),0);
    for (const auto *database : {"owned_one", "owned_two"}) {
        pane->databaseContext->setEditText(database);
        QSignalSpy changes(pane, &QueryPane::contextChangeRequested);
        QVERIFY(QMetaObject::invokeMethod(pane->databaseContext->lineEdit(), "editingFinished"));
        QCOMPARE(changes.count(), 1);
        QCOMPARE(pane->database, QString(database));
        pane->connection->setCurrentIndex(pane->connection->findData("sqlite-fixture"));
        QVERIFY(!pane->databaseContext->isEditable());
        pane->connection->setCurrentIndex(pane->connection->findData(mysql.id));
        QVERIFY(pane->databaseContext->isEditable());
    }
    auto* picker = pane->connection->findChild<QLineEdit*>("contextPickerSearch");
    QVERIFY(picker);
    QTest::mouseClick(pane->connection, Qt::LeftButton, {},
                      QPoint(pane->connection->width() - 10, pane->connection->height() / 2));
    QTRY_VERIFY(picker->isVisible());
    QTest::keyClick(picker, Qt::Key_Escape);
    QVERIFY(!picker->isVisible());
    QCOMPARE(pane->profileId, mysql.id);
    quesail::ui::Select select;quesail::ui::applyTheme(&select);select.addItems({"First","Second"});select.resize(180,32);select.show();QTest::mouseClick(&select,Qt::LeftButton,{},QPoint(select.width()-10,select.height()/2));QTRY_VERIFY(select.view()->isVisible());select.hidePopup();
}

void UiTest::namespaceDropKeepsConfirmationOpenUntilServerResult() {
    using namespace quesail;
    NamespaceDropDialog dialog(DatabaseKind::OceanBase, NamespaceKind::Database,
                               "owned", "DROP DATABASE `owned`;", nullptr);
    int calls = 0;
    dialog.setSubmit([&] { ++calls; return true; });
    dialog.show();
    auto* name = dialog.findChild<QLineEdit*>("confirmNamespaceDrop");
    auto* submit = dialog.findChild<QPushButton*>("executeNamespaceDrop");
    QVERIFY(name && submit);
    name->setText("owned");
    submit->click();
    QCOMPARE(calls, 1);
    QVERIFY(dialog.isVisible() && !submit->isEnabled());
    dialog.reject();
    QVERIFY(dialog.isVisible());
    NamespaceResult failure;
    failure.error = "server declined the request";
    dialog.finish(failure);
    QVERIFY(dialog.isVisible() && submit->isEnabled());
    submit->click();
    QCOMPARE(calls, 2);
    NamespaceResult success;
    success.applied = true;
    dialog.finish(success);
    QCOMPARE(dialog.result(), int(QDialog::Accepted));
    QVERIFY(!dialog.isVisible());
}

void UiTest::customJdbcTableDraftRestoresItsDialectAndOriginalColumn() {
    using namespace quesail;
    ConnectionProfile profile;
    profile.driver=DatabaseKind::JdbcX;
    TableDefinition before;
    before.exists=before.detailsLoaded=true;
    before.node.kind="table";
    before.node.name=before.node.object="orders";
    before.node.schema="public";
    before.node.database="app";
    before.node.key="901";
    before.node.detail="TABLE";
    before.node.tableProperties["jdbcTableDesignProduct"]="PostgreSQL";
    before.node.tableProperties["jdbcTableDesignVersion"]="16.3";
    TableColumn column;
    column.name=column.originalName="amount";
    column.type="INTEGER";
    before.columns={column};
    TablePane pane(profile,before.node,true);
    pane.acceptDefinition(before);
    QVERIFY(pane.model->setData(pane.model->index(0,0),"total",Qt::EditRole));
    QVERIFY(pane.canSave());
    QCOMPARE(pane.definition().columns.front().name,"total");

    auto fresh=before.node;
    fresh.detail.clear();
    fresh.key.clear();
    fresh.tableProperties.clear();
    TablePane restored(profile,fresh,true);
    restored.restoreState(pane.sessionState());
    QCOMPARE(restored.originalDefinition().node.key,"901");
    QCOMPARE(restored.originalDefinition().columns.front().name,"amount");
    QCOMPARE(restored.definition().columns.front().name,"total");
    QVERIFY(restored.dirty());
    QVERIFY(restored.canSave());
    QVERIFY(restored.sql->toPlainText().contains("RENAME COLUMN \"amount\" TO \"total\""));
}

void UiTest::tableDraftTriggerFollowsTableNameAndShowsPrimaryKey() {
    using namespace quesail;
    ConnectionProfile profile;
    profile.driver = DatabaseKind::OceanBase;
    CatalogNode node;
    node.kind = "table";
    node.database = "owned";
    node.name = node.object = "first_name";
    TablePane pane(profile, node, false);
    auto* name = pane.findChild<QLineEdit*>("tableName");
    auto* trigger = pane.findChild<QPlainTextEdit*>("tableTriggerSql");
    QVERIFY(name && trigger);
    QVERIFY(!qvariant_cast<QIcon>(pane.model->index(0, 0).data(Qt::DecorationRole)).isNull());
    pane.focusObject("trigger", {}, 1);
    QVERIFY(trigger->toPlainText().contains("ON `owned`.`first_name`"));
    trigger->setPlainText(trigger->toPlainText().replace("SET @quesail_trigger_seen = 1;",
        "SET @quesail_trigger_seen = 'owned.first_name';"));
    name->setText("renamed");
    QVERIFY(trigger->toPlainText().contains("ON `owned`.`renamed`"));
    QVERIFY(trigger->toPlainText().contains("'owned.first_name'"));
    auto* feedback = pane.findChild<QLabel*>("tableDesignMessage");
    QVERIFY(feedback);
    QCOMPARE(feedback->property("level").toString(), QString("warning"));
}

void UiTest::namespaceDropDialogRequiresTheExactName() {
    using namespace quesail;
    NamespaceDropDialog dialog(DatabaseKind::PostgreSQL, NamespaceKind::Schema,
                               "Owned Schema", "DROP SCHEMA \"Owned Schema\";", nullptr);
    auto* preview = dialog.findChild<QPlainTextEdit*>("dropNamespaceSqlPreview");
    QVERIFY(preview && preview->isReadOnly());
    QCOMPARE(preview->lineWrapMode(), QPlainTextEdit::WidgetWidth);
    const auto screenshots = qEnvironmentVariable("QUESAIL_DATABASE_DIALOG_PREVIEW_DIR");
    if (!screenshots.isEmpty()) {
        NamespaceDropDialog database(DatabaseKind::MySQL, NamespaceKind::Database,
                                     "workbench_dev", "DROP DATABASE `workbench_dev`;", nullptr);
        database.show();
        QApplication::processEvents();
        QVERIFY(database.grab().save(QDir(screenshots).filePath("delete-database.png")));
    }
    auto *name = dialog.findChild<QLineEdit *>("confirmNamespaceDrop");
    auto *drop = dialog.findChild<QPushButton *>("executeNamespaceDrop");
    QVERIFY(name && drop);
    name->setText("owned schema");
    QVERIFY(!drop->isEnabled());
    dialog.accept();
    QCOMPARE(dialog.result(), int(QDialog::Rejected));
    name->setText("Owned Schema");
    QVERIFY(drop->isEnabled());
    drop->click();
    QCOMPARE(dialog.result(), int(QDialog::Accepted));
}

void UiTest::missingJoinedTablesAreMarkedEvenWithAnInvalidAlias(){
    using namespace quesail;auto snapshot=std::make_shared<MetadataSnapshot>();snapshot->driver=DatabaseKind::MySQL;snapshot->database="owned";snapshot->searchPath={"owned"};snapshot->verified=true;snapshot->refreshedMs=QDateTime::currentMSecsSinceEpoch();snapshot->tablesComplete=snapshot->columnsComplete=true;
    const QString sql="SELECT *\nFROM abc a\nLEFT JOIN cccc c2\nON a.b=c.df\nWHERE 1=4;";
    auto result=checkEditorSql(sql,DatabaseKind::MySQL,"owned",{},std::make_shared<std::atomic_bool>(false),snapshot);QStringList missing;for(const auto& mark:result.diagnostics)if(mark.metadata && mark.message.contains("未找到该表"))missing<<sql.mid(mark.begin,mark.end-mark.begin);QVERIFY(missing.contains("abc"));QVERIFY(missing.contains("cccc"));QVERIFY(result.status.contains("对象提示"));
    snapshot->verified=false;result=checkEditorSql(sql,DatabaseKind::MySQL,"owned",{},std::make_shared<std::atomic_bool>(false),snapshot);for(const auto& mark:result.diagnostics)QVERIFY(!mark.metadata);QVERIFY(result.status.contains("表/字段未校验"));
}

void UiTest::trailingInvalidStatementKeepsEarlierTableChecksAndVisibleRedWaves(){
    using namespace quesail;auto snapshot=std::make_shared<MetadataSnapshot>();snapshot->driver=DatabaseKind::MySQL;snapshot->database="hello";snapshot->searchPath={"hello"};snapshot->verified=true;snapshot->refreshedMs=QDateTime::currentMSecsSinceEpoch();snapshot->tablesComplete=snapshot->columnsComplete=snapshot->routinesComplete=true;
    const QString text="-- 示例 SQL\nSELECT o.id, c.name\nFROM orders AS o\nJOIN customers AS c ON c.id=o.customer_id;\n\na";
    auto cancel=std::make_shared<std::atomic_bool>(false);auto checked=checkEditorSql(text,DatabaseKind::MySQL,"hello",{},cancel,snapshot);QStringList missing;bool syntax=false;for(const auto& mark:checked.diagnostics){if(mark.metadata)missing<<text.mid(mark.begin,mark.end-mark.begin);else if(mark.error)syntax=true;}QVERIFY(missing.contains("orders"));QVERIFY(missing.contains("customers"));QVERIFY(syntax);QVERIFY(checked.status.contains("对象提示"));
    auto barrier=checkEditorSql("SELECT * FROM orders; a; SELECT * FROM later_table;",DatabaseKind::MySQL,"hello",{},cancel,snapshot);missing.clear();for(const auto& mark:barrier.diagnostics)if(mark.metadata)missing<<mark.message;QVERIFY(std::any_of(missing.begin(),missing.end(),[](const auto& message){return message.contains("orders");}));QVERIFY(std::none_of(missing.begin(),missing.end(),[](const auto& message){return message.contains("later_table");}));
    auto ddl=checkEditorSql("SELECT * FROM orders; CREATE TABLE orders(id int); SELECT id FROM orders;",DatabaseKind::MySQL,"hello",{},cancel,snapshot);int missingBeforeDeclaration=0;for(const auto& mark:ddl.diagnostics)if(mark.metadata && mark.message.contains("未找到该表")){++missingBeforeDeclaration;QVERIFY(mark.begin<20);}QCOMPARE(missingBeforeDeclaration,1);
    snapshot->verified=false;auto disk=checkEditorSql(text,DatabaseKind::MySQL,"hello",{},cancel,snapshot);for(const auto& mark:disk.diagnostics)QVERIFY(!mark.metadata);snapshot->verified=true;
    SqlEditor editor;editor.resize(900,420);editor.applyPreferences(14,2,false);editor.setDiagnosticContext(DatabaseKind::MySQL,"hello",{});editor.setMetadataSnapshot(snapshot);editor.setPlainText(text);editor.show();QTRY_VERIFY_WITH_TIMEOUT(editor.diagnostics().size()>=3,4000);QVERIFY(editor.diagnosticAtPosition(text.indexOf("orders")).contains("未找到该表"));
    QTextCursor cursor(editor.document());cursor.setPosition(text.indexOf("orders"));const auto start=editor.cursorRect(cursor);cursor.setPosition(text.indexOf("orders")+6);const auto finish=editor.cursorRect(cursor);auto raster=editor.viewport()->grab().toImage();const auto scale=qreal(raster.width())/editor.viewport()->width();int pixels=0;
    for(int y=qMax(0,qRound((start.bottom()-5)*scale));y<qMin(raster.height(),qRound((start.bottom()+2)*scale));++y)for(int x=qMax(0,qRound(start.left()*scale));x<qMin(raster.width(),qRound(finish.left()*scale));++x){const auto color=raster.pixelColor(x,y);if(color.red()>140 && color.green()<95 && color.blue()<125)++pixels;}QVERIFY2(pixels>15,"Expected a clearly visible red wave below orders");
    const auto capture=qEnvironmentVariable("QUESAIL_TEST_DIAGNOSTIC_SCREENSHOT");if(!capture.isEmpty())QVERIFY(editor.grab().save(capture));
}

void UiTest::fullwidthCommaIsVisibleAndDoesNotHideMissingTablesInTheSameStatement(){
    using namespace quesail;auto snapshot=std::make_shared<MetadataSnapshot>();snapshot->driver=DatabaseKind::MySQL;snapshot->database="hello";snapshot->searchPath={"hello"};snapshot->verified=true;snapshot->refreshedMs=QDateTime::currentMSecsSinceEpoch();snapshot->tablesComplete=snapshot->columnsComplete=snapshot->routinesComplete=true;
    const QString text=QString::fromUtf8(R"SQL(-- SQLite test fixture · 100,000 条订单

SELECT
  o.order_no,
  c.name AS
  -- 选中一条 SQL 运行，或运行当前编辑器全部内容
  customer，
  c.city,
  o.status,
  ROUND(o.total_cents / 100.0, 2) AS amount,
  o.created_at
FROM orders AS o
JOIN customers AS c
ON c.id = o.customer_id
WHERE o.status = 'paid'
ORDER BY o.id DESC
LIMIT 100;
a
)SQL");
    auto cancel=std::make_shared<std::atomic_bool>(false);auto checked=checkEditorSql(text,DatabaseKind::MySQL,"hello",{},cancel,snapshot);QStringList missing;bool comma=false,tail=false;
    for(const auto& mark:checked.diagnostics){if(mark.metadata)missing<<text.mid(mark.begin,mark.end-mark.begin);if(mark.message.startsWith("疑似中文")){QCOMPARE(mark.begin,text.lastIndexOf(QChar(0xff0c)));QCOMPARE(mark.end,mark.begin+1);QVERIFY(mark.error);comma=true;}if(mark.error && text.mid(mark.begin,mark.end-mark.begin)=="a")tail=true;}
    QVERIFY(comma);QVERIFY(tail);QVERIFY(missing.contains("orders"));QVERIFY(missing.contains("customers"));QVERIFY(checked.status.contains("对象提示"));
    auto offline=checkEditorSql(text,DatabaseKind::MySQL,"hello",{},cancel);QVERIFY(std::any_of(offline.diagnostics.begin(),offline.diagnostics.end(),[](const auto& mark){return mark.message.startsWith("疑似中文");}));for(const auto& mark:offline.diagnostics)QVERIFY(!mark.metadata);
    const auto before=text;SqlEditor editor;editor.resize(940,680);editor.applyPreferences(13,2,false);editor.setDiagnosticContext(DatabaseKind::MySQL,"hello",{});editor.setMetadataSnapshot(snapshot);editor.setPlainText(text);editor.show();QTRY_VERIFY_WITH_TIMEOUT(editor.diagnosticAtPosition(text.lastIndexOf(QChar(0xff0c))).contains("疑似中文"),4000);QVERIFY(editor.diagnosticAtPosition(text.indexOf("orders AS")).contains("未找到该表"));QCOMPARE(editor.toPlainText(),before);const auto capture=qEnvironmentVariable("QUESAIL_TEST_PUNCTUATION_SCREENSHOT");if(!capture.isEmpty())QVERIFY(editor.grab().save(capture));
    const QString emoji="SELECT 1 AS 前😀缀， 2 FROM absent;";auto unicode=checkEditorSql(emoji,DatabaseKind::MySQL,"hello",{},cancel,snapshot);for(const auto& mark:unicode.diagnostics)if(mark.message.startsWith("疑似中文"))QCOMPARE(mark.begin,emoji.indexOf(QChar(0xff0c)));
    const QString fragment="SELECT * FROM odd，name;";auto exact=checkEditorSql(fragment,DatabaseKind::MySQL,"hello",{},cancel,snapshot);for(const auto& mark:exact.diagnostics)if(mark.metadata)QCOMPARE(fragment.mid(mark.begin,mark.end-mark.begin),QString("odd，name"));
}

void UiTest::silentCatalogSyncChecksTablesEvenWithAFullwidthProjectionComma(){
    using namespace quesail;QTemporaryDir owned;ConnectionProfile p;p.id="owned-punctuation-catalog";p.name="Owned empty SQLite";p.database=owned.filePath("empty.sqlite");{QFile file(p.database);QVERIFY(file.open(QIODevice::WriteOnly));}ProfileStore(localStorePath(owned.path())).save({p});
    MainWindow window(withSqliteFixture(owned.path()));window.show();auto* pane=dynamic_cast<QueryPane*>(window.findChild<QTabWidget*>("queryTabs")->currentWidget());QVERIFY(pane);pane->connection->setCurrentIndex(pane->connection->findData(p.id));const QString text="SELECT o.id AS customer， c.name FROM orders o JOIN customers c ON c.id=o.id; a";pane->editor->setPlainText(text);QSignalSpy executed(&window,&MainWindow::queryFinished);CatalogNode root;root.kind="connection";QVERIFY(window.findChild<QueryService*>()->catalog(p,root,"owned-punctuation-sync"));
    QTRY_VERIFY2_WITH_TIMEOUT(pane->editor->diagnosticAtPosition(text.indexOf("orders o")).contains("未找到该表"),qPrintable(pane->editor->diagnosticStatus()),5000);QVERIFY(pane->editor->diagnosticAtPosition(text.indexOf("customers c")).contains("未找到该表"));QVERIFY(pane->editor->diagnosticAtPosition(text.indexOf(QChar(0xff0c))).contains("疑似中文"));QCOMPARE(executed.count(),0);QCOMPARE(pane->editor->toPlainText(),text);
}

void UiTest::punctuationInsideStringsCommentsAndQuotedNamesIsOpaque(){
    const auto cancel=std::make_shared<std::atomic_bool>(false);
    const QList<QPair<quesail::DatabaseKind,QString>> examples={
      {quesail::DatabaseKind::MySQL,"-- 注释，；（）\nSELECT '字符串，；（）', `字段，名` FROM `表，名`;"},
      {quesail::DatabaseKind::PostgreSQL,"SELECT $$字符串，；（）$$, \"字段，名\" FROM \"表，名\";"},
      {quesail::DatabaseKind::SQLServer,"SELECT N'字符串，', [字段，名] FROM [表，名];"},
      {quesail::DatabaseKind::Oracle,"SELECT q'[字符串，；]', \"字段，名\" FROM \"表，名\";"},
      {quesail::DatabaseKind::SQLite,"SELECT '字符串，', \"字段，名\" FROM \"表，名\";"}};
    for(const auto& example:examples){auto checked=checkEditorSql(example.second,example.first,"owned",{},cancel);for(const auto& mark:checked.diagnostics)QVERIFY2(!mark.message.startsWith("疑似中文"),qPrintable(example.second));}
}

void UiTest::metadataHintsUseFreshSnapshotsAndWithdrawOnInvalidation(){
    using namespace quesail;auto snapshot=std::make_shared<MetadataSnapshot>();snapshot->driver=DatabaseKind::PostgreSQL;snapshot->database="owned";snapshot->schema="public";snapshot->searchPath={"pg_catalog","public"};snapshot->verified=true;snapshot->refreshedMs=QDateTime::currentMSecsSinceEpoch();snapshot->tablesComplete=snapshot->columnsComplete=snapshot->routinesComplete=true;
    MetadataObject table;table.kind="table";table.name="items";table.schema="public";table.database="owned";table.key="items";table.columns={{"id","integer",{},1}};snapshot->objects<<table;
    SqlEditor editor;editor.setDiagnosticContext(DatabaseKind::PostgreSQL,"owned","public");editor.setMetadataSnapshot(snapshot);editor.setPlainText("SELECT absent FROM public.items");
    QTRY_COMPARE_WITH_TIMEOUT(editor.diagnostics().size(),1,4000);QVERIFY(editor.diagnostics()[0].metadata);QVERIFY(!editor.diagnostics()[0].error);QVERIFY(editor.diagnosticAtPosition(editor.diagnostics()[0].begin).contains("后台"));
    const auto rendered = [&] {
        const auto decorations = editor.extraSelections();
        return std::any_of(decorations.cbegin(), decorations.cend(), [](const auto& mark) {
            return mark.format.background().color() == QColor("#fff0f2");
        });
    };
    QTRY_VERIFY(rendered());
    auto stale=std::make_shared<MetadataSnapshot>(*snapshot);stale->invalidated=true;editor.setMetadataSnapshot(stale);QVERIFY(editor.diagnostics().isEmpty());QTRY_VERIFY_WITH_TIMEOUT(editor.diagnosticStatus().contains("失效"),4000);QVERIFY(editor.diagnostics().isEmpty());
    auto disk=std::make_shared<MetadataSnapshot>(*snapshot);disk->verified=false;editor.setMetadataSnapshot(disk);QTRY_VERIFY_WITH_TIMEOUT(editor.diagnosticStatus().contains("待验证"),4000);QVERIFY(editor.diagnostics().isEmpty());
    auto cancel=std::make_shared<std::atomic_bool>(false);auto ddl=checkEditorSql("CREATE TABLE fresh_owned(id int);SELECT id FROM fresh_owned",DatabaseKind::PostgreSQL,"owned","public",cancel,snapshot);for(const auto& mark:ddl.diagnostics)QVERIFY(!mark.metadata);
}

void UiTest::metadataSyncInQueryWindowIsLocalAndDdlInvalidates(){
    using namespace quesail;QTemporaryDir dir;MainWindow window(withSqliteFixture(dir.path()));window.show();auto* tabs=window.findChild<QTabWidget*>("queryTabs");auto* pane=dynamic_cast<QueryPane*>(tabs->currentWidget());QVERIFY(pane);pane->editor->setPlainText("SELECT absent FROM orders");
    QSignalSpy done(&window,&MainWindow::queryFinished);auto profile=quesail::ProfileStore(quesail::localStorePath(dir.path())).load().front();quesail::CatalogNode root;root.kind="connection";QVERIFY(!window.findChild<QToolButton*>("syncMetadata"));QVERIFY(window.findChild<quesail::QueryService*>()->catalog(profile,root,"owned-background-sync"));QTRY_VERIFY2_WITH_TIMEOUT(pane->editor->diagnosticStatus().contains("元数据有效"),qPrintable(pane->editor->diagnosticStatus()),5000);QCOMPARE(done.count(),0);QVERIFY(!pane->editor->diagnostics().isEmpty());QVERIFY(pane->editor->diagnostics()[0].metadata);QVERIFY(QFile::exists(quesail::localStorePath(dir.path())));
    pane->editor->setPlainText("SELECT id FROM orders");QTRY_VERIFY_WITH_TIMEOUT(pane->editor->diagnosticStatus().contains("未发现问题"),4000);QVERIFY(pane->editor->diagnostics().isEmpty());
    pane->beginTransaction->click();QTRY_COMPARE_WITH_TIMEOUT(done.count(),1,3000);QCOMPARE(pane->transactionState,TransactionState::Active);
    pane->editor->setPlainText("CREATE TABLE metadata_ui_transaction_owned(n int)");pane->run->click();QTRY_COMPARE_WITH_TIMEOUT(done.count(),2,3000);QCOMPARE(pane->transactionState,TransactionState::Active);
    pane->editor->setPlainText("SELECT absent FROM orders");QTRY_VERIFY_WITH_TIMEOUT(pane->editor->diagnosticStatus().contains("未同步"),4000);QVERIFY(pane->editor->diagnostics().isEmpty());
    pane->rollbackTransaction->click();QTRY_COMPARE_WITH_TIMEOUT(done.count(),3,3000);QTRY_VERIFY_WITH_TIMEOUT(pane->editor->diagnosticStatus().contains("元数据有效"),5000);
    pane->editor->setPlainText("SELECT n FROM metadata_ui_transaction_owned");QTRY_VERIFY_WITH_TIMEOUT(!pane->editor->diagnostics().isEmpty(),4000);QVERIFY(pane->editor->diagnostics()[0].metadata);
}

void UiTest::liveSqlDiagnosticsUnderlineHoverAndClearAfterEdit(){
    using namespace quesail;SqlEditor editor;editor.resize(900,400);editor.show();
    editor.setDiagnosticContext(DatabaseKind::PostgreSQL,"offline","public");
    const QString sql=QString::fromUtf8("SELECT '中文😀';\r\nSELECT (1 + );\nUPDATE t SET n=;\nSELECT 1");
    editor.setPlainText(sql);editor.document()->setModified(false);
    QTRY_COMPARE_WITH_TIMEOUT(editor.diagnostics().size(),2,4000);
    const auto actual=editor.toPlainText();const int bad=actual.indexOf(")");
    QCOMPARE(editor.diagnostics()[0].begin,bad);QCOMPARE(editor.diagnostics()[0].end,bad+1);
    QCOMPARE(editor.diagnostics()[1].begin,actual.indexOf(';',actual.indexOf("UPDATE")));
    QVERIFY(editor.diagnosticAtPosition(bad).contains("缺少表达式"));QVERIFY(!editor.document()->isModified());
    const auto errorMarkCount = [&] {
        const auto decorations = editor.extraSelections();
        return std::count_if(decorations.cbegin(), decorations.cend(), [](const auto& mark) {
            return mark.format.background().color() == QColor("#fff0f2") &&
                   mark.format.underlineStyle() == QTextCharFormat::NoUnderline;
        });
    };
    QTRY_COMPARE(errorMarkCount(), 2);
    auto cursor=editor.textCursor();cursor.setPosition(bad);editor.setTextCursor(cursor);
    QCOMPARE(editor.extraSelections().size(),3);auto point=editor.cursorRect(cursor).center()+QPoint(2,0);
    QHelpEvent help(QEvent::ToolTip,point,editor.viewport()->mapToGlobal(point));QApplication::sendEvent(editor.viewport(),&help);
    auto *hover=editor.findChild<QFrame*>("sqlDiagnosticCard");QVERIFY(hover && hover->isVisible());QVERIFY(hover->findChild<QLabel*>("diagnosticCardBody")->text().contains("缺少表达式"));
    editor.setPlainText("SELECT 1");QVERIFY(editor.diagnostics().isEmpty());
    QTRY_VERIFY_WITH_TIMEOUT(editor.diagnosticStatus().contains("未发现问题"),4000);QVERIFY(editor.diagnostics().isEmpty());QVERIFY(QToolTip::text().isEmpty());
}

void UiTest::localSqlChecksDistinguishUnsupportedAndBoundWork(){
    using namespace quesail;auto cancel=std::make_shared<std::atomic_bool>(false);
    auto result=checkEditorSql("SELECT sum(n) OVER(ORDER BY n ROWS UNBOUNDED PRECEDING EXCLUDE NO OTHERS) FROM t",DatabaseKind::PostgreSQL,{},{},cancel);
    QVERIFY(result.diagnostics.isEmpty());
    result=checkEditorSql("VACUUM (ANALYZE) t",DatabaseKind::PostgreSQL,{},{},cancel);
    QVERIFY(result.diagnostics.isEmpty());
    result=checkEditorSql("COPY t TO PROGRAM 'not-executed'",DatabaseKind::PostgreSQL,{},{},cancel);
    QVERIFY(!result.diagnostics.isEmpty());for(const auto& mark:result.diagnostics)QVERIFY(!mark.error);
    result=checkEditorSql("safak; as; SELECT FROM",DatabaseKind::MySQL,{},{},cancel);QCOMPARE(result.diagnostics.size(),3);for(const auto& mark:result.diagnostics)QVERIFY(mark.error);
    result=checkEditorSql("SHOW TABLES; INSTALL COMPONENT 'file://component_validate_password'; CALL p(); COMMIT",DatabaseKind::MySQL,{},{},cancel);QCOMPARE(result.diagnostics.size(),1);QVERIFY(!result.diagnostics.front().error);
    result=checkEditorSql("SELECT 1 +",DatabaseKind::SQLite,{},{},cancel);QCOMPARE(result.diagnostics.size(),1);QVERIFY(result.diagnostics[0].error);QCOMPARE(result.diagnostics[0].begin,9);QCOMPARE(result.diagnostics[0].end,10);
    result=checkEditorSql("SELECT 'not closed",DatabaseKind::MySQL,{},{},cancel);QVERIFY(!result.diagnostics.isEmpty());QVERIFY(result.diagnostics[0].error);
    QString broken=QString("SELECT '")+QChar(0xd800)+"'; SELECT FROM";result=checkEditorSql(broken,DatabaseKind::MySQL,{},{},cancel);QVERIFY(!result.diagnostics.isEmpty());QCOMPARE(result.diagnostics[0].begin,broken.indexOf("FROM"));
    result=checkEditorSql("CREATE TABLE t(a int,a int)",DatabaseKind::PostgreSQL,{},{},cancel);QVERIFY(!result.diagnostics.isEmpty());QVERIFY(result.diagnostics[0].error);
    result = checkEditorSql("CREATE TABLE t(a int, b int); ALTER TABLE t ADD COLUMN a int; "
                            "ALTER TABLE t RENAME COLUMN b TO a;",
                            DatabaseKind::HighGo, {}, {}, cancel);
    QCOMPARE(result.diagnostics.size(), 2);
    for (const auto &mark : result.diagnostics) {
        QVERIFY(mark.warning);
        QVERIFY(!mark.error);
        QVERIFY(!mark.metadata);
        QVERIFY(mark.message.contains("同名字段"));
    }
    QVERIFY(result.status.startsWith("2 处脚本警告"));
    const QString scalarBatch = "DECLARE @amount INT = 2; SELECT @amount += 3; SELECT @amount;";
    result = checkEditorSql(scalarBatch, DatabaseKind::SQLServer, {}, {}, cancel);
    QVERIFY(result.diagnostics.isEmpty());
    const auto outsideBatch = scalarBatch + "\nGO\nSELECT @amount;";
    result = checkEditorSql(outsideBatch, DatabaseKind::SQLServer, {}, {}, cancel);
    QCOMPARE(result.diagnostics.size(), 1);
    QVERIFY(result.diagnostics.front().error);
    QCOMPARE(outsideBatch.mid(result.diagnostics.front().begin,
                             result.diagnostics.front().end - result.diagnostics.front().begin), QString("@amount"));
    result = checkEditorSql("SELECT @unknown;", DatabaseKind::SQLServer, {}, {}, cancel);
    QCOMPARE(result.diagnostics.size(), 1);
    QVERIFY(result.diagnostics.front().error);
    const QString anonymousPg = "SELECT 1; DO $$ DECLARE item record; BEGIN "
                                "FOR item IN SELECT 1 AS id LOOP PERFORM item.missing; END LOOP; END $$;";
    result=checkEditorSql(anonymousPg,DatabaseKind::PostgreSQL,"owned","public",cancel);
    QCOMPARE(result.diagnostics.size(),1);
    QVERIFY(result.diagnostics.front().error);
    QCOMPARE(anonymousPg.mid(result.diagnostics.front().begin,
                             result.diagnostics.front().end-result.diagnostics.front().begin),
             QString("item.missing"));
    const QString anonymousOra = "<<outer_block>> DECLARE n NUMBER := 0; BEGIN FOR item IN (SELECT 1 AS id FROM dual) "
                                 "LOOP n := item.missing; END LOOP; IF n > 0 THEN NULL; END IF; END;";
    result=checkEditorSql(anonymousOra,DatabaseKind::Oracle,"owned","OWNED",cancel);
    QCOMPARE(result.diagnostics.size(),1);
    QVERIFY(result.diagnostics.front().error);
    QCOMPARE(anonymousOra.mid(result.diagnostics.front().begin,
                              result.diagnostics.front().end-result.diagnostics.front().begin),
             QString("item.missing"));
    const QString dynamic = "PREPARE q FROM 'SELECT ''前😀缀'', FROM records';";
    result=checkEditorSql(dynamic,DatabaseKind::MySQL,"owned",{},cancel);
    QCOMPARE(result.diagnostics.size(),1);
    QVERIFY(!result.diagnostics.front().error);
    QVERIFY(result.status.contains("动态 SQL 提示"));
    QCOMPARE(result.diagnostics.front().begin,dynamic.lastIndexOf("FROM"));
    QCOMPARE(result.diagnostics.front().end,dynamic.lastIndexOf("FROM")+4);
    const QString fetch = "DECLARE CURSOR lines IS SELECT 1 AS line_qty FROM SYS.DUAL; "
        "line lines%ROWTYPE; BEGIN OPEN lines; FETCH lines INTO line.missing_qty; "
        "CLOSE lines; END;";
    result=checkEditorSql(fetch,DatabaseKind::Oracle,{}, {},cancel);
    QCOMPARE(result.diagnostics.size(),1);
    QVERIFY(result.diagnostics.front().error);
    QCOMPARE(result.diagnostics.front().begin,fetch.indexOf("missing_qty"));
    QCOMPARE(result.diagnostics.front().end,fetch.indexOf("missing_qty")+11);
    result=checkEditorSql(QString(1024*1024+1,'x'),DatabaseKind::SQLite,{},{},cancel);QVERIFY(result.status.contains("上限"));QVERIFY(result.diagnostics.isEmpty());
    cancel->store(true);result=checkEditorSql("SELECT 1",DatabaseKind::SQLite,{},{},cancel);QVERIFY(result.status.contains("未完成"));QVERIFY(result.diagnostics.isEmpty());
}

void UiTest::editorDiagnosticContextAndStaleResultsAreSafe(){
    using namespace quesail;auto* editor=new SqlEditor;editor->setDiagnosticContext(DatabaseKind::PostgreSQL);editor->setPlainText("SELECT `id` FROM items");
    QTRY_VERIFY_WITH_TIMEOUT(!editor->diagnostics().isEmpty(),4000);QVERIFY(editor->diagnostics()[0].error);
    editor->setDiagnosticContext(DatabaseKind::MySQL);QVERIFY(editor->diagnostics().isEmpty());
    QTRY_VERIFY_WITH_TIMEOUT(editor->diagnosticStatus().contains("未发现问题"),4000);
    editor->setPlainText("SELECT FROM");QTest::qWait(355);editor->setPlainText("SELECT 1");
    QTRY_VERIFY_WITH_TIMEOUT(editor->diagnosticStatus().contains("未发现问题"),4000);QVERIFY(editor->diagnostics().isEmpty());
    editor->setPlainText("SELECT FROM");QTest::qWait(355);delete editor;QTest::qWait(100);
}

void UiTest::queryEditorChecksDoNotExecuteOrOpenConnections(){
    QTemporaryDir dir;MainWindow window(withSqliteFixture(dir.path()));auto* tabs=window.findChild<QTabWidget*>("queryTabs");auto* pane=dynamic_cast<QueryPane*>(tabs->currentWidget());QVERIFY(pane);
    QSignalSpy done(&window,&MainWindow::queryFinished);pane->editor->setPlainText("DELETE FROM never_created WHERE id=; SELECT FROM");
    QTRY_COMPARE_WITH_TIMEOUT(pane->editor->diagnostics().size(),2,4000);QCOMPARE(done.count(),0);QCOMPARE(pane->transactionState,quesail::TransactionState::Idle);QVERIFY(!pane->executing);
    QVERIFY(pane->findChild<QLabel*>("sqlCheckStatus")->text().contains("2 处"));
}

void UiTest::unifiedAstCanBeViewedWithoutExecutingAndKeepsPreviousResults(){
    using namespace quesail;QTemporaryDir dir;MainWindow window(withSqliteFixture(dir.path()));window.show();auto* tabs=window.findChild<QTabWidget*>("queryTabs");auto* pane=dynamic_cast<QueryPane*>(tabs->currentWidget());QVERIFY(pane);
    QSignalSpy done(&window,&MainWindow::queryFinished);pane->editor->setPlainText("SELECT 17 AS saved_result");pane->run->click();QTRY_COMPARE_WITH_TIMEOUT(done.count(),1,3000);QCOMPARE(pane->model->index(0,0).data().toInt(),17);
    pane->editor->setPlainText("INSERT INTO ast_never_created(id) SELECT id FROM source_items WHERE EXISTS(SELECT 1 FROM other_items);UPDATE ast_never_created SET id=3;DELETE FROM ast_never_created");
    pane->parseAst->click();QVERIFY(pane->executing);QTRY_COMPARE_WITH_TIMEOUT(done.count(),2,3000);QCOMPARE(pane->model->index(0,0).data().toInt(),17);QCOMPARE(pane->resultTabs->currentWidget(),pane->astView);QVERIFY(pane->generatedSql->isReadOnly());pane->resultTabs->setCurrentWidget(pane->generatedSql->parentWidget());QVERIFY(pane->generatedSql->toPlainText().contains("INSERT INTO"));
    auto* tree=pane->findChild<QTreeView*>("queryAstTree");QVERIFY(tree);QCOMPARE(tree->model()->rowCount(),3);QVERIFY(tree->model()->index(0,0).data().toString().contains("INSERT"));
    QCOMPARE(pane->transactionState,TransactionState::Idle);pane->resultTabs->setCurrentWidget(pane->analysis);QVERIFY(pane->analysis->toPlainText().contains("仅解析 · 未执行"));
    auto* copy = pane->findChild<QToolButton*>("copyUnifiedAst");
    const auto* collapse = pane->findChild<QToolButton*>("collapseUnifiedAst");
    QVERIFY(copy && collapse && !copy->icon().isNull() && !collapse->icon().isNull());
    copy->click();auto json=QJsonDocument::fromJson(QApplication::clipboard()->text().toUtf8()).array();QCOMPARE(json.size(),3);QVERIFY(!json[0].toObject()["unifiedAst"].toObject()["queries"].toArray().isEmpty());
    pane->editor->setPlainText("SELECT FROM");pane->parseAst->click();QTRY_COMPARE_WITH_TIMEOUT(done.count(),3,3000);QCOMPARE(tree->model()->rowCount(),1);QCOMPARE(pane->model->index(0,0).data().toInt(),17);pane->resultTabs->setCurrentWidget(pane->analysis);QVERIFY(pane->analysis->toPlainText().contains("本地未能解析"));
}

void UiTest::astSelectionCanResetAndCloseWithAccessibilityActive(){
    using namespace quesail;QAccessible::setActive(true);QTemporaryDir dir;MainWindow window(withSqliteFixture(dir.path()));window.show();auto* tabs=window.findChild<QTabWidget*>("queryTabs");auto* pane=dynamic_cast<QueryPane*>(tabs->currentWidget());
    pane->editor->setPlainText("SELECT 1,(SELECT 2)");pane->editor->document()->setModified(false);QSignalSpy done(&window,&MainWindow::queryFinished);pane->parseAst->click();QTRY_COMPARE_WITH_TIMEOUT(done.count(),1,3000);
    auto* tree=pane->findChild<QTreeView*>("queryAstTree");auto* interface=QAccessible::queryAccessibleInterface(tree);QVERIFY(interface);QVERIFY(interface->tableInterface());
    tree->expandAll();auto index=tree->model()->index(0,0);tree->setCurrentIndex(index);tree->selectionModel()->select(index,QItemSelectionModel::Select|QItemSelectionModel::Rows);QVERIFY(!tree->selectionModel()->selectedIndexes().isEmpty());
    auto selected=interface->tableInterface()->selectedCells();QVERIFY(!selected.isEmpty());for(auto* cell:selected){QVERIFY(cell);QVERIFY(cell->isValid());}
    pane->parseAst->click();QTRY_COMPARE_WITH_TIMEOUT(done.count(),2,3000);QVERIFY(tree->selectionModel()->selectedIndexes().isEmpty());
    tree->setCurrentIndex(tree->model()->index(0,0));pane->astView->prepareForClose();QVERIFY(tree->selectionModel()->selectedIndexes().isEmpty());QVERIFY(interface->tableInterface()->selectedCells().isEmpty());
    QPointer<QueryPane> pending=pane;window.findChild<QAction*>("menuCloseTab")->trigger();QTRY_VERIFY(pending.isNull());QCOMPARE(tabs->count(),0);
}

void UiTest::standardCloseButtonsFollowMovedTabsAndLastTabCanClose(){
    QTemporaryDir dir;
    {MainWindow window(withSqliteFixture(dir.path()));window.show();auto* tabs=window.findChild<QTabWidget*>("queryTabs");
    QPointer<QWidget> first=tabs->widget(0);QTest::mouseClick(window.findChild<QToolButton*>("newQuery"),Qt::LeftButton);QPointer<QWidget> second=tabs->currentWidget();
    QTest::mouseClick(window.findChild<QToolButton*>("newQuery"),Qt::LeftButton);QPointer<QWidget> third=tabs->currentWidget();
    QVERIFY(tabs->tabsClosable());tabs->tabBar()->moveTab(2,0);
    auto* button=qobject_cast<QAbstractButton*>(tabs->tabBar()->tabButton(tabs->indexOf(first),QTabBar::RightSide));QVERIFY(button);
    QTest::mouseClick(button,Qt::LeftButton);QTRY_VERIFY(first.isNull());QCOMPARE(tabs->count(),2);QVERIFY(second);QVERIFY(third);
    tabs->setCurrentWidget(second);window.findChild<QAction*>("menuCloseTab")->trigger();QTRY_VERIFY(second.isNull());QCOMPARE(tabs->count(),1);
    button=qobject_cast<QAbstractButton*>(tabs->tabBar()->tabButton(0,QTabBar::RightSide));QVERIFY(button);QTest::mouseClick(button,Qt::LeftButton);QTRY_COMPARE(tabs->count(),0);QVERIFY(window.close());}
    MainWindow restored(withSqliteFixture(dir.path()));QVERIFY(restored.restoredSession());QCOMPARE(restored.findChild<QTabWidget*>("queryTabs")->count(),0);
    QVERIFY(restored.findChildren<QueryPane*>().isEmpty());
    QCOMPARE(restored.findChild<quesail::QueryService*>()->sessionCount(),0);restored.findChild<QToolButton*>("newQuery")->click();QCOMPARE(restored.findChild<QTabWidget*>("queryTabs")->count(),1);
}

void UiTest::dirtySqlAndActiveTransactionCanCancelCloseThenRollback(){
    using namespace quesail;QTemporaryDir dir;MainWindow window(withSqliteFixture(dir.path()));window.show();auto* tabs=window.findChild<QTabWidget*>("queryTabs");auto* pane=dynamic_cast<QueryPane*>(tabs->currentWidget());QVERIFY(pane);
    auto* service=window.findChild<QueryService*>();auto profile=ProfileStore(dir.filePath("quesail.sqlite")).load().front();auto db=connectDatabase(profile);auto token=cancellation();db->execute("CREATE TABLE close_tx_owned(n INTEGER)",{},token);
    pane->editor->setPlainText("INSERT INTO close_tx_owned VALUES(19)");pane->editor->document()->setModified(true);
    QTimer prompts;prompts.setInterval(5);connect(&prompts,&QTimer::timeout,&window,[&]{if(auto* box=window.findChild<quesail::ui::MessageDialog*>("workspaceSaveSql");box && box->isVisible())box->button(QMessageBox::Cancel)->click();});prompts.start();
    window.findChild<QAction*>("menuCloseTab")->trigger();QTRY_VERIFY(window.findChild<QLabel*>("queryTransactionStatus"));QTest::qWait(30);QCOMPARE(tabs->count(),1);QVERIFY(pane->dirty());prompts.stop();
    pane->editor->document()->setModified(false);pane->autoCommit->setChecked(false);QSignalSpy done(&window,&MainWindow::queryFinished);pane->run->click();QTRY_COMPARE_WITH_TIMEOUT(done.count(),1,3000);QCOMPARE(pane->transactionState,TransactionState::Active);
    bool accept=false;QTimer transaction;transaction.setInterval(5);connect(&transaction,&QTimer::timeout,&window,[&]{if(auto* box=window.findChild<quesail::ui::MessageDialog*>("workspaceCloseTransaction");box && box->isVisible())box->button(accept?QMessageBox::Yes:QMessageBox::Cancel)->click();});transaction.start();
    window.findChild<QAction*>("menuCloseTab")->trigger();QTest::qWait(30);QCOMPARE(tabs->count(),1);QCOMPARE(pane->transactionState,TransactionState::Active);
    accept=true;window.findChild<QAction*>("menuCloseTab")->trigger();QTRY_COMPARE(tabs->count(),0);QTRY_COMPARE(service->sessionCount(),0);
    QCOMPARE(db->execute("SELECT count(*) FROM close_tx_owned",{},token).rows[0][0].toInt(),0);
}

void UiTest::runningQueryCanStopAndCloseWithoutFreezingOtherTabs(){
    QTemporaryDir dir;MainWindow window(withSqliteFixture(dir.path()));window.show();auto* tabs=window.findChild<QTabWidget*>("queryTabs");auto* first=dynamic_cast<QueryPane*>(tabs->currentWidget());QPointer<QueryPane> pending=first;
    first->editor->setPlainText("WITH RECURSIVE n(x) AS(SELECT 1 UNION ALL SELECT x+1 FROM n WHERE x<1000000000) SELECT sum(x) FROM n");first->editor->document()->setModified(false);
    first->run->click();QVERIFY(first->executing);window.findChild<QToolButton*>("newQuery")->click();auto* other=dynamic_cast<QueryPane*>(tabs->currentWidget());QVERIFY(other!=first);
    QTimer prompts;prompts.setInterval(5);connect(&prompts,&QTimer::timeout,&window,[&]{if(auto* box=window.findChild<quesail::ui::MessageDialog*>("workspaceStopAndClose");box && box->isVisible())box->button(QMessageBox::Yes)->click();});prompts.start();
    auto* close=qobject_cast<QAbstractButton*>(tabs->tabBar()->tabButton(tabs->indexOf(first),QTabBar::RightSide));QVERIFY(close);close->click();QTRY_VERIFY_WITH_TIMEOUT(pending.isNull(),3000);QCOMPARE(tabs->count(),1);QCOMPARE(tabs->currentWidget(),other);QVERIFY(other->run->isEnabled());
    other->editor->setPlainText("SELECT 31");QSignalSpy done(&window,&MainWindow::queryFinished);other->run->click();QTRY_COMPARE_WITH_TIMEOUT(done.count(),1,3000);QCOMPARE(other->model->index(0,0).data().toInt(),31);
}

void UiTest::connectionEditCanCloseRelatedDraftsOrReturnWithoutPartialClosure(){
    using namespace quesail;QTemporaryDir dir;ConnectionProfile p;p.id="owned-close-edit";p.name="Owned edit";p.database=quesail::test::sqliteFixture(dir.path());ProfileStore store(dir.filePath("quesail.sqlite"));store.save({p});MainWindow window(withSqliteFixture(dir.path()));window.show();
    auto* tree=window.findChild<QTreeWidget*>("connectionTree");auto* root=tree->topLevelItem(1);auto* tabs=window.findChild<QTabWidget*>("queryTabs");QPointer<QWidget> unrelated=tabs->widget(0);tree->setCurrentItem(root);window.findChild<QToolButton*>("newQuery")->click();auto* query=dynamic_cast<QueryPane*>(tabs->currentWidget());QVERIFY(query);QPointer<QueryPane> target=query;
    query->editor->setPlainText("SELECT 'draft retained'");query->editor->document()->setModified(true);
    root->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(root->childCount(),1,3000);auto* database=root->child(0);database->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(database->childCount(),5,3000);tree->setCurrentItem(database);QVERIFY(window.findChild<QAction*>("menuNewTable")->isEnabled());window.findChild<QAction*>("menuNewTable")->trigger();auto* table=dynamic_cast<TablePane*>(tabs->currentWidget());QVERIFY(table);QPointer<TablePane> draft=table;table->name->setText("owned draft");QVERIFY(table->dirty());tree->setCurrentItem(root);
    int mode=0;bool sawPrompt=false,edited=false;QTimer prompts;prompts.setInterval(5);connect(&prompts,&QTimer::timeout,&window,[&]{
        auto* active = QApplication::activeModalWidget();
        if (active && active->objectName()=="connectionCloseTabsPrompt") {
            sawPrompt=true;
            QCOMPARE(tabs->count(),3);
            auto* list = active->findChild<QListWidget*>("connectionCloseTabsList");
            QVERIFY(list && list->count()==2 && !list->item(0)->icon().isNull());
            QVERIFY(!active->findChild<QPushButton*>("handleConnectionTabsManually"));
            auto* buttons = active->findChild<QDialogButtonBox*>();
            (mode==0 ? buttons->button(QDialogButtonBox::Cancel) :
                       active->findChild<QPushButton*>("closeConnectionTabsAndEdit"))->click();
        } else if(auto* box=qobject_cast<quesail::ui::MessageDialog*>(active)) {
            if(box->objectName()=="workspaceSaveSql")box->button(QMessageBox::Discard)->click();
            else if(box->objectName()=="workspaceDiscardChanges")box->button(mode==1?QMessageBox::Cancel:QMessageBox::Discard)->click();
            else box->reject();
        }else if(auto* dialog=window.findChild<QDialog*>("connectionDialog");dialog && dialog->isVisible()){edited=true;dialog->reject();}
    });prompts.start();
    window.findChild<QAction*>("menuEditConnection")->trigger();QVERIFY(sawPrompt);QCOMPARE(tabs->count(),3);QVERIFY(target);QVERIFY(draft);QVERIFY(!edited);
    mode=1;tree->setCurrentItem(root);window.findChild<QAction*>("menuEditConnection")->trigger();QCOMPARE(tabs->count(),3);QVERIFY(target);QVERIFY(draft);QVERIFY(target->dirty());QVERIFY(!edited);
    mode=2;tree->setCurrentItem(root);window.findChild<QAction*>("menuEditConnection")->trigger();QTRY_VERIFY_WITH_TIMEOUT(edited,3000);QTRY_COMPARE(tabs->count(),1);QCOMPARE(tabs->widget(0),unrelated.data());QTRY_VERIFY(target.isNull());QTRY_VERIFY(draft.isNull());QCOMPARE(store.load().size(),2);
}

void UiTest::ordinarySelectHighlightsHoverWithoutChangingSelection() {
    QWidget host;
    quesail::ui::applyTheme(&host);
    quesail::ui::Select select(&host);
    select.setGeometry(20, 20, 150, 28);
    select.addItem("全部状态", 0);
    select.addItem("可用", 1);
    select.addItem("待配置", 2);
    select.addItem("当前构建不可用", 3);
    auto *model = qobject_cast<QStandardItemModel *>(select.model());
    QVERIFY(model);
    model->item(1)->setEnabled(false);
    host.resize(300, 240);
    host.show();
    host.activateWindow();
    select.setFocus();

    QSignalSpy chosen(&select, QOverload<int>::of(&QComboBox::activated));
    select.showPopup();
    auto *choices = select.view();
    auto *popup = choices->window();
    QTRY_VERIFY(popup->isVisible());
    QCOMPARE(popup->objectName(), QString("selectPopup"));
    QVERIFY(popup->width() >= select.width());
    QVERIFY(popup->y() > select.mapToGlobal(QPoint(0, select.height())).y());

    const auto hover = model->index(2, 0);
    QTest::mouseMove(choices->viewport(), choices->visualRect(hover).center());
    QTRY_COMPARE(choices->currentIndex(), hover);
    QCOMPARE(select.currentData().toInt(), 0);
    QCOMPARE(chosen.count(), 0);
    const auto paint = popup->grab();
    const auto image = paint.toImage();
    const auto scale = paint.devicePixelRatio();
    const auto rowBackground = [&](int row) {
        const auto rect = choices->visualRect(model->index(row, 0));
        const auto point = choices->viewport()->mapTo(popup, QPoint(rect.x() + 8, rect.center().y()));
        return image.pixelColor(qRound(point.x() * scale), qRound(point.y() * scale));
    };
    const auto colors = quesail::activeThemeSpec().colors;
    QCOMPARE(rowBackground(0), QColor(colors.accentSoft));
    QCOMPARE(rowBackground(2), QColor(colors.bgHover));
    QCOMPARE(rowBackground(3), QColor(quesail::ui::popupFillColor()));
    if (const auto path = qEnvironmentVariable("QUESAIL_SELECT_SCREENSHOT"); !path.isEmpty())
        QVERIFY(popup->grab().save(path));
    QTest::keyClick(choices, Qt::Key_Escape);
    QTRY_VERIFY(!popup->isVisible());
    QCOMPARE(select.currentData().toInt(), 0);

    QTest::mouseMove(&host, QPoint(230, 10));
    select.showPopup();
    choices->setCurrentIndex(model->index(0, 0));
    QTest::keyClick(choices, Qt::Key_Down);
    QCOMPARE(choices->currentIndex(), hover);
    QTest::keyClick(choices, Qt::Key_Return);
    QTRY_VERIFY(!popup->isVisible());
    QCOMPARE(select.currentData().toInt(), 2);
    QCOMPARE(chosen.count(), 1);

    select.setEditable(true);
    select.setEditText("自定义状态");
    select.showPopup();
    QTest::keyClick(choices, Qt::Key_Escape);
    QTRY_VERIFY(!popup->isVisible());
    QCOMPARE(select.currentText(), QString("自定义状态"));
}

void UiTest::filteredSelectUsesOrdinarySelectRows() {
    QWidget window;
    quesail::ui::applyTheme(&window);
    quesail::ui::Select select(&window);
    select.setGeometry(18, 18, 240, 32);
    select.setEditable(true);
    select.setInsertPolicy(QComboBox::NoInsert);
    select.addItems({QString{}, "utf8mb4_unicode_ci", "utf8mb4_bin", "latin1_swedish_ci"});
    select.enableTextFilter();
    window.resize(320, 260);
    window.show();
    window.activateWindow();
    select.showPopup();
    auto* full = select.view();
    QTRY_VERIFY(full->isVisible());
    const int rowHeight = full->sizeHintForRow(1);
    select.hidePopup();
    auto* input = select.lineEdit();
    input->setFocus();
    QTest::keyClicks(input, "UNICODE");
    auto* filtered = select.completer()->popup();
    QTRY_VERIFY(filtered->isVisible());
    QCOMPARE(filtered->model()->rowCount(), 1);
    QCOMPARE(filtered->sizeHintForRow(0), rowHeight);
    QCOMPARE(filtered->model()->index(0, 0).data().toString(), QString("utf8mb4_unicode_ci"));
    const auto filteredImage = filtered->grab().toImage();
    QCOMPARE(filteredImage.pixelColor(0, 0).alpha(), 0);
    QCOMPARE(filteredImage.pixelColor(filteredImage.width() / 2, 0), QColor(quesail::ui::popupBorderColor()));
    QCOMPARE(filteredImage.pixelColor(filteredImage.width() / 2, filteredImage.height() - 4),
             QColor(quesail::ui::popupFillColor()));
    QTest::mouseClick(filtered->viewport(), Qt::LeftButton, Qt::NoModifier,
                      filtered->visualRect(filtered->model()->index(0, 0)).center());
    QCOMPARE(select.currentText(), QString("utf8mb4_unicode_ci"));

    // 1. Subsequence matcher unit assertions & ranking
    const QString sqlSrv = QStringLiteral("本机 SQL Server · QuesailDemo (1433)");
    const QString mysqlDev = QStringLiteral("本机 MySQL · examhub-qbank-dev (13308)");
    const QString pgDev = QStringLiteral("本机 PostgreSQL · huashu-postgres (5432)");
    const QString emptyConn = QStringLiteral("测试的空连接");
    QVERIFY(quesail::ui::matchSubsequenceQuery(sqlSrv, QStringLiteral("sql1433")).matched);
    QVERIFY(quesail::ui::matchSubsequenceQuery(mysqlDev, QStringLiteral("myqbk")).matched);
    QVERIFY(quesail::ui::matchSubsequenceQuery(pgDev, QStringLiteral("pg 5432")).matched);
    QVERIFY(quesail::ui::matchSubsequenceQuery(emptyConn, QStringLiteral("测试空")).matched);
    QVERIFY(!quesail::ui::matchSubsequenceQuery(sqlSrv, QStringLiteral("xyz999")).matched);

    const auto mExact = quesail::ui::matchSubsequenceQuery(QStringLiteral("orders"), QStringLiteral("orders"));
    const auto mPrefix = quesail::ui::matchSubsequenceQuery(QStringLiteral("orders_archive"), QStringLiteral("orders"));
    const auto mSubstr = quesail::ui::matchSubsequenceQuery(QStringLiteral("my_orders_tbl"), QStringLiteral("orders"));
    const auto mSubseq = quesail::ui::matchSubsequenceQuery(QStringLiteral("o_r_d_e_r_s"), QStringLiteral("orders"));
    QVERIFY(quesail::ui::isBetterSubsequenceMatch(mExact, mPrefix));
    QVERIFY(quesail::ui::isBetterSubsequenceMatch(mPrefix, mSubstr));
    QVERIFY(quesail::ui::isBetterSubsequenceMatch(mSubstr, mSubseq));

    // 2. Select Auto mode (>= 6 items) shows searchable popup with subsequence filtering
    QWidget autoHost;
    quesail::ui::applyTheme(&autoHost);
    quesail::ui::Select connSelect(&autoHost);
    connSelect.setGeometry(20, 20, 260, 28);
    connSelect.addItems({
        QStringLiteral("skylerx-dm8"),
        sqlSrv,
        mysqlDev,
        pgDev,
        QStringLiteral("本机 OceanBase · skylerx-oceanbase (2881)"),
        QStringLiteral("mysql 127"),
        emptyConn,
    });
    autoHost.resize(400, 320);
    autoHost.show();
    QVERIFY(QTest::qWaitForWindowExposed(&autoHost));

    QSignalSpy autoActivated(&connSelect, QOverload<int>::of(&QComboBox::activated));
    connSelect.showPopup();
    auto *searchPopup = connSelect.findChild<QFrame *>(QStringLiteral("selectSearchPopup"));
    auto *popupSearch = connSelect.findChild<QLineEdit *>(QStringLiteral("selectPopupSearch"));
    auto *popupList = connSelect.findChild<QListView *>(QStringLiteral("selectPopupList"));
    auto *popupEmpty = connSelect.findChild<QLabel *>(QStringLiteral("selectPopupEmpty"));
    QVERIFY(searchPopup && popupSearch && popupList && popupEmpty);
    QTRY_VERIFY(searchPopup->isVisible());
    QVERIFY(popupSearch->hasFocus());

    QTest::keyClicks(popupSearch, QStringLiteral("sql1433"));
    QTRY_COMPARE(popupList->model()->rowCount(), 1);
    QCOMPARE(popupList->model()->index(0, 0).data().toString(), sqlSrv);
    QTest::keyClick(popupSearch, Qt::Key_Return);
    QTRY_VERIFY(!searchPopup->isVisible());
    QCOMPARE(connSelect.currentText(), sqlSrv);
    QCOMPARE(autoActivated.count(), 1);

    connSelect.showPopup();
    QTRY_VERIFY(searchPopup->isVisible());
    QTest::keyClicks(popupSearch, QStringLiteral("no_such_item"));
    QTRY_VERIFY(popupEmpty->isVisible());
    QVERIFY(!popupList->isVisible());
    QTest::keyClick(popupSearch, Qt::Key_Escape);
    QTRY_VERIFY(!searchPopup->isVisible());
    QCOMPARE(connSelect.currentText(), sqlSrv);

    // 3. Select SearchMode::Always opens searchable popup even with 2 items
    quesail::ui::Select alwaysSelect(&autoHost);
    alwaysSelect.setGeometry(20, 64, 220, 28);
    alwaysSelect.setSearchMode(quesail::ui::Select::SearchMode::Always);
    alwaysSelect.addItems({QStringLiteral("alpha_conn"), QStringLiteral("beta_conn")});
    alwaysSelect.showPopup();
    auto *alwaysPopup = alwaysSelect.findChild<QFrame *>(QStringLiteral("selectSearchPopup"));
    auto *alwaysSearch = alwaysSelect.findChild<QLineEdit *>(QStringLiteral("selectPopupSearch"));
    QVERIFY(alwaysPopup && alwaysSearch);
    QTRY_VERIFY(alwaysPopup->isVisible());
    alwaysSelect.hidePopup();

    // 4. ContextSelect (List and Tree) supports subsequence filtering
    quesail::ui::ContextSelect ctxList(&autoHost, quesail::ui::ContextSelect::View::List);
    ctxList.setGeometry(20, 108, 220, 28);
    ctxList.addItems({sqlSrv, mysqlDev, pgDev});
    ctxList.showPopup();
    auto *ctxSearch = ctxList.findChild<QLineEdit *>(QStringLiteral("contextPickerSearch"));
    auto *ctxListView = ctxList.findChild<QListView *>(QStringLiteral("contextPickerList"));
    QVERIFY(ctxSearch && ctxListView);
    QTest::keyClicks(ctxSearch, QStringLiteral("myqbk"));
    QTRY_COMPARE(ctxListView->model()->rowCount(), 1);
    QTest::keyClick(ctxSearch, Qt::Key_Return);
    QCOMPARE(ctxList.currentText(), mysqlDev);

    quesail::ui::ContextSelect ctxTree(&autoHost, quesail::ui::ContextSelect::View::Tree);
    ctxTree.setGeometry(20, 150, 220, 28);
    ctxTree.addTreeItem(QIcon(), QStringLiteral("APP"), QStringLiteral("APP"), QStringLiteral("grp_app"), {});
    ctxTree.addTreeItem(QIcon(), QStringLiteral("order_items"), QStringLiteral("APP.order_items"),
                        QStringLiteral("tbl_oi"), QStringLiteral("grp_app"));
    ctxTree.addTreeItem(QIcon(), QStringLiteral("customers"), QStringLiteral("APP.customers"),
                        QStringLiteral("tbl_cu"), QStringLiteral("grp_app"));
    ctxTree.showPopup();
    auto *treeSearch = ctxTree.findChild<QLineEdit *>(QStringLiteral("contextPickerSearch"));
    QVERIFY(treeSearch);
    QTest::keyClicks(treeSearch, QStringLiteral("oi"));
    QTest::keyClick(treeSearch, Qt::Key_Return);
    QCOMPARE(ctxTree.currentData().toString(), QStringLiteral("tbl_oi"));
}

void UiTest::queryContextSelectFitsNamesAndResizesAnOpenList() {
    QWidget window;
    auto *layout = new QHBoxLayout(&window);
    layout->setAlignment(Qt::AlignTop);
    quesail::ui::applyTheme(&window);
    auto *combo = new quesail::ui::ContextSelect(&window);
    combo->setEditable(true);
    combo->setNamesCopyable(true);
    combo->setMinimumWidth(130);
    combo->setMaximumWidth(300);
    layout->addWidget(combo);
    layout->addStretch();
    window.resize(650, 250);
    window.show();

    combo->addItem("information_schema");
    const auto textWidth = combo->lineEdit()->fontMetrics().horizontalAdvance(combo->currentText());
    QTRY_VERIFY(combo->lineEdit()->contentsRect().width() > textWidth);
    int requests = 0;
    combo->opening = [&requests] { ++requests; };
    combo->showPopup();
    auto *list = combo->findChild<QListView*>("contextPickerList");
    auto *search = combo->findChild<QLineEdit*>("contextPickerSearch");
    QVERIFY(list && search);
    QTRY_VERIFY(list->isVisible());
    QVERIFY(search->hasFocus());
    auto* popup = list->window();
    QVERIFY(popup->windowFlags().testFlag(Qt::NoDropShadowWindowHint));
    QCOMPARE(list->frameShape(), QFrame::NoFrame);
    const auto surface = popup->grab().toImage();
    QCOMPARE(surface.pixelColor(0, 0).alpha(), 0);
    QCOMPARE(surface.pixelColor(surface.width() / 2, 0), QColor(quesail::ui::popupBorderColor()));
    QCOMPARE(surface.pixelColor(surface.width() / 2, surface.height() - 4), QColor(quesail::ui::popupFillColor()));
    const int cachedHeight = list->viewport()->height();
    const QString longName = "customer_billing_archive_for_reporting_2026";
    {
        const QSignalBlocker block(combo);
        for (int i = 0; i < 30; ++i)
            combo->addItem(longName + QString::number(i), longName + QString::number(i));
    }
    combo->refreshDisplay();
    QTRY_VERIFY(list->viewport()->height() > cachedHeight);
    QTRY_VERIFY(list->verticalScrollBar()->maximum() > 0);
    QVERIFY(list->viewport()->width() > list->fontMetrics().horizontalAdvance(longName));
    QCOMPARE(combo->currentText(), QString("information_schema"));
    QCOMPARE(requests, 1);
    const int loadedHeight = list->viewport()->height();
    combo->hidePopup();
    combo->showPopup();
    QTRY_COMPARE(list->viewport()->height(), loadedHeight);
    QCOMPARE(requests, 2);
    QSignalSpy activated(combo, QOverload<int>::of(&QComboBox::activated));
    QTest::keyClicks(search, longName.toUpper() + "23");
    QCOMPARE(list->model()->rowCount(), 1);
    QCOMPARE(combo->currentText(), QString("information_schema"));
    const auto copyRow = list->visualRect(list->model()->index(0, 0));
    QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier,
                      QPoint(copyRow.right() - 12, copyRow.center().y()));
    QCOMPARE(QApplication::clipboard()->text(), longName + "23");
    QCOMPARE(activated.count(), 0);
    QVERIFY(list->isVisible());
    QTest::keyClick(search, Qt::Key_Return);
    QVERIFY(!list->isVisible());
    QCOMPARE(combo->currentText(), longName + "23");
    QCOMPARE(activated.count(), 1);

    combo->showPopup();
    QCOMPARE(search->text(), QString());
    search->setText("no_matching_database");
    QCOMPARE(list->model()->rowCount(), 0);
    QTest::keyClick(search, Qt::Key_Return);
    QVERIFY(search->isVisible());
    QTest::keyClick(search, Qt::Key_Escape);
    QVERIFY(!search->isVisible());
    QCOMPARE(combo->currentText(), longName + "23");
    QCOMPARE(activated.count(), 1);
}

void UiTest::typedContextAndItemsWithoutDataKeepTheirDatabaseNames(){
    using namespace quesail;QTemporaryDir dir;ConnectionProfile pg;pg.id="owned-typed-context";pg.name="Owned context";pg.driver=DatabaseKind::PostgreSQL;pg.database="initial";pg.credentialSource=CredentialSource::Passwordless;ProfileStore(QDir(dir.path()).filePath("quesail.sqlite")).save({pg});
    MainWindow window(withSqliteFixture(dir.path()));window.show();auto* tabs=window.findChild<QTabWidget*>("queryTabs");auto* pane=dynamic_cast<QueryPane*>(tabs->currentWidget());QVERIFY(pane);
    pane->connection->setCurrentIndex(pane->connection->findData(pg.id));pane->editor->setPlainText("SELECT owned_draft");
    QCOMPARE(pane->databaseContext->insertPolicy(),QComboBox::NoInsert);QCOMPARE(pane->schemaContext->insertPolicy(),QComboBox::NoInsert);
    auto* edit=pane->databaseContext->lineEdit();edit->setFocus();edit->selectAll();QTest::keyClicks(edit,"typed_database");QTest::keyClick(edit,Qt::Key_Return);
    QCOMPARE(pane->database,QString("typed_database"));
    pane->databaseContext->addItem("legacy_inserted_database");auto index=pane->databaseContext->count()-1;pane->databaseContext->setCurrentIndex(index);QMetaObject::invokeMethod(pane->databaseContext,"activated",Qt::DirectConnection,Q_ARG(int,index));
    QCOMPARE(pane->database,QString("legacy_inserted_database"));QCOMPARE(pane->databaseContext->currentData().toString(),QString("legacy_inserted_database"));
    pane->schemaContext->addItem("legacy_inserted_schema");index=pane->schemaContext->count()-1;pane->schemaContext->setCurrentIndex(index);QMetaObject::invokeMethod(pane->schemaContext,"activated",Qt::DirectConnection,Q_ARG(int,index));
    QCOMPARE(pane->schema,QString("legacy_inserted_schema"));QCOMPARE(pane->editor->toPlainText(),QString("SELECT owned_draft"));
    QCOMPARE(pane->sessionState().value("database").toString(),QString("legacy_inserted_database"));QCOMPARE(window.findChild<QueryService*>()->sessionCount(),0);
}

void UiTest::executingQueryDisplaysAnalysisAndKeepsUnsupportedSqlUsable(){
    QTemporaryDir dir;MainWindow window(withSqliteFixture(dir.path()));window.show();QSignalSpy done(&window,&MainWindow::queryFinished);
    auto* tabs=window.findChild<QTabWidget*>("queryTabs");auto* pane=dynamic_cast<QueryPane*>(tabs->currentWidget());QVERIFY(pane);
    pane->editor->setPlainText("WITH q AS (SELECT 41 AS n) SELECT CASE WHEN n=41 THEN n+1 ELSE 0 END AS answer FROM q");
    QTest::mouseClick(pane->run,Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(done.count(),1,3000);
    QCOMPARE(pane->model->index(0,0).data().toInt(),42);pane->resultTabs->setCurrentWidget(pane->analysis);QVERIFY(pane->analysis->toPlainText().contains("结构已识别"));
    QVERIFY(pane->analysis->toPlainText().contains("2 个语句 / 子查询节点"));QVERIFY(pane->analysis->toPlainText().contains("执行成功"));
    QCOMPARE(pane->resultTabs->tabText(pane->resultTabs->indexOf(pane->analysis)),QString("SQL 分析"));
    auto* analysis=pane->analysis;pane->editor->setPlainText("SELECT sum(1) OVER(ROWS UNBOUNDED PRECEDING EXCLUDE NO OTHERS) AS answer");
    QTest::mouseClick(pane->run,Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(done.count(),2,3000);
    QCOMPARE(pane->model->index(0,0).data().toInt(),1);QCOMPARE(pane->analysis,analysis);
    pane->resultTabs->setCurrentWidget(pane->analysis);QVERIFY(pane->analysis->toPlainText().contains("结构已识别"));
    pane->editor->setPlainText("WITH RECURSIVE q(n) AS(SELECT 1 UNION ALL SELECT n+1 FROM q WHERE n<3) SELECT MAX(n) AS answer FROM q");
    QTest::mouseClick(pane->run,Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(done.count(),3,3000);
    QCOMPARE(pane->model->index(0,0).data().toInt(),3);QCOMPARE(pane->analysis,analysis);
    pane->resultTabs->setCurrentWidget(pane->analysis);QVERIFY(pane->analysis->toPlainText().contains("结构已识别"));
    pane->editor->setPlainText("PRAGMA schema_version");
    QTest::mouseClick(pane->run,Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(done.count(),4,3000);
    pane->resultTabs->setCurrentWidget(pane->analysis);QVERIFY(pane->analysis->toPlainText().contains("PRAGMA · 结构已识别 · 执行成功"));
    pane->editor->setPlainText("ANALYZE");
    QTest::mouseClick(pane->run,Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(done.count(),5,3000);
    pane->resultTabs->setCurrentWidget(pane->analysis);QVERIFY(pane->analysis->toPlainText().contains("ANALYZE · 结构已识别 · 执行成功"));
    pane->editor->setPlainText("EXPLAIN QUERY PLAN SELECT 42");
    QTest::mouseClick(pane->run,Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(done.count(),6,3000);
    pane->resultTabs->setCurrentWidget(pane->analysis);QVERIFY(pane->analysis->toPlainText().contains("本地未能解析 · 执行计划已返回"));
    pane->resultTabs->setCurrentWidget(analysis);QCOMPARE(pane->resultTabs->currentWidget(),analysis);
}

void UiTest::queryEntrypointsCarryTreeContextAndSelectorsPreserveDrafts(){
    using namespace quesail;QTemporaryDir dir;ConnectionProfile pg;pg.id="owned-context-pg";pg.name="Owned PG";pg.driver=DatabaseKind::PostgreSQL;pg.database="initial_db";pg.credentialSource=CredentialSource::Passwordless;ProfileStore(QDir(dir.path()).filePath("quesail.sqlite")).save({pg});
    {MainWindow window(withSqliteFixture(dir.path()));window.show();auto* tree=window.findChild<QTreeWidget*>("connectionTree");QTreeWidgetItem* root=nullptr;for(int i=0;i<tree->topLevelItemCount();++i)if(tree->topLevelItem(i)->data(0,Qt::UserRole).toString()==pg.id)root=tree->topLevelItem(i);QVERIFY(root);root->setData(0,Qt::UserRole+3,true);
    auto* selected=new QTreeWidgetItem(root,{"owned_column"});CatalogNode n;n.kind="column";n.database="owned_db";n.schema="Odd Schema";selected->setData(0,Qt::UserRole,pg.id);selected->setData(0,Qt::UserRole+2,QVariant::fromValue(n));tree->setCurrentItem(selected);
    auto* tabs=window.findChild<QTabWidget*>("queryTabs");
    auto initialCount=tabs->count();
    QTest::mouseClick(window.findChild<QToolButton*>("newQuery"),Qt::LeftButton);
    QCOMPARE(tabs->count(),initialCount+1);
    auto* newPane=dynamic_cast<QueryPane*>(tabs->currentWidget());
    QVERIFY(newPane);QCOMPARE(newPane->profileId,pg.id);QCOMPARE(newPane->database,QString("owned_db"));
    QCOMPARE(newPane->schema,QString("Odd Schema"));QVERIFY(newPane->schemaContext->isEnabled());
    auto *connections = newPane->connection;
    QCOMPARE(connections->currentData().toString(), pg.id);
    QCOMPARE(connections->itemIcon(connections->currentIndex()).pixmap(16, 16).toImage(),
             quesail::ui::connectionListIcon(DatabaseKind::PostgreSQL).pixmap(16, 16).toImage());
    const auto demoIndex = connections->findData("sqlite-fixture");
    QVERIFY(demoIndex >= 0);
    QCOMPARE(connections->itemIcon(demoIndex).pixmap(16, 16).toImage(),
             quesail::ui::connectionListIcon(DatabaseKind::SQLite).pixmap(16, 16).toImage());
    QTest::mouseClick(window.findChild<QToolButton*>("browse_queries"),Qt::LeftButton);
    QCOMPARE(tabs->count(),initialCount+2);
    auto* library=dynamic_cast<WorkspacePane*>(tabs->currentWidget());QVERIFY(library);
    QCOMPARE(library->objectName(),QString("queryLibrary"));QCOMPARE(library->profileId,pg.id);
    QCOMPARE(library->database,QString("owned_db"));QCOMPARE(library->sessionState()["schema"].toString(),QString("Odd Schema"));
    auto count=tabs->count();window.findChild<QAction*>("menuNewQuery")->trigger();QCOMPARE(tabs->count(),count+1);auto* pane=dynamic_cast<QueryPane*>(tabs->currentWidget());pane->editor->setPlainText("SELECT owned_draft");pane->databaseContext->setEditText("other_db");QMetaObject::invokeMethod(pane->databaseContext->lineEdit(),"editingFinished",Qt::DirectConnection);QCOMPARE(pane->database,QString("other_db"));QVERIFY(pane->schema.isEmpty());pane->schemaContext->setEditText("other_schema");QMetaObject::invokeMethod(pane->schemaContext->lineEdit(),"editingFinished",Qt::DirectConnection);QCOMPARE(pane->schema,QString("other_schema"));
    const auto session=pane->sessionId;pane->transactionState=TransactionState::Active;QTimer cancelPrompt;cancelPrompt.setInterval(10);connect(&cancelPrompt,&QTimer::timeout,&window,[]{for(auto* widget:QApplication::topLevelWidgets())if(auto* message=qobject_cast<quesail::ui::MessageDialog*>(widget);message && message->isVisible()){message->reject();}});cancelPrompt.start();pane->schemaContext->setEditText("cancelled_schema");QMetaObject::invokeMethod(pane->schemaContext->lineEdit(),"editingFinished",Qt::DirectConnection);QCOMPARE(pane->schema,QString("other_schema"));QCOMPARE(pane->schemaContext->currentText(),QString("other_schema"));QCOMPARE(pane->sessionId,session);pane->transactionState=TransactionState::Idle;cancelPrompt.stop();
    pane->connection->setCurrentIndex(pane->connection->findData("sqlite-fixture"));QVERIFY(!pane->databaseContext->isEnabled());QVERIFY(!pane->schemaContext->isEnabled());QCOMPARE(pane->editor->toPlainText(),QString("SELECT owned_draft"));pane->connection->setCurrentIndex(pane->connection->findData(pg.id));QCOMPARE(pane->database,QString("initial_db"));QVERIFY(pane->schema.isEmpty());pane->schemaContext->setEditText("persisted_schema");QMetaObject::invokeMethod(pane->schemaContext->lineEdit(),"editingFinished",Qt::DirectConnection);QCOMPARE(window.findChild<QueryService*>()->sessionCount(),0);window.close();}
    MainWindow restored(withSqliteFixture(dir.path()));auto* pane=dynamic_cast<QueryPane*>(restored.findChild<QTabWidget*>("queryTabs")->currentWidget());QVERIFY(pane);QCOMPARE(pane->schema,QString("persisted_schema"));QCOMPARE(pane->editor->toPlainText(),QString("SELECT owned_draft"));QCOMPARE(restored.findChild<QueryService*>()->sessionCount(),0);
}

void UiTest::databaseTreeAndToolbarShareQueriesAndSnippetGroups() {
    using namespace quesail;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto store = localStorePath(directory.path());
    ConnectionProfile profile;
    profile.id = "unified-library";
    profile.name = "Unified Library";
    profile.driver = DatabaseKind::MySQL;
    profile.database = "owned_db";
    ProfileStore(store).save({profile});
    updateQuerySnippets(store, [&](auto& library) {
        library.groups.push_back({"reporting", profile.id, profile.database, {}, "报表"});
        library.snippets.push_back({"fragment", profile.id, profile.database, "reporting",
                                    "Shared", "Active users only", "WHERE active = 1", false});
    });
    const QDir files(queryLibraryDirectory(directory.path(), profile.id, profile.database, {}));
    QVERIFY(files.mkpath("."));
    const auto file = files.filePath("Shared.sql");
    writeScriptDocument({}, file, "SELECT 42");

    MainWindow window(withSqliteFixture(directory.path()));
    window.show();
    auto* navigation = window.findChild<NavigationPane*>("navigationPane");
    auto* tree = window.findChild<QTreeWidget*>("connectionTree");
    auto* tabs = window.findChild<QTabWidget*>("queryTabs");
    QVERIFY(navigation && tree && tabs);
    auto* connection = navigation->connectionItem(profile.id);
    QVERIFY(connection);
    CatalogNode catalog;
    catalog.kind = "database";
    catalog.name = catalog.database = profile.database;
    auto* database = new QTreeWidgetItem(connection, {profile.database});
    database->setData(0, Qt::UserRole, profile.id);
    database->setData(0, Qt::UserRole + 2, QVariant::fromValue(catalog));
    database->setData(0, Qt::UserRole + 3, true);
    connection->setData(0, Qt::UserRole + 3, true);
    navigation->setSnippetLibrary(loadQuerySnippets(store));
    auto* root = database->child(0);
    QVERIFY(root);
    QCOMPARE(root->text(0), QString("查询库"));
    QCOMPARE(root->childCount(), 2);
    QCOMPARE(root->child(0)->text(0), QString("报表"));
    QCOMPARE(root->child(1)->data(0, Qt::UserRole + 2).value<CatalogNode>().kind, QString("queryLibraryFile"));
    QCOMPARE(root->child(1)->text(0), QString("Shared"));

    tree->setCurrentItem(database);
    window.findChild<QToolButton*>("browse_queries")->click();
    auto* pane = tabs->currentWidget();
    QCOMPARE(pane->objectName(), QString("queryLibrary"));
    const auto tabCount = tabs->count();
    emit tree->itemDoubleClicked(root, 0);
    QCOMPARE(tabs->currentWidget(), pane);
    QCOMPARE(tabs->count(), tabCount);

    auto* grid = pane->findChild<QTableView*>("savedQueriesGrid");
    auto* type = pane->findChild<QComboBox*>("queryLibraryType");
    auto* groups = pane->findChild<QComboBox*>("queryLibraryGroup");
    auto* search = pane->findChild<QLineEdit*>("queryLibrarySearch");
    QVERIFY(grid && type && groups && search);
    QCOMPARE(grid->model()->rowCount(), 2);
    QCOMPARE(grid->model()->index(0, 0).data().toString(), QString("Shared"));
    QCOMPARE(grid->model()->index(1, 0).data().toString(), QString("Shared"));
    QCOMPARE(grid->model()->index(0, 1).data().toString(), QString("SQL 文件"));
    QCOMPARE(grid->model()->index(1, 1).data().toString(), QString("查询片段"));
    search->setText("Active users");
    QCOMPARE(grid->model()->rowCount(), 1);
    search->clear();

    type->setCurrentText("SQL 文件");
    QCOMPARE(grid->model()->rowCount(), 1);
    auto* move = pane->findChild<QToolButton*>("moveSavedQuery");
    QVERIFY(move && move->isEnabled());
    QTimer::singleShot(0, &window, [&] {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (!dialog) return;
        if (auto* picker = dialog->findChild<QComboBox*>("moveQueryGroup")) {
            picker->setCurrentIndex(picker->findData("reporting"));
            dialog->accept();
        } else dialog->reject();
    });
    move->click();
    QCOMPARE(grid->model()->index(0, 2).data().toString(), QString("报表"));
    const auto stored = loadQuerySnippets(store);
    QCOMPARE(stored.files.size(), 1);
    QCOMPARE(stored.files.front().fileName, QString("Shared.sql"));
    QCOMPARE(stored.files.front().groupId, QString("reporting"));

    type->setCurrentIndex(0);
    groups->setCurrentIndex(groups->findData("reporting"));
    QCOMPARE(grid->model()->rowCount(), 2);
    QCOMPARE(readScriptDocument(file).text, QString("SELECT 42"));
    const auto expanded = expandStoredQuerySnippets(store, profile.id, profile.database,
                                                     "{{query: Shared}} {{snippet: Shared}}");
    QVERIFY(expanded.contains("SELECT 42"));
    QVERIFY(expanded.contains("WHERE active = 1"));

    const QString longSql = "SELECT 42 AS answer\nFROM example\nWHERE active = 1;\n" +
        QString("-- Preview sample\n").repeated(1000);
    writeScriptDocument(readScriptDocument(file), file, longSql);
    auto* card = pane->findChild<QFrame*>("querySqlPreview");
    QVERIFY(card);
    auto* sql = card->findChild<SqlReadOnlyView*>("querySqlPreviewEditor");
    auto* copy = card->findChild<QToolButton*>("copyQueryPreview");
    QVERIFY(sql && copy);
    const auto previewColumn = grid->model()->columnCount() - 1;
    const auto cell = grid->visualRect(grid->model()->index(0, previewColumn));
    QVERIFY(grid->viewport()->rect().contains(cell.center()));
    QTest::mouseMove(grid->viewport(), cell.center());
    QTRY_VERIFY(card->isVisible());
    QTRY_VERIFY(sql->toPlainText().startsWith("SELECT 42 AS answer"));
    QVERIFY(sql->toPlainText().size() < longSql.size());
    QVERIFY(!sql->document()->firstBlock().layout()->formats().isEmpty());
    QVERIFY(sql->isReadOnly());
    QTest::mouseMove(sql->viewport(), sql->viewport()->rect().center());
    QTest::qWait(320);
    QVERIFY(card->isVisible());
    QVERIFY(copy->isEnabled());
    QTest::mouseClick(copy, Qt::LeftButton);
    QCOMPARE(QApplication::clipboard()->text(), longSql);
    const auto preview = qEnvironmentVariable("QUESAIL_QUERY_LIBRARY_PREVIEW_PATH");
    if (!preview.isEmpty()) {
        QCoreApplication::processEvents();
        QVERIFY(window.grab().save(preview));
    }
    search->setText("Active users");
    QVERIFY(!card->isVisible());
    const auto snippetCell = grid->visualRect(grid->model()->index(0, previewColumn));
    QTest::mouseMove(grid->viewport(), QPoint(8, snippetCell.center().y()));
    QTest::mouseMove(grid->viewport(), snippetCell.center());
    QTRY_VERIFY(card->isVisible());
    QCOMPARE(sql->toPlainText(), QString("WHERE active = 1"));
    QTest::mouseClick(copy, Qt::LeftButton);
    QCOMPARE(QApplication::clipboard()->text(), QString("WHERE active = 1"));
    QCOMPARE(tabs->count(), tabCount);
    QCOMPARE(window.findChild<QueryService*>()->sessionCount(), 0);

    updateQuerySnippets(store, [](auto &library) { library.groups.front().name = "Updated reports"; });
    auto *reporting = navigation->findCatalogItem(profile.id, [](const auto &node) {
        return node.kind == "snippetGroup" && node.key == "reporting";
    });
    QVERIFY(reporting);
    tree->setCurrentItem(reporting);
    reporting->setExpanded(true);
    navigation->expandCatalog(reporting, true);
    auto *refreshed = tree->currentItem();
    QVERIFY(refreshed && refreshed->isExpanded());
    QCOMPARE(refreshed->text(0), QString("Updated reports"));
}

void UiTest::queryLibraryStoresSqlWithoutExecutingIt() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    MainWindow window(withSqliteFixture(dir.path()));
    window.show();
    auto* tabs = window.findChild<QTabWidget*>("queryTabs");
    auto* query = dynamic_cast<QueryPane*>(tabs->currentWidget());
    QVERIFY(query);
    const QString sql = "SELECT 42 AS owned_query";
    query->editor->setPlainText(sql);
    QTimer::singleShot(0, &window, [&window] {
        for (auto* prompt : window.findChildren<QInputDialog*>()) {
            prompt->setTextValue("Owned saved query");
            prompt->accept();
        }
    });
    window.findChild<QAction*>("menuSaveQueryInLibrary")->trigger();
    QVERIFY(!query->script.path.isEmpty());
    QCOMPARE(quesail::readScriptDocument(query->script.path).text, sql);
    window.findChild<QToolButton*>("browse_queries")->click();
    auto* library = tabs->currentWidget();
    QCOMPARE(library->objectName(), QString("queryLibrary"));
    for (const auto* name : {"openSavedQuery", "newLibraryQuery", "importSavedQuery",
                              "renameSavedQuery", "removeSavedQuery"}) {
        const auto* button = library->findChild<QToolButton*>(name);
        QVERIFY2(button && !button->icon().isNull(), name);
    }
    auto* grid = library->findChild<QTableView*>("savedQueriesGrid");
    QCOMPARE(grid->model()->rowCount(), 1);
    grid->setCurrentIndex(grid->model()->index(0, 0));
    library->findChild<QToolButton*>("openSavedQuery")->click();
    QCOMPARE(tabs->currentWidget(), query);
    tabs->setCurrentWidget(library);
    auto* create = library->findChild<QToolButton*>("newLibraryQuery");
    const auto workspaceCount = tabs->count();
    const QString newName = "Z New library statement";
    const auto savedPath = QFileInfo(query->script.path).absoluteDir().filePath(newName + ".sql");
    const QString newSql = "SELECT 7 AS n;\nSELECT 8 AS m;";
    bool cancelled = false;
    QTimer::singleShot(0, &window, [&] {
        auto* dialog = library->findChild<QDialog*>("newLibraryQueryDialog");
        if (!dialog) {
            if (auto* modal = qobject_cast<QDialog*>(QApplication::activeModalWidget())) modal->reject();
            return;
        }
        dialog->findChild<QLineEdit*>("newLibraryQueryName")->setText(newName);
        dialog->findChild<SqlEditor*>("newLibraryQuerySql")->setPlainText(newSql);
        cancelled = true;
        dialog->reject();
    });
    create->click();
    QVERIFY(cancelled);
    QCOMPARE(tabs->count(), workspaceCount);
    QCOMPARE(grid->model()->rowCount(), 1);
    QVERIFY(!QFileInfo::exists(savedPath));

    library->findChild<QLineEdit*>()->setText("Owned saved query");
    bool keptDraft = false;
    QTimer::singleShot(0, &window, [&] {
        auto* dialog = library->findChild<QDialog*>("newLibraryQueryDialog");
        if (!dialog) {
            if (auto* modal = qobject_cast<QDialog*>(QApplication::activeModalWidget())) modal->reject();
            return;
        }
        auto* name = dialog->findChild<QLineEdit*>("newLibraryQueryName");
        auto* editor = dialog->findChild<SqlEditor*>("newLibraryQuerySql");
        auto* save = dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Save);
        name->setText("Owned saved query");
        editor->setPlainText(newSql);
        save->click();
        keptDraft = dialog->isVisible() && editor->toPlainText() == newSql &&
            dialog->findChild<QLabel*>("newLibraryQueryError")->text().contains("同名");
        if (keptDraft) {
            name->setText(newName + ".sql");
            save->click();
        }
        if (dialog->isVisible()) dialog->reject();
    });
    create->click();
    QVERIFY(keptDraft);
    QCOMPARE(tabs->currentWidget(), library);
    QCOMPARE(tabs->count(), workspaceCount);
    QCOMPARE(grid->model()->rowCount(), 2);
    QCOMPARE(grid->currentIndex().siblingAtColumn(0).data().toString(), newName);
    QCOMPARE(quesail::readScriptDocument(savedPath).text, newSql);
    QCOMPARE(quesail::readScriptDocument(query->script.path).text, sql);
    library->findChild<QToolButton*>("openSavedQuery")->click();
    QCOMPARE(tabs->count(), workspaceCount + 1);
    auto* opened = qobject_cast<QueryPane*>(tabs->currentWidget());
    QVERIFY(opened);
    QTRY_COMPARE(opened->editor->toPlainText(), newSql);
    QCOMPARE(opened->profileId, query->profileId);
    QCOMPARE(window.findChild<quesail::QueryService*>()->sessionCount(), 0);
}

void UiTest::automationWritesAnIndependentSQLiteCopy() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QDir root(dir.path());
    QVERIFY(root.mkdir("backups"));
    MainWindow window(withSqliteFixture(dir.path()));
    window.show();
    QTimer::singleShot(0, &window, [&] {
        auto* dialog = window.findChild<QDialog*>("quickAutomationDialog");
        if (!dialog) return;
        dialog->findChild<QLineEdit*>("automationBackupFolder")->setText(root.filePath("backups"));
        for (auto* button : dialog->findChildren<QPushButton*>())
            if (button->text() == "保存并运行一次") { button->click(); return; }
        dialog->reject();
    });
    window.findChild<QToolButton*>("openAutomation")->click();
    QDir backups(root.filePath("backups"));
    QTRY_COMPARE_WITH_TIMEOUT(backups.entryList({"*.sqlite"}, QDir::Files).size(), 1, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(quesail::LocalStore(quesail::localStorePath(dir.path()))
        .document("quick-backup-schedule").value_or(QByteArray{}).contains("lastFinished"), 5000);
    quesail::ConnectionProfile copy;
    copy.database = backups.filePath(backups.entryList({"*.sqlite"}, QDir::Files).first());
    copy.readOnly = true;
    auto db = quesail::connectDatabase(copy);
    const auto check = db->execute("SELECT COUNT(*) FROM orders", {}, quesail::cancellation());
    QVERIFY2(check.error.isEmpty(), qPrintable(check.error));
    QVERIFY(check.rows.value(0).value(0).toLongLong() > 0);
}

void UiTest::biUsesTheCurrentCachedQueryResult() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    MainWindow window(withSqliteFixture(dir.path()));
    window.show();
    auto* pane = dynamic_cast<QueryPane*>(window.findChild<QTabWidget*>("queryTabs")->currentWidget());
    QVERIFY(pane);
    pane->editor->setPlainText("SELECT 'owned item' AS category, 7 AS amount");
    QSignalSpy result(&window, &MainWindow::queryFinished);
    pane->run->click();
    QTRY_COMPARE_WITH_TIMEOUT(result.count(), 1, 3000);
    window.findChild<QToolButton*>("openBi")->click();
    auto* chart = window.findChild<QDialog*>("quickBiDialog");
    QVERIFY(chart && chart->isVisible());
    QCOMPARE(chart->findChild<QComboBox*>("biMetric")->currentText(), QString("amount"));
    QVERIFY(chart->findChild<QWidget*>("quickResultChart"));
    chart->close();
}

void UiTest::quickEntryOpensAnUnloadedFolderUnlessTheUserSwitchesTabs() {
    for (const bool switchToQuery : {false, true}) {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        MainWindow window(withSqliteFixture(dir.path()));
        window.show();
        auto* toolbar = window.findChild<quesail::ui::QuickEntryBar*>("globalToolbar");
        QVERIFY(toolbar);
        auto* tableButton = toolbar->findChild<QToolButton*>("browse_tables");
        auto* modelButton = toolbar->findChild<QToolButton*>("openModels");
        QVERIFY(tableButton && modelButton && modelButton->menu());
        const QList<QAction*> modelActions{
            window.findChild<QAction*>("menuNewErModel"),
            window.findChild<QAction*>("menuOpenErModel"),
            window.findChild<QAction*>("menuReverseErModel")};
        QCOMPARE(modelButton->menu()->actions(), modelActions);
        QCOMPARE(modelButton->menu()->objectName(), QString("toolbarPopup"));
        QVERIFY(!modelButton->icon().pixmap(24, 24).isNull());
        for (auto* action : modelActions)
            QVERIFY(action->isIconVisibleInMenu() && !action->icon().pixmap(16, 16).isNull());
        const auto* fileAction = window.findChild<QAction*>("menuOpenSql");
        QVERIFY(fileAction && fileAction->isIconVisibleInMenu() && !fileAction->icon().pixmap(16, 16).isNull());
        auto* tree = window.findChild<QTreeWidget*>("connectionTree");
        auto* tabs = window.findChild<QTabWidget*>("queryTabs");
        auto* root = tree->topLevelItem(0);
        root->setExpanded(true);
        QTRY_COMPARE(root->childCount(), 1);
        auto* database = root->child(0);
        QCOMPARE(database->childCount(), 0);
        tree->setCurrentItem(database);

        QVERIFY(!tableButton->property("categorySelected").toBool());
        QTest::mouseClick(tableButton, Qt::LeftButton);
        auto* query = tabs->currentWidget();
        if (switchToQuery) {
            QTest::mouseClick(window.findChild<QToolButton*>("browse_queries"), Qt::LeftButton);
            QVERIFY(tabs->currentWidget() != query);
            query = tabs->currentWidget();
        }
        QTRY_VERIFY(database->childCount() > 0);
        if (switchToQuery) {
            QCOMPARE(tabs->currentWidget(), query);
            QCOMPARE(tabs->count(), 2);
        } else {
            auto* objects = dynamic_cast<ObjectsPane*>(tabs->currentWidget());
            QVERIFY(objects);
            QCOMPARE(objects->folder.kind, QString("tables"));
            QCOMPARE(tree->currentItem()->parent(), database);
            QVERIFY(tableButton->property("categorySelected").toBool());
        }
    }

    // Top bar "触发器" quick entry + relaxed navigation selection + trigger-specific columns.
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto dataDir = withSqliteFixture(dir.path());
        quesail::ConnectionProfile demo;
        demo.driver = quesail::DatabaseKind::SQLite;
        demo.database = quesail::test::sqliteFixture(dir.path());
        const auto seeded = quesail::connectDatabase(demo)->executeDefinition(
            QStringLiteral("CREATE TRIGGER trg_audit AFTER INSERT ON orders BEGIN -- audit inserts\nSELECT NEW.customer_id; END"),
            {}, quesail::cancellation());
        QVERIFY2(seeded.error.isEmpty(), qPrintable(seeded.error));

        MainWindow window(dataDir);
        window.show();
        auto* toolbar = window.findChild<quesail::ui::QuickEntryBar*>("globalToolbar");
        QVERIFY(toolbar);
        auto* triggerButton = toolbar->findChild<QToolButton*>("browse_triggers");
        auto* viewButton = toolbar->findChild<QToolButton*>("browse_views");
        QVERIFY(triggerButton && viewButton);
        QVERIFY(!triggerButton->icon().pixmap(24, 24).isNull());

        auto* tree = window.findChild<QTreeWidget*>("connectionTree");
        auto* tabs = window.findChild<QTabWidget*>("queryTabs");
        auto* root = tree->topLevelItem(0);
        QVERIFY(root);
        QCOMPARE(root->childCount(), 0);
        // Select unexpanded connection root directly (neither database nor schema selected).
        tree->setCurrentItem(root);
        QTest::mouseClick(triggerButton, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT([&] {
            auto* objects = dynamic_cast<ObjectsPane*>(tabs->currentWidget());
            auto* list = objects ? objects->findChild<QTableView*>("objectList") : nullptr;
            return objects && objects->folder.kind == QStringLiteral("triggers") &&
                   list && list->model() && list->model()->rowCount() >= 1;
        }(), 5000);
        auto* objects = dynamic_cast<ObjectsPane*>(tabs->currentWidget());
        QVERIFY(objects);
        QVERIFY(triggerButton->property("categorySelected").toBool());
        auto* list = objects->findChild<QTableView*>("objectList");
        QVERIFY(list && list->model());
        QCOMPARE(list->model()->columnCount(), 5);
        QCOMPARE(list->model()->headerData(0, Qt::Horizontal).toString(), QStringLiteral("名称"));
        QCOMPARE(list->model()->headerData(1, Qt::Horizontal).toString(), QStringLiteral("所属对象"));
        QCOMPARE(list->model()->headerData(2, Qt::Horizontal).toString(), QStringLiteral("触发动作"));
        QCOMPARE(list->model()->headerData(3, Qt::Horizontal).toString(), QStringLiteral("状态"));
        QCOMPARE(list->model()->headerData(4, Qt::Horizontal).toString(), QStringLiteral("注释"));

        const auto matched = list->model()->match(list->model()->index(0, 0), Qt::DisplayRole,
                                                  QStringLiteral("trg_audit"), 1, Qt::MatchExactly);
        QCOMPARE(matched.size(), 1);
        const int row = matched.front().row();
        QCOMPARE(list->model()->index(row, 1).data().toString(), QStringLiteral("orders"));
        QCOMPARE(list->model()->index(row, 2).data().toString(), QStringLiteral("AFTER INSERT"));
        QCOMPARE(list->model()->index(row, 3).data().toString(), QStringLiteral("已启用"));
        QCOMPARE(list->model()->index(row, 4).data().toString(), QStringLiteral("—"));

        // Selecting connection root (or non-database child) also works for 视图 / 表.
        tree->setCurrentItem(root);
        QTest::mouseClick(viewButton, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT([&] {
            auto* cur = dynamic_cast<ObjectsPane*>(tabs->currentWidget());
            return cur && cur->folder.kind == QStringLiteral("views");
        }(), 5000);
        QVERIFY(viewButton->property("categorySelected").toBool());
    }
}

void UiTest::restoringObjectTabsDoesNotOverwritePreviousTableDraftTitle(){
    QTemporaryDir dir;QStringList titles;
    {MainWindow window(withSqliteFixture(dir.path()));window.show();auto* tree=window.findChild<QTreeWidget*>("connectionTree");auto* root=tree->topLevelItem(0);root->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(root->childCount(),1,3000);auto* db=root->child(0);db->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(db->childCount(),5,3000);tree->setCurrentItem(db);window.findChild<QAction*>("menuNewTable")->trigger();auto* tabs=window.findChild<QTabWidget*>("queryTabs");QVERIFY(dynamic_cast<TablePane*>(tabs->currentWidget()));tabs->setTabText(tabs->currentIndex(),"owned table draft title");auto* folder=db->child(0);QMetaObject::invokeMethod(tree,"itemDoubleClicked",Qt::DirectConnection,Q_ARG(QTreeWidgetItem*,folder),Q_ARG(int,0));QVERIFY(dynamic_cast<ObjectsPane*>(tabs->currentWidget()));QTRY_VERIFY_WITH_TIMEOUT(!window.findChild<quesail::QueryService*>()->busy(),3000);for(int i=0;i<tabs->count();++i)titles<<tabs->tabText(i);QVERIFY(window.close());}
    MainWindow restored(withSqliteFixture(dir.path()));auto* tabs=restored.findChild<QTabWidget*>("queryTabs");QCOMPARE(tabs->count(),titles.size());for(int i=0;i<tabs->count();++i)QCOMPARE(tabs->tabText(i),titles[i]);tabs->setCurrentIndex(1);QVERIFY(dynamic_cast<TablePane*>(tabs->widget(1)));
}

void UiTest::databaseErrorsRemainVisibleWithoutBlockingNewQuery() {
    QTemporaryDir dir;
    MainWindow window(withSqliteFixture(dir.path()));
    window.show();
    auto* service = window.findChild<quesail::QueryService*>();
    quesail::QueryOutcome localError;
    localError.sessionId = QuerySessionController::createLocalResultSessionId();
    localError.result.error = "owned Redis workspace failure";
    service->completed(localError);
    QVERIFY(!window.findChild<QDialog*>("databaseErrorDialog"));

    quesail::QueryOutcome error;
    error.result.error = "owned catalog failure\nSQLSTATE: XX000\nHint: <plain text>";
    service->completed(error);
    auto* dialog = window.findChild<QDialog*>("databaseErrorDialog");
    QVERIFY(dialog && dialog->isVisible());
    QVERIFY(!dialog->isModal());
    auto* details = dialog->findChild<QPlainTextEdit*>("databaseErrorDetails");
    QVERIFY(details && details->isVisible() && details->isReadOnly());
    QCOMPARE(details->toPlainText(), error.result.error);

    error.result.error = "new owned error detail\nsecond line";
    service->completed(error);
    QCOMPARE(window.findChildren<QDialog*>("databaseErrorDialog").size(), 1);
    QCOMPARE(details->toPlainText(), error.result.error);
    auto* tabs = window.findChild<QTabWidget*>("queryTabs");
    const auto count = tabs->count();
    QTest::mouseClick(window.findChild<QToolButton*>("newQuery"), Qt::LeftButton);
    QCOMPARE(tabs->count(), count + 1);
    QVERIFY(dialog->isVisible());
    dialog->accept();
}

void UiTest::rightClickMenusStartAfterMouseReleaseAndDoNotBlockOtherControls() {
    class ProbeTree : public quesail::ui::ObjectTree {
    public:
        bool inRelease = false;
    protected:
        void mouseReleaseEvent(QMouseEvent* event) override {
            inRelease = true;
            ObjectTree::mouseReleaseEvent(event);
            inRelease = false;
        }
    };
    QWidget window;
    QVBoxLayout layout(&window);
    ProbeTree tree;
    tree.setColumnCount(1);
    const auto* item = new QTreeWidgetItem(&tree,{"owned"});
    tree.setContextMenuPolicy(Qt::CustomContextMenu);
    QPushButton button("Query");
    layout.addWidget(&tree);
    layout.addWidget(&button);
    window.show();
    QSignalSpy clicked(&button,&QPushButton::clicked);
    int menus = 0;
    connect(&tree,&QWidget::customContextMenuRequested,&tree,[&](QPoint point) {
        QVERIFY(!tree.inRelease);
        QMenu menu;
        menu.addAction("owned");
        QTimer::singleShot(10,&menu,&QMenu::close);
        menu.exec(tree.viewport()->mapToGlobal(point));
        ++menus;
    });

    const auto row = tree.viewport()->mapTo(&window,tree.visualItemRect(item).center());
    for (int i = 0; i < 3; ++i) {
        QTest::mouseClick(window.windowHandle(),Qt::RightButton,Qt::NoModifier,row);
        QTRY_COMPARE(menus,i+1);
        QCoreApplication::processEvents();
        QCOMPARE(menus,i+1);
        QTest::mouseClick(window.windowHandle(),Qt::LeftButton,Qt::NoModifier,
                          button.mapTo(&window,button.rect().center()));
        QCOMPARE(clicked.count(),i+1);
    }
}

void UiTest::objectGridRightClickQueuesOneContextMenu() {
    quesail::ui::ObjectGrid grid;
    QStandardItemModel model(1,1);
    grid.setModel(&model);
    grid.setContextMenuPolicy(Qt::CustomContextMenu);
    grid.show();
    const auto cell = grid.viewport()->mapTo(&grid,grid.visualRect(model.index(0,0)).center());
    QSignalSpy menuRequests(&grid,&QWidget::customContextMenuRequested);
    QTest::mouseClick(grid.windowHandle(),Qt::RightButton,Qt::NoModifier,cell);
    QTRY_COMPARE(menuRequests.size(),1);
    QCoreApplication::processEvents();
    QCOMPARE(menuRequests.size(),1);
}

void UiTest::sqlLineCommandsRespectSelectionBoundaryUndoAndReadOnly(){
    SqlEditor editor;editor.setPlainText("SELECT 中文;\n  FROM owned;\nWHERE id=1;");auto cursor=editor.textCursor();cursor.setPosition(0);cursor.setPosition(QString("SELECT 中文;\n  FROM owned;\n").size(),QTextCursor::KeepAnchor);editor.setTextCursor(cursor);
    QTest::keyClick(&editor,Qt::Key_Tab);QCOMPARE(editor.toPlainText(),QString("    SELECT 中文;\n      FROM owned;\nWHERE id=1;"));editor.undo();QCOMPARE(editor.toPlainText(),QString("SELECT 中文;\n  FROM owned;\nWHERE id=1;"));
    cursor.setPosition(0);cursor.setPosition(QString("SELECT 中文;\n  FROM owned;\n").size(),QTextCursor::KeepAnchor);editor.setTextCursor(cursor);editor.toggleLineComment();QCOMPARE(editor.toPlainText(),QString("-- SELECT 中文;\n  -- FROM owned;\nWHERE id=1;"));editor.toggleLineComment();QCOMPARE(editor.toPlainText(),QString("SELECT 中文;\n  FROM owned;\nWHERE id=1;"));editor.undo();QVERIFY(editor.toPlainText().startsWith("-- SELECT"));editor.undo();QVERIFY(editor.toPlainText().startsWith("SELECT"));
    editor.setPlainText("\tfirst\n  second\n\nthird");cursor=editor.textCursor();cursor.setPosition(16);cursor.setPosition(0,QTextCursor::KeepAnchor);editor.setTextCursor(cursor);editor.indentLines(true);QCOMPARE(editor.toPlainText(),QString("first\nsecond\n\nthird"));QVERIFY(editor.textCursor().position()<editor.textCursor().anchor());editor.undo();QCOMPARE(editor.toPlainText(),QString("\tfirst\n  second\n\nthird"));
    editor.setPlainText("    SELECT 1");cursor=editor.textCursor();cursor.setPosition(7);editor.setTextCursor(cursor);QTest::keyClick(&editor,Qt::Key_Backtab);QCOMPARE(editor.toPlainText(),QString("SELECT 1"));QCOMPARE(editor.textCursor().position(),3);editor.undo();
    editor.setReadOnly(true);const auto original=editor.toPlainText();QTest::keyClick(&editor,Qt::Key_Tab);QTest::keyClick(&editor,Qt::Key_Backtab);editor.indentLines();editor.toggleLineComment();QCOMPARE(editor.toPlainText(),original);
}

void UiTest::sqlGoToLineUsesDocumentBoundsWithoutEditing(){
    SqlEditor editor;editor.show();editor.setPlainText("SELECT 1;\nSELECT 2;\nSELECT 3;");bool checked=false;QTimer::singleShot(20,&editor,[&]{auto* dialog=qobject_cast<QInputDialog*>(QApplication::activeModalWidget());QVERIFY(dialog);QCOMPARE(dialog->intMaximum(),3);dialog->setIntValue(3);checked=true;dialog->accept();});editor.goToLine();QVERIFY(checked);QCOMPARE(editor.textCursor().blockNumber(),2);QCOMPARE(editor.textCursor().positionInBlock(),0);QCOMPARE(editor.toPlainText(),QString("SELECT 1;\nSELECT 2;\nSELECT 3;"));
}

void UiTest::sqlFindReplaceWrapsHonorsIdentifiersAndUndoesAsOneEdit(){
    SqlEditor editor;editor.show();editor.setPlainText("foo Foo foo_bar $foo foo$\nfoo");editor.moveCursor(QTextCursor::Start);editor.showFind(true);QVERIFY(!editor.findChild<QDialog*>("sqlFindDialog"));
    auto* bar=editor.findChild<QWidget*>("sqlFindBar");QVERIFY(bar && bar->isVisible());auto* find=editor.findChild<QLineEdit*>("sqlFindText");auto* replacement=editor.findChild<QLineEdit*>("sqlReplaceText");auto* whole=editor.findChild<QAbstractButton*>("sqlFindWord");QVERIFY(find && replacement && whole);
    find->setText("foo");whole->setChecked(true);QCOMPARE(editor.textCursor().selectionStart(),0);QVERIFY(editor.findNext());QCOMPARE(editor.textCursor().selectedText(),QString("Foo"));QVERIFY(editor.findNext());QCOMPARE(editor.textCursor().selectionStart(),26);QVERIFY(editor.findNext());QCOMPARE(editor.textCursor().selectionStart(),0);QVERIFY(editor.findNext(true));QCOMPARE(editor.textCursor().selectionStart(),26);
    replacement->setText("\\1$literal");editor.replaceAll();QCOMPARE(editor.toPlainText(),QString("\\1$literal \\1$literal foo_bar $foo foo$\n\\1$literal"));editor.undo();QCOMPARE(editor.toPlainText(),QString("foo Foo foo_bar $foo foo$\nfoo"));
    editor.findChild<QAbstractButton*>("sqlFindCase")->setChecked(true);editor.moveCursor(QTextCursor::Start);editor.findNext();replacement->setText("done");editor.replaceCurrent();QVERIFY(editor.toPlainText().startsWith("done Foo"));editor.undo();QVERIFY(editor.toPlainText().startsWith("foo Foo"));
    editor.setReadOnly(true);editor.replaceAll();QVERIFY(editor.toPlainText().startsWith("foo Foo"));editor.hide();QVERIFY(!bar->isVisible());
}

void UiTest::sqlReplaceAllRefusesOversizedChangesWithoutPartialEdits(){
    SqlEditor editor;editor.show();editor.setPlainText(QString("z ").repeated(100001));editor.showFind(true);auto* find=editor.findChild<QLineEdit*>("sqlFindText");auto* replacement=editor.findChild<QLineEdit*>("sqlReplaceText");find->setText("z");replacement->setText("x");const auto original=editor.toPlainText();editor.replaceAll();QCOMPARE(editor.toPlainText(),original);QVERIFY(editor.findChild<QLabel*>("sqlFindStatus")->text().contains("100000"));
    editor.setPlainText(QString("z ").repeated(100));replacement->setText(QString(65536,QChar('x')));const auto small=editor.toPlainText();editor.replaceAll();QCOMPARE(editor.toPlainText(),small);QVERIFY(editor.findChild<QLabel*>("sqlFindStatus")->text().contains("4 MiB"));
    replacement->clear();editor.replaceAll();QCOMPARE(editor.toPlainText(),QString(100,QChar(' ')));editor.undo();QCOMPARE(editor.toPlainText(),small);
}

void UiTest::findMenuTargetsCurrentSqlTabAndHidesOnTabChange(){
    QTemporaryDir dir;MainWindow window(withSqliteFixture(dir.path()));window.show();auto* tabs=window.findChild<QTabWidget*>("queryTabs");auto* original=dynamic_cast<QueryPane*>(tabs->currentWidget());QVERIFY(original);QTest::mouseClick(window.findChild<QToolButton*>("newQuery"),Qt::LeftButton);auto* current=dynamic_cast<QueryPane*>(tabs->currentWidget());QVERIFY(current && current!=original);current->editor->setPlainText("SELECT owned_token");current->editor->moveCursor(QTextCursor::Start);window.findChild<QAction*>("menuFindSql")->trigger();auto* bar=current->editor->findChild<QWidget*>("sqlFindBar");QVERIFY(bar && bar->isVisible());QVERIFY(!current->editor->findChild<QDialog*>("sqlFindDialog"));QVERIFY(!original->editor->findChild<QWidget*>("sqlFindBar"));bar->findChild<QLineEdit*>("sqlFindText")->setText("owned_token");current->editor->findNext();QCOMPARE(current->editor->textCursor().selectedText(),QString("owned_token"));tabs->setCurrentWidget(original);QVERIFY(!bar->isVisible());
}

void UiTest::resultCellInspectionWaitsForMouseRelease() {
    QWidget window;
    QVBoxLayout layout(&window);
    quesail::ui::ObjectGrid grid;
    layout.addWidget(&grid);
    ResultModel model;
    quesail::QueryResult result;
    result.columns = {"owned"};
    result.rows = {{1}};
    model.setResult(result);
    grid.setModel(&model);
    quesail::ui::configureResultGrid(&grid);
    window.show();
    checkDialogAfterMouseRelease(grid.viewport(),grid.visualRect(model.index(0,0)).center(),
                                 "resultCellDialog");
}

void UiTest::showCreateTableResultOpensReadOnlyDdl() {
    quesail::ui::ObjectGrid grid;
    ResultModel model;
    grid.setModel(&model);
    quesail::ui::configureResultGrid(&grid);
    quesail::QueryResult result;
    result.columns = {"Table","Create Table"};
    result.columnTypes = {"VARCHAR","LONGTEXT"};
    const QString ddl = "CREATE TABLE `notes` (\n  id BIGINT PRIMARY KEY,\n  txt TEXT COMMENT '原始;文本'\n)";
    result.rows = {{"notes",ddl}};
    model.setResult(result);
    grid.show();
    bool readOnly = false;
    QString inspected;
    QTimer::singleShot(20,&grid,[&] {
        auto *dialog = grid.findChild<QDialog*>("resultCellDialog");
        if (!dialog) return;
        if (auto *text = dialog->findChild<QPlainTextEdit*>("resultCellText")) {
            inspected = text->toPlainText();
            readOnly = text->isReadOnly();
        }
        dialog->accept();
    });
    grid.doubleClicked(model.index(0,1));
    QCOMPARE(inspected,ddl);
    QVERIFY(readOnly);
}

void UiTest::resultGridsInspectJsonAndCopyEmptyNullBinaryAndHeaders(){
    quesail::ui::ObjectGrid grid;ResultModel model;grid.setModel(&model);quesail::ui::configureResultGrid(&grid);quesail::QueryResult result;result.columns={"first","second"};result.columnTypes={"TEXT","BLOB"};result.rows={{QString(""),QVariant{}},{QString("a\tb"),QByteArray::fromHex("00ff")}};model.setResult(result);grid.selectAll();
    QCOMPARE(quesail::ui::resultSelectionText(&grid),QString("\tNULL\n\"a\tb\"\t00ff"));QCOMPARE(quesail::ui::resultSelectionText(&grid,true),QString("first\tsecond\n\tNULL\n\"a\tb\"\t00ff"));QCOMPARE(model.headerData(0,Qt::Horizontal,Qt::DisplayRole).toString(),QString("first\nTEXT"));
    grid.horizontalHeader()->moveSection(0,1);QCOMPARE(quesail::ui::resultSelectionText(&grid,true),QString("second\tfirst\nNULL\t\n00ff\t\"a\tb\""));grid.horizontalHeader()->moveSection(0,1);
    result.rows={{QString("{\"owned\": 1}"),QVariant{}}};model.setResult(result);grid.show();bool inspected=false;
    QTimer::singleShot(20,&grid,[&]{auto* dialog=grid.findChild<QDialog*>("resultCellDialog");if(!dialog)return;auto* text=dialog->findChild<QPlainTextEdit*>("resultCellText");QVERIFY(text && text->isReadOnly());QVERIFY(dialog->findChild<QPlainTextEdit*>("resultCellJson")->toPlainText().contains("owned"));inspected=true;dialog->reject();});
    grid.doubleClicked(model.index(0,0));QVERIFY(inspected);
    grid.setCurrentIndex(model.index(0,0));bool contextOpened=false;QTimer::singleShot(20,&grid,[&]{auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;QStringList labels;for(auto* action:menu->actions())labels<<action->text();QVERIFY(labels.contains("复制并包含列名"));contextOpened=true;menu->close();});QTest::keyClick(&grid,Qt::Key_F10,Qt::ShiftModifier);QVERIFY(contextOpened);
    result.columns={"bounded"};result.columnTypes.clear();result.rows.clear();for(int i=0;i<10001;++i)result.rows<<QVector<QVariant>{i};model.setResult(result);grid.selectAll();QVERIFY_THROWS_EXCEPTION(std::runtime_error,quesail::ui::resultSelectionText(&grid));
}

void UiTest::limitedCteSortKeepsTheExecutedSubset() {
    QTemporaryDir dir;
    MainWindow window(withSqliteFixture(dir.path()));
    window.show();
    auto *pane = qobject_cast<QueryPane *>(window.findChild<QTabWidget *>("queryTabs")->currentWidget());
    QVERIFY(pane);
    const QString query = "WITH items(n) AS (VALUES (5),(9),(1),(5)) "
                          "SELECT n, count(*) AS qty FROM items GROUP BY n ORDER BY n DESC LIMIT 2;";
    pane->editor->setPlainText(query);
    QSignalSpy completed(window.findChild<quesail::QueryService *>(), &quesail::QueryService::completed);
    pane->run->click();
    QTRY_COMPARE(completed.size(),1);
    QTRY_VERIFY(!pane->executing);
    QCOMPARE(pane->model->rowCount(),2);
    QCOMPARE(pane->model->displayedResult().rows.front().front().toInt(),9);
    pane->table->horizontalHeader()->sectionClicked(0);
    const auto sorted = pane->model->displayedResult();
    QCOMPARE(sorted.rows.size(),2);
    QCOMPARE(sorted.rows.front().front().toInt(),5);
    QCOMPARE(sorted.rows.front().last().toInt(),2);
    QCOMPARE(sorted.rows.back().front().toInt(),9);
    pane->table->horizontalHeader()->sectionClicked(0);
    QCOMPARE(pane->model->displayedResult().rows.front().front().toInt(),9);
    QCOMPARE(pane->editor->toPlainText(),query);
    QCOMPARE(completed.size(),1);
}

void UiTest::queryResultFiltersAndSortsLocalRows() {
    using Op = ResultModel::FilterOperator;
    QueryPane pane({}, quesail::WorkspaceTabKind::Query);
    pane.show();
    auto* filter = pane.findChild<QToolButton*>("queryResultFilter");
    auto* sort = pane.findChild<QToolButton*>("queryResultSort");
    auto* count = pane.findChild<QLabel*>("queryFilteredResultCount");
    QVERIFY(filter && sort && count);
    QVERIFY(!filter->isEnabled());
    const auto huge = std::numeric_limits<quint64>::max();
    quesail::QueryResult result;
    result.columns = {"id", "name", "name"};
    result.columnTypes = {"INT", "TEXT", "TEXT"};
    result.rows = {{QVariant::fromValue(huge), "group", "delta"},
                   {9.5, "group", "BETA"},
                   {qulonglong(9007199254740993ULL), "OTHER", "gamma"},
                   {9.5, "Group", "alpha"},
                   {-10, "group", "epsilon"},
                   {9007199254740992.0, "other", "gamma"},
                   {QVariant{}, "group", "null id"}};
    pane.model->setResult(result);
    QVERIFY(filter->isEnabled() && sort->isEnabled());
    pane.table->horizontalHeader()->sectionClicked(0);
    QCOMPARE(pane.model->displayedResult().rows.value(0).value(0).toInt(), -10);
    QCOMPARE(pane.model->displayedResult().rows.value(4).value(0).toULongLong(), 9007199254740993ULL);
    QCOMPARE(pane.model->displayedResult().rows.value(5).value(0).toULongLong(), huge);
    QVERIFY(pane.model->displayedResult().rows.last().value(0).isNull());
    pane.table->horizontalHeader()->sectionClicked(0);
    QCOMPARE(pane.model->displayedResult().rows.front().value(0).toULongLong(), huge);
    QVERIFY(pane.model->displayedResult().rows.last().value(0).isNull());
    pane.model->setSortColumn(0, Qt::AscendingOrder);
    pane.model->setSortColumn(2, Qt::AscendingOrder, true);
    QCOMPARE(pane.model->displayedResult().rows[1][2].toString(), QString("alpha"));

    bool applied = false;
    QTimer::singleShot(0, &pane, [&] {
        auto* dialog = pane.findChild<QDialog*>("queryResultFilterDialog");
        if (!dialog) return;
        auto* columns = dialog->findChild<QComboBox*>("queryResultFilterColumn");
        auto* operation = dialog->findChild<QComboBox*>("queryResultFilterOperator");
        auto* value = dialog->findChild<QLineEdit*>("queryResultFilterValue");
        auto* apply = dialog->findChild<QPushButton*>("applyQueryResultFilter");
        if (!columns || !operation || !value || !apply) {
            dialog->reject();
            return;
        }
        QVERIFY(columns->itemText(1) != columns->itemText(2));
        columns->setCurrentIndex(1);
        operation->setCurrentIndex(operation->findData(int(Op::Equals)));
        value->setText("GROUP");
        applied = true;
        apply->click();
    });
    filter->click();
    QVERIFY(applied);
    QCOMPARE(pane.model->rowCount(), 5);
    QCOMPARE(pane.model->result().rows.size(), 7);
    QVERIFY(count->text().contains("5 / 7"));
    pane.table->selectAll();
    QVERIFY(!quesail::ui::resultSelectionText(pane.table, true).contains("gamma"));
    QCOMPARE(pane.model->displayedResult().rows[1][2].toString(), QString("alpha"));
    QVERIFY(pane.model->displayedResult().rows.last().value(0).isNull());

    pane.model->setFilter(ResultModel::Filter{0, Op::IsNull, {}});
    QCOMPARE(pane.model->rowCount(), 1);
    QVERIFY(pane.model->displayedResult().rows.front().value(0).isNull());
    bool cleared = false;
    QTimer::singleShot(0, &pane, [&] {
        auto* dialog = pane.findChild<QDialog*>("queryResultFilterDialog");
        if (!dialog) return;
        if (auto* clear = dialog->findChild<QPushButton*>("clearQueryResultFilter")) {
            cleared = true;
            clear->click();
        } else dialog->reject();
    });
    filter->click();
    QVERIFY(cleared);
    QCOMPARE(pane.model->rowCount(), 7);
    QCOMPARE(pane.model->sortColumns().size(), 2);
    pane.model->setFilter(ResultModel::Filter{2, Op::StartsWith, "nobody"});
    QCOMPARE(pane.model->rowCount(), 0);
    pane.model->setResult(result);
    QCOMPARE(pane.model->displayedResult().rows, result.rows);
    QVERIFY(!pane.table->horizontalHeader()->isSortIndicatorShown());
}

void UiTest::queryResultColumnToolsRespectHiddenFieldsAndResultShape() {
    QueryPane pane({}, quesail::WorkspaceTabKind::Query);
    pane.show();
    auto* columns = pane.findChild<QToolButton*>("queryResultColumns");
    auto* jump = pane.findChild<QToolButton*>("queryResultColumnJump");
    QVERIFY(columns && jump);
    QVERIFY(!columns->isEnabled());
    quesail::QueryResult result;
    result.columns = {"id", "details", "details"};
    result.rows = {{1, QString("left"), QString("right")}};
    pane.model->setResult(result);
    QVERIFY(columns->isEnabled());

    bool edited = false;
    QTimer::singleShot(0, &pane, [&] {
        auto* dialog = pane.findChild<QDialog*>("resultColumnVisibilityDialog");
        if (!dialog)
            return;
        auto* list = dialog->findChild<QTreeWidget*>("resultColumnList");
        if (list && list->topLevelItemCount() == 3) {
            list->topLevelItem(1)->setCheckState(0, Qt::Unchecked);
            edited = true;
        }
        dialog->accept();
    });
    columns->click();
    QVERIFY(edited);
    QVERIFY(pane.table->isColumnHidden(1));
    pane.table->selectAll();
    QCOMPARE(quesail::ui::resultSelectionText(pane.table, true), QString("id\tdetails\n1\tright"));
    pane.model->setResult(result);
    QVERIFY(pane.table->isColumnHidden(1));

    bool located = false;
    QTimer::singleShot(0, &pane, [&] {
        auto* dialog = pane.findChild<QDialog*>("resultColumnJumpDialog");
        if (!dialog)
            return;
        auto* search = dialog->findChild<QLineEdit*>("resultColumnSearch");
        auto* list = dialog->findChild<QTreeWidget*>("resultColumnList");
        if (search && list && list->topLevelItemCount() == 3) {
            search->setText("DETAIL");
            located = list->topLevelItem(0)->isHidden();
            list->setCurrentItem(list->topLevelItem(1));
        }
        dialog->accept();
    });
    jump->click();
    QVERIFY(located);
    QVERIFY(!pane.table->isColumnHidden(1));
    QCOMPARE(pane.table->currentIndex().column(), 1);
    pane.table->setColumnHidden(1, true);
    result.columns[1] = "changed_result";
    pane.model->setResult(result);
    QVERIFY(!pane.table->isColumnHidden(1));
    pane.resultTabs->setCurrentWidget(pane.messages);
    QVERIFY(!jump->isEnabled());
}

void UiTest::oracleUserDialogMasksPasswordAndValidatesConfirmationWithoutConnecting(){
    quesail::QueryService service;quesail::ConnectionProfile p;p.driver=quesail::DatabaseKind::Oracle;p.database="owned_pdb";
    NamespaceDialog dialog(p,quesail::NamespaceKind::Schema,service);auto password="N9_"+QUuid::createUuid().toString(QUuid::Id128).left(16);
    dialog.findChild<QLineEdit*>("namespaceName")->setText("OWNED_UI_USER");auto* input=dialog.findChild<QLineEdit*>("namespacePassword");input->setText(password);QCOMPARE(input->echoMode(),QLineEdit::Password);
    auto* preview=dialog.findChild<QPlainTextEdit*>("namespaceSqlPreview");QVERIFY(preview->toPlainText().contains("不一致"));auto* ok=dialog.findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok);QVERIFY(!ok->isEnabled());
    dialog.findChild<QLineEdit*>("namespaceConfirmPassword")->setText(password);QVERIFY(ok->isEnabled());QVERIFY(preview->toPlainText().contains("<password>"));QVERIFY(!preview->toPlainText().contains(password));QVERIFY(!service.busy());
    // No event loop here: the deferred options request is cancelled with the dialog.
}

void UiTest::sqlFileDocumentsSaveAndRestoreDraftsWithoutOverwritingExternalChanges(){
    QTemporaryDir directory;const auto path=directory.filePath("owned.sql");quesail::ScriptDocument empty;auto script=quesail::writeScriptDocument(empty,path,"SELECT 71;\n");
    {
        MainWindow window(withSqliteFixture(directory.path()));window.show();auto* tabs=window.findChild<QTabWidget*>("queryTabs");auto* pane=dynamic_cast<QueryPane*>(tabs->currentWidget());QVERIFY(pane);pane->setScriptDocument(script);QVERIFY(!pane->dirty());pane->editor->setPlainText("SELECT 73;\n");QVERIFY(pane->dirty());QVERIFY(pane->saveSqlFile());QCOMPARE(quesail::readScriptDocument(path).text,QString("SELECT 73;\n"));
        pane->editor->setPlainText("SELECT 79;\n");QFile external(path);QVERIFY(external.open(QIODevice::WriteOnly|QIODevice::Truncate));external.write("SELECT 83;\n");external.close();QTimer::singleShot(20,&window,[]{auto* dialog=qobject_cast<quesail::ui::MessageDialog*>(QApplication::activeModalWidget());if(dialog)dialog->button(QMessageBox::Cancel)->click();});QVERIFY(!pane->saveSqlFile());QCOMPARE(quesail::readScriptDocument(path).text,QString("SELECT 83;\n"));QVERIFY(pane->dirty());window.close();
    }
    MainWindow restored(withSqliteFixture(directory.path()));auto* tabs=restored.findChild<QTabWidget*>("queryTabs");auto* pane=dynamic_cast<QueryPane*>(tabs->currentWidget());QVERIFY(pane);QCOMPARE(pane->script.path,QFileInfo(path).canonicalFilePath());QCOMPARE(pane->editor->toPlainText(),QString("SELECT 79;\n"));QVERIFY(pane->dirty());QCOMPARE(quesail::readScriptDocument(path).text,QString("SELECT 83;\n"));QCOMPARE(restored.findChild<QTreeWidget*>("connectionTree")->topLevelItem(0)->childCount(),0);
}

void UiTest::largeSqlFilesLoadHighlightEditAndRestore() {
    QTemporaryDir directory;
    const auto path = directory.filePath("large.sql");
    const QByteArray row = "INSERT INTO owned VALUES (123, '" + QByteArray(152, 'a') + "');\n";
    const int sizeMiB = qBound(8, qEnvironmentVariableIntValue("QUESAIL_TEST_LARGE_SQL_MIB"), 120);
    const int rows = sizeMiB * 1024 * 1024 / row.size();
    const QByteArray longLine = "INSERT INTO owned VALUES ('" + QByteArray(550000, 'x') + "');\n";
    const QByteArray tail = "SELECT unique_marker;\n";
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(row.repeated(rows)), qint64(row.size()) * rows);
        QCOMPARE(file.write(longLine), qint64(longLine.size()));
        QCOMPARE(file.write(tail), qint64(tail.size()));
    }
    const int length = row.size() * rows + longLine.size() + tail.size();
    QString canonicalPath;
    {
        MainWindow window(withSqliteFixture(directory.path()));
        window.show();
        auto *tabs = window.findChild<QTabWidget *>("queryTabs");
        auto *pane = dynamic_cast<QueryPane *>(tabs->currentWidget());
        QVERIFY(pane);
        auto *editor = pane->editor;
        pane->editor->applyPreferences(12, 4, true);
        qint64 lastTick = 0, longestTickMs = 0, firstTextMs = -1;
        QElapsedTimer duration;
        QTimer heartbeat;
        heartbeat.setInterval(10);
        connect(&heartbeat, &QTimer::timeout, pane, [&] {
            const auto now = duration.elapsed();
            longestTickMs = qMax(longestTickMs, now - lastTick);
            lastTick = now;
            if (firstTextMs < 0 && !editor->document()->isEmpty())
                firstTextMs = now;
        });
        duration.start();
        heartbeat.start();
        pane->openScriptFile(path);
        QVERIFY(!pane->scriptReady());
        QVERIFY(editor->isReadOnly());
        QVERIFY(pane->findChild<QLabel *>("sqlScriptPolicy")->isVisible());
        QTRY_VERIFY_WITH_TIMEOUT(pane->scriptReady(), 25000);
        longestTickMs = qMax(longestTickMs, duration.elapsed() - lastTick);
        const auto openMs = duration.restart();
        heartbeat.stop();
        QVERIFY(firstTextMs >= 0);
        QVERIFY(firstTextMs < openMs);
        qInfo() << "First text ms" << firstTextMs << "longest GUI heartbeat ms" << longestTickMs;
        if (qEnvironmentVariableIsSet("QUESAIL_TEST_LARGE_SQL_MIB"))
            qInfo().noquote() << quesail::operationLogSnapshot().text;
        canonicalPath = pane->script.path;
        QCOMPARE(editor->document()->characterCount(), length + 1);
        QCOMPARE(editor->document()->documentMargin(), qreal(0));
        QVERIFY(editor->largeDocument());
        QVERIFY(!editor->isReadOnly());
        QVERIFY(!pane->dirty());
        QVERIFY(!pane->run->isEnabled());
        QVERIFY(!pane->parseAst->isEnabled());
        QCOMPARE(editor->lineWrapMode(), QPlainTextEdit::NoWrap);
        QVERIFY(pane->findChild<QLabel *>("sqlScriptPolicy")->text().contains("快速高亮"));
        QTRY_VERIFY(!editor->document()->firstBlock().layout()->formats().isEmpty());
        for (int i = 1; i <= 15; ++i) {
            editor->verticalScrollBar()->setValue(editor->verticalScrollBar()->maximum() * i / 16);
            editor->viewport()->grab();
        }
        const auto scrollMs = duration.restart();
        QTextCursor cursor(editor->document()->findBlockByNumber(rows + 1));
        editor->setTextCursor(cursor);
        editor->ensureCursorVisible();
        QTRY_VERIFY(!cursor.block().layout()->formats().isEmpty());
        QVERIFY(editor->document()->firstBlock().layout()->formats().isEmpty());
        cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
        editor->setTextCursor(cursor);
        QVERIFY(pane->run->isEnabled());
        QVERIFY(pane->parseAst->isEnabled());
        editor->showCompletion();
        QVERIFY(!editor->findChild<QTreeView *>("sqlCompletionPopup")->isVisible());
        editor->insertPlainText("SELECT edited_marker;");
        QVERIFY(pane->dirty());
        editor->undo();
        QCOMPARE(cursor.block().text(), QString("SELECT unique_marker;"));
        QVERIFY(!pane->dirty());
        editor->showFind(true);
        editor->findChild<QLineEdit *>("sqlFindText")->setText("unique_marker");
        editor->findChild<QLineEdit *>("sqlReplaceText")->setText("saved_marker");
        QVERIFY(editor->findNext(true));
        editor->replaceCurrent();
        QCOMPARE(cursor.block().text(), QString("SELECT saved_marker;"));
        const auto editMs = duration.restart();
        QVERIFY(pane->saveSqlFile());
        QCOMPARE(QFileInfo(path).size(), qint64(length - 1));
        const auto saveMs = duration.restart();
        if (auto *findBar = editor->findChild<QWidget *>("sqlFindBar")) findBar->hide();
        cursor.setPosition(cursor.block().position());
        cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
        editor->setTextCursor(cursor);
        editor->insertPlainText("SELECT unsaved_draft_marker;");
        const auto session = pane->sessionState();
        QVERIFY(session["externalSql"].toBool());
        QVERIFY(!session.contains("sql"));
        QVERIFY(window.close());
        qInfo() << "Large SQL" << length << "bytes"
                << "open ms" << openMs << "15 scroll jumps ms" << scrollMs
                << "edit and find ms" << editMs << "save ms" << saveMs
                << "save workspace ms" << duration.elapsed();
    }
    MainWindow restored(withSqliteFixture(directory.path()));
    restored.show();
    auto *pane = dynamic_cast<QueryPane *>(restored.findChild<QTabWidget *>("queryTabs")->currentWidget());
    QVERIFY(pane);
    QTRY_VERIFY_WITH_TIMEOUT(pane->scriptReady(), 25000);
    QCOMPARE(pane->script.path, canonicalPath);
    QVERIFY(pane->dirty());
    QCOMPARE(pane->editor->document()->findBlockByNumber(rows + 1).text(),
             QString("SELECT unsaved_draft_marker;"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QVERIFY(file.seek(file.size() - 25));
    QVERIFY(file.readAll().endsWith("SELECT saved_marker;\n"));
}

void UiTest::sqlOutlineSelectsAndCopiesOriginalUnicodeSql() {
    QTemporaryDir directory;
    MainWindow window(withSqliteFixture(directory.path()));
    window.resize(1250, 760);
    window.show();
    auto *tabs = window.findChild<QTabWidget *>("queryTabs");
    auto *query = dynamic_cast<QueryPane *>(tabs->currentWidget());
    QVERIFY(query);
    query->editor->setDiagnosticContext(quesail::DatabaseKind::MySQL);
    query->editor->setPlainText(QString::fromUtf8(
        "-- 中文 😀\nCREATE TABLE owned (id INT);\n"
        "DELIMITER $$\nCREATE PROCEDURE owned_p(IN p INT) BEGIN\n"
        "IF p > 0 THEN SELECT '实际;' AS note; ELSE SELECT 0; END IF;\n"
        "END$$\nDELIMITER ;\nDROP TABLE owned;"));
    auto *toggle = query->findChild<QToolButton *>("toggleSqlOutline");
    auto *tree = query->findChild<QTreeWidget *>("sqlOutlineTree");
    QVERIFY(toggle && tree);
    QVERIFY(!tree->isVisible());
    toggle->click();
    QTRY_COMPARE_WITH_TIMEOUT(tree->topLevelItemCount(), 3, 4500);
    QVERIFY(tree->isEnabled());
    tree->expandAll();
    QTreeWidgetItemIterator cursor(tree);
    while (*cursor && !(*cursor)->text(0).startsWith("SELECT '实际;'")) ++cursor;
    auto *node = *cursor;
    QVERIFY(node);
    tree->scrollToItem(node);
    QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier, tree->visualItemRect(node).center());
    QCOMPARE(query->editor->textCursor().selectedText(), QString("SELECT '实际;' AS note;"));
    QCOMPARE(query->editor->textCursor().position(), query->editor->textCursor().selectionStart());
    bool copied = false;
    QTimer::singleShot(20, tree, [&] {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        if (!menu) return;
        auto *action = menu->findChild<QAction *>("sqlOutlineCopy");
        if (action) {
            action->trigger();
            copied = true;
        }
        menu->close();
    });
    QVERIFY(QMetaObject::invokeMethod(tree, "customContextMenuRequested", Qt::DirectConnection,
                                      Q_ARG(QPoint, tree->visualItemRect(node).center())));
    QVERIFY(copied);
    QCOMPARE(QApplication::clipboard()->text(), QString("SELECT '实际;' AS note;"));
    query->editor->setPlainText("DROP TABLE next_table;");
    QVERIFY(!tree->isEnabled());
    QTRY_VERIFY_WITH_TIMEOUT(tree->isEnabled() && tree->topLevelItemCount() == 1, 4500);
    QCOMPARE(tree->topLevelItem(0)->text(0), QString("DROP TABLE next_table"));
    QCOMPARE(query->sessionState()["outlineOpen"].toBool(), true);

    quesail::ConnectionProfile profile;
    profile.driver = quesail::DatabaseKind::PostgreSQL;
    quesail::CatalogNode object;
    object.kind = "function";
    object.name = object.object = "owned_f";
    SourcePane source(profile, object, true);
    source.resize(900, 600);
    source.show();
    quesail::SourceDefinition definition;
    definition.node = object;
    definition.exists = true;
    definition.sql = "CREATE FUNCTION owned_f() RETURNS INT AS $$BEGIN RETURN 5; END;$$ LANGUAGE plpgsql;";
    source.acceptDefinition(definition);
    auto *sourceTree = source.findChild<QTreeWidget *>("sqlOutlineTree");
    QVERIFY(sourceTree && sourceTree->isVisible());
    QTRY_COMPARE_WITH_TIMEOUT(sourceTree->topLevelItemCount(), 1, 4500);
    QVERIFY(sourceTree->topLevelItem(0)->text(0).contains("owned_f"));
    definition.sql.replace("owned_f", "reloaded_f");
    source.acceptDefinition(definition);
    QTRY_VERIFY_WITH_TIMEOUT(sourceTree->topLevelItemCount() == 1 &&
        sourceTree->topLevelItem(0)->text(0).contains("reloaded_f"), 4500);
}

void UiTest::oversizedSqlShowsReadOnlyPrefix() {
    QTemporaryDir directory;
    const auto path = directory.filePath("oversized.sql");
    {
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly));
        const QByteArray prefix = QByteArray("SELECT 1;\n").repeated(4096);
        QCOMPARE(file.write(prefix), qint64(prefix.size()));
        QVERIFY(file.resize(qint64(quesail::editableScriptBytes) + 1));
    }
    QueryPane pane({}, quesail::WorkspaceTabKind::Query);
    pane.show();
    pane.openScriptFile(path);
    auto *policy = pane.findChild<QLabel *>("sqlScriptPolicy");
    QTRY_VERIFY_WITH_TIMEOUT(policy->text().contains("128 MiB"), 5000);
    QVERIFY(policy->text().contains("仅预览文件开头"));
    QCOMPARE(pane.editor->document()->firstBlock().text(), QString("SELECT 1;"));
    QVERIFY(pane.editor->isReadOnly());
    QVERIFY(!pane.scriptReady());
    QVERIFY(!pane.run->isEnabled());
    QVERIFY(!pane.saveSqlFile());
    QCOMPARE(QFileInfo(path).size(), qint64(quesail::editableScriptBytes) + 1);
}

void UiTest::graphResultsAppearOnlyForGraphColumns_data() {
    QTest::addColumn<quesail::DatabaseKind>("driver");
    QTest::newRow("Cypher") << quesail::DatabaseKind::Neo4j;
    QTest::newRow("nGQL") << quesail::DatabaseKind::NebulaGraph;
}

void UiTest::graphResultsAppearOnlyForGraphColumns() {
    QFETCH(quesail::DatabaseKind,driver);
    QueryPane pane({},quesail::WorkspaceTabKind::Query);
    pane.setConnectionCapabilities(driver,false);
    quesail::QueryResult rows;
    rows.columns={"path"};
    rows.columnTypes={"PATH"};
    rows.rows={{QString(R"({"kind":"path","nodes":[{"kind":"node","id":"a","labels":["House"]},{"kind":"node","id":"b","labels":["House"]}],"relationships":[{"kind":"relationship","id":"r","source":"a","target":"b","type":"NEXT"}]})")}};
    quesail::QueryOutcome outcome;
    outcome.results << rows;
    pane.applyOutcome(outcome,{},nullptr);
    auto *view=pane.findChild<QGraphicsView*>("neo4jGraphView");
    QVERIFY(view && view->scene());
    QVERIFY(view->scene()->items().size()>=6);
    rows.columns={"number"};
    rows.columnTypes={"INTEGER"};
    rows.rows={{42}};
    outcome.results={rows};
    pane.applyOutcome(outcome,{},nullptr);
    QVERIFY(!pane.findChild<QGraphicsView*>("neo4jGraphView"));
}

void UiTest::informationalDiagnosticsUseDistinctHighContrastMarking() {
  SqlEditor editor;editor.resize(900,400);editor.setDiagnosticContext(quesail::DatabaseKind::MySQL);editor.setPlainText("INSTALL COMPONENT 'file://component_validate_password'");editor.show();
  QTRY_VERIFY_WITH_TIMEOUT(!editor.diagnostics().isEmpty(),4000);QVERIFY(!editor.diagnostics()[0].error);QVERIFY(!editor.diagnostics()[0].metadata);
  const auto hasVisibleNote = [&editor] {
    const auto selections = editor.extraSelections();
    return std::any_of(selections.begin(), selections.end(), [](const auto &mark) {
      return mark.format.underlineStyle() == QTextCharFormat::DotLine;
    });
  };
  QTRY_VERIFY_WITH_TIMEOUT(hasVisibleNote(), 4000);
  for (const auto &mark : editor.extraSelections()) {
    if (mark.format.underlineStyle() != QTextCharFormat::DotLine)
      continue;
    QCOMPARE(mark.format.underlineColor(), QColor("#a56309"));
    QCOMPARE(mark.format.background().color(), QColor("#fff4d6"));
  }
  const auto image = qEnvironmentVariable("QUESAIL_TEST_NOTE_SCREENSHOT");
  if (!image.isEmpty())
    QVERIFY(editor.grab().save(image));
}

void UiTest::estimatedPlanModesShowRealRequestAndFlatNumericRows() {
  quesail::QueryResult raw;raw.columns={"plan"};raw.rows={{QString(R"P([{"Plan":{"Node Type":"Nested Loop","Plan Rows":20,"Total Cost":42,"Plans":[{"Node Type":"Seq Scan","Relation Name":"a","Plan Rows":100,"Filter":"customer_id > 1"},{"Node Type":"Index Scan","Relation Name":"b","Plan Rows":2,"Index Name":"b_idx"}]}}])P")}};
  auto plan=quesail::decodeEstimatedPlan(quesail::DatabaseKind::PostgreSQL,raw);QVERIFY(plan.complete);
  plan.request.issued=plan.request.received=true;plan.request.connectionName="owned server";plan.request.database="owned";plan.request.serverVersion="PostgreSQL 15";plan.request.commands={"EXPLAIN (FORMAT JSON, ANALYZE FALSE) SELECT * FROM a"};
  EstimatedPlanView view;view.resize(1200,600);view.setPlan(plan);view.show();
  for (const auto* name : {"copyEstimatedPlan", "exportEstimatedPlan", "exportRawEstimatedPlan",
                            "planTreeMode", "planTableMode", "planRawMode", "planRequestMode",
                            "expandEstimatedPlan", "collapseEstimatedPlan", "estimatedPlanToggleDetails"}) {
    const auto* button = view.findChild<QToolButton*>(name);
    QVERIFY2(button && !button->icon().isNull(), name);
  }
  auto *source=view.findChild<QLabel*>("estimatedPlanSource");QVERIFY(source->text().contains("已收到响应"));QVERIFY(source->text().contains("owned server"));QCOMPARE(source->textFormat(),Qt::PlainText);
  view.findChild<QToolButton*>("planTableMode")->click();auto *table=view.findChild<QTableView*>("estimatedPlanTable");QVERIFY(table && table->isVisible());QCOMPARE(table->model()->rowCount(),3);const auto image=qEnvironmentVariable("QUESAIL_TEST_PLAN_SCREENSHOT");if(!image.isEmpty())QVERIFY(view.grab().save(image));
  QCOMPARE(table->model()->headerData(0,Qt::Horizontal).toString(),QString("算子"));
  QCOMPARE(table->model()->headerData(2,Qt::Horizontal).toString(),QString("估计行数"));
  auto *details=view.findChild<QPlainTextEdit*>("estimatedPlanDetails");auto *toggle=view.findChild<QToolButton*>("estimatedPlanToggleDetails");QVERIFY(details && details->isHidden());QVERIFY(toggle && !toggle->isChecked());
  toggle->click();QVERIFY(details->isVisible());toggle->click();QVERIFY(details->isHidden());
  table->sortByColumn(2,Qt::AscendingOrder);QCOMPARE(table->model()->index(0,1).data().toString(),QString("b"));
  auto *search=view.findChild<QLineEdit*>("estimatedPlanSearch");search->setText("CUSTOMER_ID");QCOMPARE(table->model()->rowCount(),1);table->setCurrentIndex(table->model()->index(0,3));QVERIFY(view.findChild<QPlainTextEdit*>("estimatedPlanDetails")->toPlainText().contains("customer_id"));
  view.findChild<QToolButton*>("planRawMode")->click();QVERIFY(view.findChild<QPlainTextEdit*>("estimatedPlanRaw")->isVisible());QVERIFY(view.findChild<QPlainTextEdit*>("estimatedPlanRaw")->toPlainText().contains("Node Type"));QVERIFY(!search->isEnabled());
  view.findChild<QToolButton*>("planRequestMode")->click();auto *request=view.findChild<QPlainTextEdit*>("estimatedPlanRequest");QVERIFY(request->isVisible());QVERIFY(request->toPlainText().contains("ANALYZE FALSE"));
  plan.request={};view.setPlan(plan);QVERIFY(source->text().contains("未附在线请求"));QVERIFY(!request->toPlainText().contains("实际交给驱动"));
  view.setPlan({});QCOMPARE(table->model()->rowCount(),0);QVERIFY(request->toPlainText().contains("没有在线计划"));
}

void UiTest::estimatedPlanSearchFindsConditionsPreservesAncestorsAndSortsNumbers(){
    quesail::QueryResult raw;raw.columns={"plan"};raw.rows={{QString(R"PLAN([{"Plan":{"Node Type":"Nested Loop","Plans":[{"Node Type":"Seq Scan","Relation Name":"a","Plan Rows":100,"Filter":"customer_id > 1"},{"Node Type":"Index Scan","Relation Name":"b","Plan Rows":2,"Index Name":"b_idx"}]}}])PLAN")}};
    auto plan=quesail::decodeEstimatedPlan(quesail::DatabaseKind::PostgreSQL,raw);QVERIFY(plan.complete);
    EstimatedPlanView view;view.setPlan(plan);view.show();auto *search=view.findChild<QLineEdit*>("estimatedPlanSearch");auto *tree=view.findChild<QTreeView*>("estimatedPlanTree");QVERIFY(search && tree);
    auto root=tree->model()->index(0,0);QCOMPARE(tree->model()->rowCount(root),2);
    search->setText("CUSTOMER_ID");root=tree->model()->index(0,0);QCOMPARE(tree->model()->rowCount(root),1);
    tree->setCurrentIndex(tree->model()->index(0,0,root));QVERIFY(view.findChild<QPlainTextEdit*>("estimatedPlanDetails")->toPlainText().contains("customer_id"));
    search->setText("absent_marker");QCOMPARE(tree->model()->rowCount(),0);search->clear();
    tree->sortByColumn(2,Qt::AscendingOrder);root=tree->model()->index(0,0);QCOMPARE(tree->model()->index(0,1,root).data().toString(),QString("b / b_idx"));
    search->setText("b_idx");view.setPlan({});QVERIFY(search->text().isEmpty());QCOMPARE(tree->model()->rowCount(),0);
}

void UiTest::explainButtonUsesPlanResultsWithoutExecutingSubmittedDelete() {
    QTemporaryDir directory;
    MainWindow window(withSqliteFixture(directory.path()));
    window.show();
    QSignalSpy done(&window, &MainWindow::queryFinished);
    auto *tabs = window.findChild<QTabWidget *>("queryTabs");
    auto *pane = qobject_cast<QueryPane *>(tabs->currentWidget());
    QVERIFY(pane);
    auto *request = pane->planView->findChild<QPlainTextEdit *>("estimatedPlanRequest");
    QVERIFY(request);
    const QString first = "SELECT '订单';\n";
    const QString second = "DELETE FROM orders\nWHERE id=1";
    pane->editor->setPlainText(first + second);
    auto cursor = pane->editor->textCursor();
    cursor.setPosition(first.size());
    pane->editor->setTextCursor(cursor);
    QTest::mouseClick(pane->explain, Qt::LeftButton);
    QTRY_COMPARE_WITH_TIMEOUT(done.count(), 1, 3000);
    QCOMPARE(pane->resultTabs->tabText(0), QString("执行计划"));
    QVERIFY(pane->model->rowCount() > 0);
    QVERIFY(request->toPlainText().contains(QRegularExpression("EXPLAIN QUERY PLAN\\s+DELETE")));
    QCOMPARE(pane->resultTabs->currentWidget(), static_cast<QWidget *>(pane->planView));
    QVERIFY(pane->planView->findChild<QTreeView *>("estimatedPlanTree")->model()->rowCount() > 0);

    pane->editor->setPlainText(second + ";\n" + first);
    cursor = pane->editor->textCursor();
    cursor.setPosition(second.size());
    cursor.setPosition(0, QTextCursor::KeepAnchor);
    pane->editor->setTextCursor(cursor);
    auto *explainAction = window.findChild<QAction *>("menuExplainSql");
    QVERIFY(explainAction);
    explainAction->trigger();
    QTRY_COMPARE_WITH_TIMEOUT(done.count(), 2, 3000);
    QVERIFY(request->toPlainText().contains("DELETE FROM orders\nWHERE id=1"));
    QVERIFY(!request->toPlainText().contains("订单"));

    pane->editor->setPlainText("SELECT count(*) FROM orders");
    QTest::mouseClick(pane->run, Qt::LeftButton);
    QTRY_COMPARE_WITH_TIMEOUT(done.count(), 3, 3000);
    QCOMPARE(pane->model->index(0, 0).data().toInt(), 100000);
}

void UiTest::queryTabsExecuteConcurrentlyRouteResultsAndStopOnlyTheirOwnWork(){
    QTemporaryDir directory;MainWindow window(withSqliteFixture(directory.path()));window.show();QSignalSpy finished(&window,&MainWindow::queryFinished);auto* tabs=window.findChild<QTabWidget*>("queryTabs");auto* first=tabs->currentWidget();first->findChild<SqlEditor*>("sqlEditor")->setPlainText("WITH RECURSIVE t(x) AS (VALUES(1) UNION ALL SELECT x+1 FROM t WHERE x<1000000000) SELECT sum(x) FROM t");QTest::mouseClick(first->findChild<QToolButton*>("runQuery"),Qt::LeftButton);QVERIFY(first->findChild<QToolButton*>("stopQuery")->isEnabled());QVERIFY(!first->findChild<QToolButton*>("runStatement")->isEnabled());
    QTest::mouseClick(window.findChild<QToolButton*>("newQuery"),Qt::LeftButton);auto* second=tabs->currentWidget();QVERIFY(first!=second);auto* run=second->findChild<QToolButton*>("runQuery");QVERIFY(run->isEnabled());second->findChild<SqlEditor*>("sqlEditor")->setPlainText("SELECT 47 AS owned_result");QTest::mouseClick(run,Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(finished.count(),1,3000);auto* grid=second->findChild<QTableView*>("resultTable");QCOMPARE(grid->model()->index(0,0).data().toInt(),47);QVERIFY(first->findChild<QToolButton*>("stopQuery")->isEnabled());
    tabs->setCurrentWidget(first);QTest::mouseClick(first->findChild<QToolButton*>("stopQuery"),Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(finished.count(),2,3000);QVERIFY(first->findChild<QueryMessages*>("queryMessages")->toPlainText().contains("停止"));QCOMPARE(grid->model()->index(0,0).data().toInt(),47);QVERIFY(second->findChild<QToolButton*>("runQuery")->isEnabled());
}

void UiTest::objectBrowserFiltersOpensDesignsAndRestoresWithoutConnecting(){
    QTemporaryDir directory;
    {
        MainWindow window(withSqliteFixture(directory.path()));window.show();auto* tree=window.findChild<QTreeWidget*>("connectionTree");auto* connection=tree->topLevelItem(0);connection->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(connection->childCount(),1,3000);
        auto* database=connection->child(0);database->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(database->childCount(),5,3000);auto* folder=database->child(0);
        QMetaObject::invokeMethod(tree,"itemDoubleClicked",Qt::DirectConnection,Q_ARG(QTreeWidgetItem*,folder),Q_ARG(int,0));
        auto* tabs=window.findChild<QTabWidget*>("queryTabs");auto* pane=dynamic_cast<ObjectsPane*>(tabs->currentWidget());QVERIFY(pane);auto* list=pane->findChild<QTableView*>("objectList");QTRY_COMPARE(list->model()->rowCount(),2);
        auto* filter=pane->findChild<QLineEdit*>("objectListFilter");filter->setText("orders");QCOMPARE(list->model()->rowCount(),1);list->setCurrentIndex(list->model()->index(0,2));QCOMPARE(pane->selectedNode().object,QString("orders"));
        QTest::mouseClick(pane->findChild<QToolButton*>("designBrowserObject"),Qt::LeftButton);auto* design=dynamic_cast<TablePane*>(tabs->currentWidget());QVERIFY(design);QTRY_VERIFY_WITH_TIMEOUT(design->isLoaded(),3000);
        tabs->setCurrentWidget(pane);QTest::mouseClick(pane->findChild<QToolButton*>("openBrowserObject"),Qt::LeftButton);auto* data=dynamic_cast<DataPane*>(tabs->currentWidget());QVERIFY(data);QTRY_VERIFY_WITH_TIMEOUT(data->isLoaded(),3000);
        tabs->setCurrentWidget(pane);bool generated=false;QTimer::singleShot(30,&window,[&]{auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;for(auto* action:menu->actions())if(action->menu() && action->text()=="生成 SQL"){for(auto* sql:action->menu()->actions())if(sql->text()=="SELECT"){sql->trigger();generated=true;break;}}menu->close();});
        pane->contextRequested(pane->selectedNode(),QPoint(100,100));QVERIFY(generated);QTRY_VERIFY_WITH_TIMEOUT(tabs->currentWidget()->findChild<SqlEditor*>("sqlEditor")!=nullptr,3000);auto* draft=tabs->currentWidget()->findChild<SqlEditor*>("sqlEditor");QVERIFY(draft->toPlainText().contains("orders"));auto* result=tabs->currentWidget()->findChild<QTableView*>("resultTable");if(result)QCOMPARE(result->model()->rowCount(),0);
        tabs->setCurrentWidget(pane);window.close();
    }
    MainWindow restored(withSqliteFixture(directory.path()));auto* tabs=restored.findChild<QTabWidget*>("queryTabs");auto* pane=dynamic_cast<ObjectsPane*>(tabs->currentWidget());QVERIFY(pane);QCOMPARE(pane->folder.kind,QString("tables"));QCOMPARE(pane->findChild<QTableView*>("objectList")->model()->rowCount(),0);QCOMPARE(restored.findChild<QTreeWidget*>("connectionTree")->topLevelItem(0)->childCount(),0);
}

void UiTest::objectBrowserConnectionSwitchClearsSelectionAndLoadsTarget() {
    using namespace quesail;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QVector<ConnectionProfile> fixtures;
    for (const auto& suffix : {QString("FIRST"), QString("SECOND")}) {
        ConnectionProfile profile;
        profile.id = "owned-" + suffix;
        profile.name = "Fixture " + suffix;
        profile.driver = DatabaseKind::SQLite;
        profile.database = directory.filePath(suffix + ".sqlite");
        QFile fixture(profile.database);
        QVERIFY(fixture.open(QIODevice::WriteOnly));
        fixture.close();
        const auto result = connectDatabase(profile)->execute("CREATE TABLE " + suffix + "_ITEM (id INTEGER)",
                                                                {}, cancellation());
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        fixtures << profile;
    }
    ProfileStore(localStorePath(directory.path())).save(fixtures);
    MainWindow window(withSqliteFixture(directory.path()));
    window.show();
    auto* tree = window.findChild<QTreeWidget*>("connectionTree");
    QTreeWidgetItem* first = nullptr;
    for (int i = 0; i < tree->topLevelItemCount(); ++i)
        if (tree->topLevelItem(i)->data(0, Qt::UserRole).toString() == fixtures.front().id)
            first = tree->topLevelItem(i);
    QVERIFY(first);
    first->setExpanded(true);
    QTRY_VERIFY(first->childCount() > 0);
    auto* database = first->child(0);
    database->setExpanded(true);
    QTRY_VERIFY(database->childCount() > 0);
    auto* tables = database->child(0);
    QVERIFY(QMetaObject::invokeMethod(tree, "itemDoubleClicked", Qt::DirectConnection,
                                      Q_ARG(QTreeWidgetItem*, tables), Q_ARG(int, 0)));
    auto* tabs = window.findChild<QTabWidget*>("queryTabs");
    auto* browser = qobject_cast<ObjectsPane*>(tabs->currentWidget());
    QVERIFY(browser);
    auto* list = browser->findChild<QTableView*>("objectList");
    QTRY_COMPARE(list->model()->rowCount(), 1);
    QCOMPARE(list->model()->index(0, 0).data().toString(), QString("FIRST_ITEM"));
    list->setCurrentIndex(list->model()->index(0, 0));
    QCOMPARE(browser->selectedNode().object, QString("FIRST_ITEM"));
    auto* connection = browser->findChild<QComboBox*>("objectConnection");
    QVERIFY(connection);
    const int target = connection->findData(fixtures.back().id);
    QVERIFY(target >= 0);
    connection->setCurrentIndex(target);
    QVERIFY(QMetaObject::invokeMethod(connection, "activated", Q_ARG(int, target)));
    QCOMPARE(browser->profileId, fixtures.back().id);
    QVERIFY(browser->selectedNode().object.isEmpty());
    QVERIFY(!browser->findChild<QToolButton*>("deleteBrowserObject")->isEnabled());
    QTRY_COMPARE(list->model()->rowCount(), 1);
    QCOMPARE(list->model()->index(0, 0).data().toString(), QString("SECOND_ITEM"));
    QCOMPARE(tabs->currentWidget(), browser);
    QCOMPARE(browser->sessionState()["profileId"].toString(), fixtures.back().id);
}

void UiTest::metadataControllerScopesSnapshotsAndClearsRemovedProfiles() {
    using namespace quesail;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto path = localStorePath(directory.path());
    QVector<ConnectionProfile> profiles;
    {
        MetadataStore store(path);
        for (const auto &name : {QString("first"), QString("second")}) {
            ConnectionProfile profile;
            profile.id = profile.name = name;
            profile.database = directory.filePath(name + ".sqlite");
            profiles << profile;

            MetadataSnapshot snapshot;
            snapshot.key = metadataKey(profile, profile.database, {});
            snapshot.profileId = profile.id;
            snapshot.identity = metadataIdentity(profile);
            snapshot.database = profile.database;
            snapshot.driver = profile.driver;
            snapshot.refreshedMs = QDateTime::currentMSecsSinceEpoch();
            store.replace(snapshot);
        }
    }

    QueryService service;
    QTabWidget tabs;
    MetadataController metadata(service, tabs, profiles, path, false);
    auto *pane = new QueryPane(profiles, WorkspaceTabKind::Query);
    tabs.addTab(pane, "Query");
    pane->database = "main";
    pane->profileId = profiles[0].id;
    metadata.updateContext(*pane);
    pane->profileId = profiles[1].id;
    metadata.updateContext(*pane);

    QTRY_VERIFY(metadata.snapshot(profiles[0], "main", {}));
    QTRY_VERIFY(metadata.snapshot(profiles[1], "main", {}));
    QCOMPARE(metadata.snapshot(profiles[1], "main", {})->database, profiles[1].database);

    metadata.removeProfile(profiles[0].id);
    QVERIFY(!metadata.snapshot(profiles[0], "main", {}));
    QVERIFY(metadata.snapshot(profiles[1], "main", {}));
    QCOMPARE(service.sessionCount(), 0);
}

void UiTest::sqlTransactionsRestoreMySqlCommitMode() {
    using namespace quesail;
    ConnectionProfile profile;
    profile.driver = DatabaseKind::MySQL;
    QueryPane pane({profile}, WorkspaceTabKind::Query);
    pane.setConnectionCapabilities(profile.driver, true);
    pane.autoCommit->setChecked(true);
    QueryOutcome outcome;
    outcome.sessionId = pane.sessionId;
    const auto apply = [&](TransactionState state, TransactionAction action = TransactionAction::None) {
        outcome.transactionState = state;
        outcome.transactionAction = action;
        pane.applyOutcome(outcome, {}, &profile);
    };
    apply(TransactionState::Active);
    QVERIFY(!pane.autoCommit->isChecked());
    apply(TransactionState::Active);
    apply(TransactionState::Idle);
    QVERIFY(pane.autoCommit->isChecked());
    apply(TransactionState::Active);
    QVERIFY(pane.sessionState().value("autoCommit").toBool());
    apply(TransactionState::Failed);
    QVERIFY(!pane.autoCommit->isChecked());
    apply(TransactionState::Idle, TransactionAction::Rollback);
    QVERIFY(pane.autoCommit->isChecked());
    apply(TransactionState::Active);
    pane.resetSession();
    QVERIFY(pane.autoCommit->isChecked());
    pane.autoCommit->setChecked(false);
    apply(TransactionState::Active);
    apply(TransactionState::Idle);
    QVERIFY(!pane.autoCommit->isChecked());
    pane.autoCommit->setChecked(true);
    pane.beginTransaction->click();
    apply(TransactionState::Active, TransactionAction::Begin);
    apply(TransactionState::Idle, TransactionAction::Commit);
    QVERIFY(!pane.autoCommit->isChecked());
}

void UiTest::queryTabsOwnTransactionsAndShowMultipleResults(){
    QTemporaryDir dir;MainWindow window(withSqliteFixture(dir.path()));window.show();auto* editor=window.findChild<SqlEditor*>();QVERIFY(editor);editor->setPlainText("SELECT 1 AS first; SELECT 2 AS second;");QSignalSpy done(&window,&MainWindow::queryFinished);window.runCurrent();QTRY_COMPARE_WITH_TIMEOUT(done.count(),1,3000);auto* results=window.findChild<QTabWidget*>("resultTabs");QCOMPARE(results->count(),9);QCOMPARE(results->tabText(1),QString("结果 2"));auto* secondPage=results->widget(1);QVERIFY(secondPage);QVERIFY(!secondPage->findChild<QTableView*>("resultTable"));results->setCurrentIndex(1);auto* second=secondPage->findChild<QTableView*>("resultTable");QVERIFY(second && second->model());QCOMPARE(second->model()->index(0,0).data(Qt::UserRole).toInt(),2);
    auto* begin=window.findChild<QToolButton*>("beginTransaction");auto* rollback=window.findChild<QToolButton*>("rollbackTransaction");QVERIFY(begin->isEnabled());begin->click();QTRY_COMPARE_WITH_TIMEOUT(done.count(),2,3000);QVERIFY(rollback->isEnabled());QCOMPARE(results->count(),9);QVERIFY(!begin->isEnabled());rollback->click();QTRY_COMPARE_WITH_TIMEOUT(done.count(),3,3000);QVERIFY(!rollback->isEnabled());QCOMPARE(results->count(),9);QVERIFY(begin->isEnabled());
    auto* current=window.findChild<QToolButton*>("runStatement");editor->setPlainText("SELECT 3; SELECT 4;");auto cursor=editor->textCursor();cursor.setPosition(14);editor->setTextCursor(cursor);current->click();QTRY_COMPARE_WITH_TIMEOUT(done.count(),4,3000);auto* first=window.findChild<QTableView*>("resultTable");QCOMPARE(first->model()->index(0,0).data(Qt::UserRole).toInt(),4);
}

void UiTest::objectListSourceEditorKeepsWorkspaceTabsInteractive() {
    using namespace quesail;
    QTemporaryDir directory;
    MainWindow window(withSqliteFixture(directory.path()));
    window.show();
    window.activateWindow();
    ConnectionProfile profile;
    profile.database=QDir(directory.path()).filePath("sqlite-fixture.db");
    auto db=connectDatabase(profile);
    const auto token=cancellation();
    const auto created=db->execute("CREATE VIEW owned_editor_view AS SELECT 1 AS id",{},token);
    QVERIFY2(created.error.isEmpty(),qPrintable(created.error));
    auto* tree=window.findChild<QTreeWidget*>("connectionTree");
    auto* tabs=window.findChild<QTabWidget*>("queryTabs");
    auto* service=window.findChild<quesail::QueryService*>();
    auto* root=tree->topLevelItem(0);
    root->setExpanded(true);
    QTRY_VERIFY(root->childCount()>0);
    auto* database=root->child(0);
    database->setExpanded(true);
    QTRY_VERIFY(database->childCount()>0);
    QTreeWidgetItem* views=nullptr;
    for(int i=0;i<database->childCount();++i) {
        auto* item=database->child(i);
        if(item->data(0,Qt::UserRole+2).value<CatalogNode>().kind=="views")views=item;
    }
    QVERIFY(views);
    views->setExpanded(true);
    QTRY_VERIFY(views->childCount()>0 && !service->busy());
    tree->setCurrentItem(views);
    window.findChild<QToolButton*>("browse_views")->click();
    auto* browser=tabs->currentWidget();
    auto* list=browser->findChild<QTableView*>("objectList");
    QVERIFY(list);
    QModelIndex view;
    for(int i=0;i<list->model()->rowCount();++i) {
        auto index=list->model()->index(i,0);
        if(index.data().toString()=="owned_editor_view")view=index;
    }
    QVERIFY(view.isValid());
    const auto point=list->visualRect(view).center();
    QTest::mouseClick(list->viewport(),Qt::LeftButton,Qt::NoModifier,point);
    QTRY_VERIFY(browser->findChild<QToolButton*>("openBrowserObject")->isEnabled() && !service->busy());
    QSignalSpy doubleClicked(list,&QTableView::doubleClicked);
    QTest::mouseDClick(list->viewport(),Qt::LeftButton,Qt::NoModifier,point);
    QCOMPARE(doubleClicked.count(),1);
    QCOMPARE(tabs->currentWidget(),browser);
    QTest::mouseRelease(list->viewport(),Qt::LeftButton,Qt::NoModifier,point);
    QTRY_VERIFY(dynamic_cast<DataPane*>(tabs->currentWidget()) && !service->busy());

    const auto clickTab=[&](QWidget* target) {
        auto* tabBar=tabs->tabBar();
        const auto rect=tabBar->tabRect(tabs->indexOf(target));
        QTest::mouseClick(window.windowHandle(),Qt::LeftButton,Qt::NoModifier,
                          tabBar->mapTo(&window,QPoint(rect.left()+15,rect.center().y())));
    };
    clickTab(browser);
    QCOMPARE(tabs->currentWidget(),browser);
    auto* design=browser->findChild<QToolButton*>("designBrowserObject");
    QVERIFY(design->isEnabled());
    QTest::mouseClick(design,Qt::LeftButton);
    QTRY_VERIFY(dynamic_cast<SourcePane*>(tabs->currentWidget()));
    QPointer<SourcePane> pane=static_cast<SourcePane*>(tabs->currentWidget());
    QTRY_VERIFY(pane && pane->loaded && !service->busy());
    clickTab(browser);
    QCOMPARE(tabs->currentWidget(),browser);
    clickTab(pane);
    QCOMPARE(tabs->currentWidget(),pane.data());

    const auto dropped=db->execute("DROP VIEW owned_editor_view",{},token);
    QVERIFY2(dropped.error.isEmpty(),qPrintable(dropped.error));
    QSignalSpy finished(service,&quesail::QueryService::sourceDesignCompleted);
    pane->reload->click();
    QVERIFY(pane->loading);
    QTRY_COMPARE(finished.count(),1);
    QVERIFY(!QApplication::activeModalWidget());
    const auto* popUp=window.findChild<QDialog*>("databaseErrorDialog");
    QVERIFY(!popUp || !popUp->isVisible());
    QVERIFY(!pane->message->text().isEmpty());
    QVERIFY(pane->reload->isEnabled());

    pane->reload->click();
    QVERIFY(pane->loading);
    emit tabs->tabCloseRequested(tabs->indexOf(pane));
    QTRY_VERIFY(pane.isNull());
    QTRY_VERIFY(!service->busy());
    clickTab(browser);
    QCOMPARE(tabs->currentWidget(),browser);
}

void UiTest::existingQuotedViewNamesRemainExact() {
    quesail::ConnectionProfile p;p.driver=quesail::DatabaseKind::SQLite;
    quesail::CatalogNode n;n.kind="view";n.schema="main";n.object=n.name=" view name ";
    SourcePane pane(p,n,true);quesail::SourceDefinition d;d.node=n;d.exists=true;
    d.sql="CREATE VIEW \" view name \" AS SELECT 1 AS id";pane.acceptDefinition(d);
    QCOMPARE(pane.desiredNode().object,n.object);
    SourcePane restored(p,n,true);restored.restoreState(pane.sessionState());
    QCOMPARE(restored.desiredNode().object,n.object);
}

void UiTest::viewEditorsAndBrowserRespectCapabilities() {
    using namespace quesail;
    for(auto kind:{DatabaseKind::SQLite,DatabaseKind::MySQL,DatabaseKind::PostgreSQL,
                   DatabaseKind::H2,DatabaseKind::Db2,DatabaseKind::Dameng,
                   DatabaseKind::DuckDb,DatabaseKind::OpenGauss,DatabaseKind::Kingbase,
                   DatabaseKind::GreatSql,DatabaseKind::PolarDbXStandard,DatabaseKind::Cloudberry,
                   DatabaseKind::IvorySql,DatabaseKind::MogDb,DatabaseKind::ClickHouse,
                   DatabaseKind::Doris,DatabaseKind::StarRocks,DatabaseKind::SelectDb,
                   DatabaseKind::Trino,DatabaseKind::PrestoSql,DatabaseKind::Databend}) {
        ConnectionProfile p;p.id="owned-view-controls";p.driver=kind;p.database="owned";
        CatalogNode n;n.kind="view";n.schema="app";n.name=n.object="owned_view";
        SourcePane pane(p,n,false);QVERIFY(pane.save->isEnabled());QVERIFY(!pane.query->isEnabled());
        pane.name->setText("changed_view");QVERIFY(pane.editor->toPlainText().contains("changed_view"));
        auto d=pane.baseline;d.node=pane.desiredNode();d.exists=true;d.sql=pane.editor->toPlainText();
        pane.acceptDefinition(d);QVERIFY(pane.query->isEnabled());QVERIFY(pane.run->isEnabled());
        pane.editor->appendPlainText("-- unsaved draft");QVERIFY(!pane.run->isEnabled());QVERIFY(pane.query->isEnabled());
        SourcePane restored(p,n,true);restored.restoreState(pane.sessionState());
        QCOMPARE(restored.editor->toPlainText(),pane.editor->toPlainText());QVERIFY(restored.dirty());
        restored.setBusy(true);QVERIFY(!restored.query->isEnabled());restored.setBusy(false);
        CatalogNode folder=n;folder.kind="views";folder.object.clear();folder.name="视图";
        ObjectsPane browser;browser.setContext(p,folder);browser.setNodes({d.node},true);
        auto* list=browser.findChild<QTableView*>("objectList");list->setCurrentIndex(list->model()->index(0,0));
        QVERIFY(browser.findChild<QToolButton*>("newBrowserObject")->isEnabled());
        QVERIFY(browser.findChild<QToolButton*>("designBrowserObject")->isEnabled());
        QVERIFY(browser.findChild<QToolButton*>("deleteBrowserObject")->isEnabled());
        p.readOnly=true;browser.setContext(p,folder);browser.setNodes({d.node},true);
        list->setCurrentIndex(list->model()->index(0,0));
        QVERIFY(!browser.findChild<QToolButton*>("newBrowserObject")->isEnabled());
        QVERIFY(browser.findChild<QToolButton*>("designBrowserObject")->isEnabled());
        QVERIFY(!browser.findChild<QToolButton*>("deleteBrowserObject")->isEnabled());
    }
}

void UiTest::viewNavigationCreatesSavesQueriesAndRefreshes() {
    using namespace quesail;QTemporaryDir own;MainWindow window(withSqliteFixture(own.path()));window.resize(1200,800);window.show();
    auto* tree=window.findChild<QTreeWidget*>("connectionTree");auto* root=tree->topLevelItem(0);
    root->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(root->childCount(),1,3000);
    auto* database=root->child(0);database->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(database->childCount(),5,3000);
    QTreeWidgetItem* views=nullptr;
    for(int i=0;i<database->childCount();++i)
        if(database->child(i)->data(0,Qt::UserRole+2).value<CatalogNode>().kind=="views")views=database->child(i);
    QVERIFY(views);tree->setCurrentItem(views);bool invoked=false;
    QTimer::singleShot(30,&window,[&]{
        auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;
        for(auto* action:menu->actions())if(action->text()=="新建视图"){action->trigger();invoked=true;break;}
        menu->close();
    });
    QMetaObject::invokeMethod(tree,"customContextMenuRequested",Qt::DirectConnection,Q_ARG(QPoint,tree->visualItemRect(views).center()));
    QVERIFY(invoked);auto* pane=window.findChild<SourcePane*>("sourceDesigner");QVERIFY(pane);
    pane->name->setText("queried_view_owned");pane->save->click();
    QTRY_VERIFY_WITH_TIMEOUT(pane->baseline.exists,5000);QVERIFY(!pane->dirty());
    QTRY_COMPARE_WITH_TIMEOUT(views->childCount(),1,5000);
    if(!qEnvironmentVariableIsEmpty("QUESAIL_VIEW_UI_SCREENSHOT"))QVERIFY(window.grab().save(qEnvironmentVariable("QUESAIL_VIEW_UI_SCREENSHOT")));
    QTRY_VERIFY_WITH_TIMEOUT(pane->query->isEnabled(),5000);pane->query->click();
    auto* tabs=window.findChild<QTabWidget*>("queryTabs");auto* query=qobject_cast<QueryPane*>(tabs->currentWidget());
    QVERIFY(query);QVERIFY(query->editor->toPlainText().contains("\"main\".\"queried_view_owned\""));
    QSignalSpy done(&window,&MainWindow::queryFinished);query->run->click();
    QTRY_VERIFY_WITH_TIMEOUT(done.count()>0,5000);
    auto* grid=query->findChild<QTableView*>("resultTable");QVERIFY(grid);
    QCOMPARE(grid->model()->index(0,0).data().toInt(),1);
    tabs->setCurrentWidget(pane);QTRY_VERIFY(pane->run->isEnabled());pane->run->click();
    auto* data=qobject_cast<DataPane*>(tabs->currentWidget());QVERIFY(data);QTRY_VERIFY(data->isLoaded());
    QCOMPARE(data->cachedRows().rows[0][0].toInt(),1);
    QSignalSpy filtered(data,&DataPane::operationFinished);
    data->openSavedView({{"filterColumn",0},{"filter",int(DataFilter::Equal)},{"value",1},{"sortColumn",0}});
    QTRY_COMPARE(filtered.count(),1);QCOMPARE(data->cachedRows().rows.size(),1);
    tabs->setCurrentWidget(pane);auto sql=pane->editor->toPlainText();sql.replace("SELECT 1 AS id","SELECT 8 AS id");
    pane->editor->setPlainText(sql);QTRY_VERIFY(pane->save->isEnabled());pane->save->click();
    QTRY_VERIFY_WITH_TIMEOUT(!pane->dirty(),5000);QTRY_VERIFY_WITH_TIMEOUT(pane->query->isEnabled(),5000);
    QVERIFY(!data->isLoaded());data->requestRefresh();QTRY_VERIFY(data->isLoaded());
    QCOMPARE(data->cachedRows().rows.size(),1);QCOMPARE(data->cachedRows().rows[0][0].toInt(),8);
    QCOMPARE(data->findChild<QComboBox*>("dataFilterColumn")->currentData().toInt(),-1);
    QCOMPARE(data->findChild<QComboBox*>("dataSortColumn")->currentData().toInt(),-1);
    ConnectionProfile p;p.database=QDir(own.path()).filePath("sqlite-fixture.db");auto db=connectDatabase(p);
    QCOMPARE(db->execute("SELECT id FROM queried_view_owned",{},cancellation()).rows[0][0].toInt(),8);
    // A refresh requested during a different catalog read must remain queued.
    auto* service=window.findChild<QueryService*>();QVERIFY(service);
    QTRY_VERIFY(!service->busy());
    QVERIFY(db->execute("CREATE VIEW extra_view_owned AS SELECT 9 AS id",{},cancellation()).error.isEmpty());
    p.id=pane->profileId;const auto folder=views->data(0,Qt::UserRole+2).value<CatalogNode>();
    QVERIFY(service->catalog(p,folder,"unrelated-view-catalog-owned",true));QVERIFY(service->catalogBusy());
    auto* navigation=window.findChild<NavigationPane*>();QVERIFY(navigation);
    navigation->refreshFolder(pane->profileId,pane->baseline.node,"views");
    QTRY_COMPARE_WITH_TIMEOUT(views->childCount(),2,5000);
}

void UiTest::viewDefinitionEditorSavesAndRestoresItsDraft(){
    using namespace quesail;QTemporaryDir own;{MainWindow window(withSqliteFixture(own.path()));window.show();auto* tree=window.findChild<QTreeWidget*>("connectionTree");auto* root=tree->topLevelItem(0);root->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(root->childCount(),1,3000);auto* database=root->child(0);database->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(database->childCount(),5,3000);QTreeWidgetItem* views=nullptr;for(int i=0;i<database->childCount();++i)if(database->child(i)->data(0,Qt::UserRole+2).value<CatalogNode>().kind=="views")views=database->child(i);QVERIFY(views);tree->setCurrentItem(views);bool invoked=false;QTimer::singleShot(40,&window,[&]{auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;for(auto* action:menu->actions())if(action->text()=="新建视图"){action->trigger();invoked=true;break;}menu->close();});QMetaObject::invokeMethod(tree,"customContextMenuRequested",Qt::DirectConnection,Q_ARG(QPoint,tree->visualItemRect(views).center()));QVERIFY(invoked);auto* pane=window.findChild<SourcePane*>("sourceDesigner");QVERIFY(pane);pane->name->setText("view_ui_owned");QVERIFY(pane->editor->toPlainText().contains("view_ui_owned"));QSignalSpy done(&window,&MainWindow::queryFinished);pane->save->click();QTRY_VERIFY_WITH_TIMEOUT(pane->baseline.exists,3000);QVERIFY(pane->loaded);auto definition=pane->editor->toPlainText();definition.replace("SELECT 1 AS id","SELECT 3 AS id");pane->editor->setPlainText(definition);QVERIFY(pane->dirty());QTest::qWait(50);QTRY_VERIFY(pane->reload->isEnabled());window.close();QVERIFY(!window.isVisible());}
    MainWindow restored(withSqliteFixture(own.path()));auto* pane=restored.findChild<SourcePane*>("sourceDesigner");QVERIFY(pane);QVERIFY(pane->dirty());QVERIFY(pane->editor->toPlainText().contains("SELECT 3 AS id"));ConnectionProfile p;p.database=QDir(own.path()).filePath("sqlite-fixture.db");auto db=connectDatabase(p);QCOMPARE(db->execute("SELECT id FROM view_ui_owned",{},cancellation()).rows[0][0].toInt(),1);
}

void UiTest::runRealQueryAndOpenTable() {
    QTemporaryDir directory; MainWindow window(withSqliteFixture(directory.path())); window.show();
    auto *initialEditor = window.findChild<SqlEditor*>("sqlEditor");
    QVERIFY(initialEditor);
    initialEditor->setPlainText("SELECT * FROM orders ORDER BY id LIMIT 100;");
    auto* run = window.findChild<QToolButton*>("runQuery"); QVERIFY(run);
    QSignalSpy finished(&window, &MainWindow::queryFinished);
    QTest::mouseClick(run, Qt::LeftButton);
    QVERIFY(!run->isEnabled()); QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 5000);
    auto* table = window.findChild<QTableView*>("resultTable"); QVERIFY(table);
    QCOMPARE(table->model()->rowCount(), 100); QCOMPARE(table->model()->columnCount(), 6); QVERIFY(run->isEnabled());
    auto* tree = window.findChild<QTreeWidget*>("connectionTree"); QVERIFY(tree); QCOMPARE(tree->topLevelItemCount(), 1);
    auto* root=tree->topLevelItem(0); QCOMPARE(root->childCount(),0);
    root->setExpanded(true); QTRY_COMPARE_WITH_TIMEOUT(root->childCount(),1,3000);
    auto* database=root->child(0); QCOMPARE(database->text(0),QString("main"));
    database->setExpanded(true); QTRY_COMPARE_WITH_TIMEOUT(database->childCount(),5,3000);
    auto* tables=database->child(0); tables->setExpanded(true); QTRY_COMPARE_WITH_TIMEOUT(tables->childCount(),2,3000);
    auto* orders=tables->child(1); QCOMPARE(orders->text(0),QString("orders"));
    orders->setExpanded(true); QTRY_COMPARE_WITH_TIMEOUT(orders->childCount(),5,3000);
    auto* columns=orders->child(0); columns->setExpanded(true); QTRY_VERIFY_WITH_TIMEOUT(columns->childCount()>0,3000);
    QCOMPARE(columns->child(0)->text(0), QString("id")); QVERIFY(columns->child(0)->data(0, Qt::AccessibleDescriptionRole).toString().contains("INTEGER"));
    QVERIFY(columns->childCount() > 1);
    // Column artwork is drawn in the branch gutter, with no item decoration.
    QVERIFY(columns->child(0)->icon(0).isNull());
    QVERIFY(columns->child(1)->icon(0).isNull());
    const auto primary = columns->child(0)->data(0, Qt::UserRole+2).value<quesail::CatalogNode>();
    const auto regular = columns->child(1)->data(0, Qt::UserRole+2).value<quesail::CatalogNode>();
    QVERIFY(primary.tableProperties.value("primaryKeyColumn").toBool());
    QVERIFY(!regular.tableProperties.value("primaryKeyColumn").toBool());
    if(!qEnvironmentVariableIsEmpty("QUESAIL_UI_SCREENSHOT")) QVERIFY(window.grab().save(qEnvironmentVariable("QUESAIL_UI_SCREENSHOT")));
    auto* tabs = window.findChild<QTabWidget*>("queryTabs"); QVERIFY(tabs);
    QTest::mouseClick(window.findChild<QToolButton*>("newQuery"), Qt::LeftButton); QCOMPARE(tabs->count(), 2);
    run=tabs->currentWidget()->findChild<QToolButton*>("runQuery");
    auto* editor = tabs->currentWidget()->findChild<SqlEditor*>(); QVERIFY(editor); editor->setPlainText("SELECT NULL AS n, 'hello' AS greeting");
    QTest::mouseClick(run, Qt::LeftButton); QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 2, 3000);
    auto* second = tabs->currentWidget()->findChild<QTableView*>("resultTable"); QVERIFY(second); QCOMPARE(second->model()->index(0, 0).data().toString(), QString("NULL"));
    QCOMPARE(second->model()->index(0, 1).data().toString(), QString("hello"));
    editor->setPlainText("select 1 from orders where id = 1");
    QTest::mouseClick(tabs->currentWidget()->findChild<QToolButton*>("formatQuery"), Qt::LeftButton); QTRY_VERIFY(editor->toPlainText().contains('\n'));
    editor->setPlainText("SELECT * FROM not_a_table"); QTest::mouseClick(run, Qt::LeftButton);
    QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 3, 3000);
    auto* messages = tabs->currentWidget()->findChild<QueryMessages*>("queryMessages"); QVERIFY(messages->toPlainText().contains("执行失败"));
    auto* error=window.findChild<QDialog*>("databaseErrorDialog");QVERIFY(error);QVERIFY(error->isVisible());QVERIFY(error->findChild<QPlainTextEdit*>("databaseErrorDetails")->toPlainText().contains("not_a_table"));
    auto* copy=error->findChild<QPushButton*>("copyDatabaseError");QVERIFY(copy);copy->click();
    QTRY_VERIFY(QApplication::clipboard()->text().contains("not_a_table"));
}

void UiTest::groupsCanBeCreatedRenamedAndMoved() {
    QTemporaryDir directory; MainWindow window(withSqliteFixture(directory.path())); window.show();
    auto* create=window.findChild<QAction*>("menuNewGroup"); QVERIFY(create);
    QTimer::singleShot(30,&window,[] {
        if (auto* dialog=qobject_cast<QInputDialog*>(QApplication::activeModalWidget())) { dialog->setTextValue("Development"); dialog->accept(); }
    });
    create->trigger();
    quesail::ProfileStore store(directory.filePath("quesail.sqlite"));
    auto saved=store.loadWorkspace(); QCOMPARE(saved.groups.size(),1); QCOMPARE(saved.groups[0].name,QString("Development"));
    auto* tree=window.findChild<QTreeWidget*>("connectionTree"); QCOMPARE(tree->topLevelItemCount(),2);
    auto* profile=tree->topLevelItem(1); tree->setCurrentItem(profile);
    bool moved=false;
    QTimer::singleShot(30,&window,[&] {
        auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget()); if(!menu) return;
        for(auto* action:menu->findChildren<QMenu*>()) if(action->title()=="移动到分组") {
            for(auto* target:action->actions()) if(target->text()=="Development") { target->trigger(); moved=true; break; }
            break;
        }
        menu->close();
    });
    QMetaObject::invokeMethod(tree,"customContextMenuRequested",Qt::DirectConnection,Q_ARG(QPoint,tree->visualItemRect(profile).center()));
    QVERIFY(moved); saved=store.loadWorkspace(); QCOMPARE(saved.connections[0].groupId,saved.groups[0].id);
    QCOMPARE(tree->topLevelItemCount(),1); auto* group=tree->topLevelItem(0); QCOMPARE(group->childCount(),1); tree->setCurrentItem(group);
    bool renamed=false;
    QTimer::singleShot(30,&window,[&] {
        auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget()); if(!menu) return;
        for(auto* action:menu->actions()) if(action->text()=="重命名分组") {
            QTimer::singleShot(30,&window,[&] {
                if(auto* dialog=qobject_cast<QInputDialog*>(QApplication::activeModalWidget())) {dialog->setTextValue("Production");dialog->accept();renamed=true;}
            }); action->trigger();break;
        }
        menu->close();
    });
    QMetaObject::invokeMethod(tree,"customContextMenuRequested",Qt::DirectConnection,Q_ARG(QPoint,tree->visualItemRect(group).center()));
    QTRY_VERIFY(renamed); QCOMPARE(store.loadWorkspace().groups[0].name,QString("Production"));
    MainWindow restored(withSqliteFixture(directory.path())); auto* restoredTree=restored.findChild<QTreeWidget*>("connectionTree");
    QCOMPARE(restoredTree->topLevelItemCount(),1); QCOMPARE(restoredTree->topLevelItem(0)->text(0),QString("Production")); QCOMPARE(restoredTree->topLevelItem(0)->childCount(),1);

    bool deleted = false;
    QTimer::singleShot(30, &window, [&] {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        if (!menu) return;
        for (auto *action : menu->actions()) {
            if (action->text() != "删除分组（保留连接）") continue;
            action->trigger();
            deleted = true;
            break;
        }
        menu->close();
    });
    group = tree->topLevelItem(0);
    QMetaObject::invokeMethod(tree, "customContextMenuRequested", Qt::DirectConnection,
                              Q_ARG(QPoint, tree->visualItemRect(group).center()));
    QVERIFY(deleted);
    saved = store.loadWorkspace();
    QVERIFY(saved.groups.isEmpty());
    QCOMPARE(saved.connections.size(), 1);
    QVERIFY(saved.connections[0].groupId.isEmpty());
    QCOMPARE(tree->topLevelItemCount(), 1);
    QCOMPARE(tree->topLevelItem(0)->text(0), saved.connections[0].name);
}

void UiTest::navigationDragSortsGroupsAndMovesConnections() {
    using namespace quesail;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    ProfileStore store(localStorePath(directory.path()));
    WorkspaceProfiles workspace;
    workspace.groups = {{"g1", "Group 1"}, {"g2", "Group 2"}};
    auto add = [&](const QString &id, const QString &group) {
        ConnectionProfile profile;
        profile.id = profile.name = id;
        profile.groupId = group;
        profile.database = directory.filePath(id + ".sqlite");
        workspace.connections.push_back(profile);
    };
    add("a", "g1");
    add("x", {});
    add("other", "g2");
    add("b", "g1");
    add("y", {});
    store.saveWorkspace(workspace);

    const auto profileOrder = [](const WorkspaceProfiles &state, const QString &group) {
        QStringList ids;
        for (const auto &profile : state.connections)
            if (profile.groupId == group)
                ids << profile.id;
        return ids;
    };

    {
        MainWindow window(withSqliteFixture(directory.path()));
        window.show();
        auto *tree = window.findChild<QTreeWidget *>("connectionTree");
        QVERIFY(tree);
        QCOMPARE(tree->topLevelItemCount(), 5);
        auto *group1 = tree->topLevelItem(0);
        auto *group2 = tree->topLevelItem(1);
        auto *demo = tree->topLevelItem(2);
        auto *x = tree->topLevelItem(3);
        auto *y = tree->topLevelItem(4);
        auto *a = group1->child(0);
        auto *b = group1->child(1);
        QVERIFY(a && b);
        const auto drag = [&](QTreeWidgetItem *source, QTreeWidgetItem *target, bool after) {
            tree->setCurrentItem(source);
            auto *view = static_cast<quesail::ui::ObjectTree *>(tree);
            std::unique_ptr<QMimeData> data(tree->model()->mimeData({view->indexFromItem(source)}));
            if (!data)
                return false;
            QPoint point(100, tree->viewport()->height() - 30);
            if (target) {
                const auto rect = tree->visualItemRect(target);
                point = {rect.center().x(), after ? rect.bottom() - 1 : rect.top() + 1};
            }
            QDragEnterEvent enter(point, Qt::MoveAction, data.get(), Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(tree->viewport(), &enter);
            if (!enter.isAccepted())
                return false;
            QDragMoveEvent move(point, Qt::MoveAction, data.get(), Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(tree->viewport(), &move);
            QDropEvent drop(QPointF(point), Qt::MoveAction, data.get(), Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(tree->viewport(), &drop);
            return move.isAccepted() && drop.isAccepted();
        };

        QVERIFY(!drag(group2, x, true));
        QVERIFY(drag(group1, group2, true));
        QCOMPARE(tree->topLevelItem(0), group2);
        QCOMPARE(tree->topLevelItem(1), group1);
        QVERIFY(group1->isExpanded());
        QVERIFY(drag(b, a, false));
        QCOMPARE(group1->child(0), b);

        demo->setExpanded(true);
        QTRY_VERIFY(demo->childCount() > 0);
        auto *database = demo->child(0);
        auto *view = static_cast<quesail::ui::ObjectTree *>(tree);
        const QPersistentModelIndex databaseIndex(view->indexFromItem(database));
        QVERIFY(!drag(database, x, false));
        QVERIFY(drag(y, demo, false));
        QCOMPARE(tree->topLevelItem(0), group2);
        QCOMPARE(tree->topLevelItem(1), group1);
        QCOMPARE(tree->topLevelItem(2), y);
        QCOMPARE(tree->topLevelItem(3), demo);
        QVERIFY(demo->isExpanded());
        QCOMPARE(view->itemFromIndex(databaseIndex), database);
        QCOMPARE(tree->currentItem(), y);

        auto *other = group2->child(0);
        QVERIFY(drag(b, other, false));
        QCOMPARE(group1->childCount(), 1);
        QCOMPARE(group2->child(0), b);
        QCOMPARE(group2->child(1), other);

        group2->setExpanded(false);
        QVERIFY(drag(demo, group2, false));
        QVERIFY(group2->isExpanded());
        QVERIFY(demo->isExpanded());
        QCOMPARE(demo->child(0), database);
        QCOMPARE(group2->child(2), demo);

        QVERIFY(drag(b, y, false));
        QCOMPARE(tree->topLevelItem(2), b);
        QVERIFY(drag(demo, nullptr, true));
        QCOMPARE(tree->topLevelItem(5), demo);
        QVERIFY(demo->isExpanded());
        QCOMPARE(demo->child(0), database);
    }

    const auto saved = store.loadWorkspace();
    QCOMPARE(saved.groups[0].id, QString("g2"));
    QCOMPARE(saved.groups[1].id, QString("g1"));
    QCOMPARE(profileOrder(saved, {}), (QStringList{"b", "y", "x", "sqlite-fixture"}));
    QCOMPARE(profileOrder(saved, "g1"), (QStringList{"a"}));
    QCOMPARE(profileOrder(saved, "g2"), (QStringList{"other"}));

    MainWindow restored(withSqliteFixture(directory.path()));
    auto *tree = restored.findChild<QTreeWidget *>("connectionTree");
    QCOMPARE(tree->topLevelItem(0)->text(0), QString("Group 2"));
    QCOMPARE(tree->topLevelItem(1)->child(0)->text(0), QString("a"));
    QCOMPARE(tree->topLevelItem(2)->text(0), QString("b"));
}

void UiTest::tableMenusRenameKeepDataContextAndRequireTypedDropConfirmation() {
    QTemporaryDir directory;quesail::ConnectionProfile p;p.database=quesail::test::sqliteFixture(directory.path());auto db=quesail::connectDatabase(p);db->execute("CREATE TABLE ui_actions(id INTEGER PRIMARY KEY,label TEXT)",{},quesail::cancellation());db->execute("INSERT INTO ui_actions VALUES(1,'owned')",{},quesail::cancellation());
    MainWindow window(withSqliteFixture(directory.path()));window.show();auto* tree=window.findChild<QTreeWidget*>("connectionTree");auto* root=tree->topLevelItem(0);root->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(root->childCount(),1,3000);auto* database=root->child(0);database->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(database->childCount(),5,3000);auto* folder=database->child(0);folder->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(folder->childCount(),3,3000);auto* object=folder->child(2);QCOMPARE(object->text(0),QString("ui_actions"));tree->scrollToItem(object);QSignalSpy loaded(&window,&MainWindow::queryFinished);tree->itemDoubleClicked(object,0);QTRY_COMPARE_WITH_TIMEOUT(loaded.count(),1,3000);auto* tabs=window.findChild<QTabWidget*>("queryTabs");auto* data=dynamic_cast<DataPane*>(tabs->currentWidget());QVERIFY(data);QVERIFY(data->isLoaded());
    bool renamed=false;
    QTimer::singleShot(20,&window,[&]{auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;for(auto* a:menu->actions())if(a->text()=="重命名"){QTimer::singleShot(20,&window,[&]{auto* dialog=window.findChild<TableTaskDialog*>("tableTaskDialog");if(!dialog)return;dialog->findChild<QLineEdit*>("taskTargetName")->setText("ui_renamed");dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok)->click();renamed=true;});a->trigger();break;}menu->close();});
    QTest::mouseClick(tree->viewport(),Qt::RightButton,Qt::NoModifier,tree->visualItemRect(object).center());QTRY_VERIFY(renamed);QCOMPARE(data->tabTitle(), QString("ui_renamed · 数据"));QCOMPARE(tabs->tabText(tabs->indexOf(data)), data->tabTitle());QVERIFY(!data->isLoaded());QTRY_COMPARE_WITH_TIMEOUT(folder->child(2)->text(0),QString("ui_renamed"),3000);auto *refresh = data->findChild<QToolButton *>("refreshData");QVERIFY(refresh);QTRY_VERIFY_WITH_TIMEOUT(refresh->isEnabled(),3000);QTest::mouseClick(refresh,Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(loaded.count(),2,3000);QVERIFY(data->isLoaded());QCOMPARE(data->cachedRows().rows.size(),1);
    // Refreshing tables must keep the database expanded and never expose open/close namespace toggles.
    QVERIFY(database->isExpanded());bool checkedDbMenu=false,hasOpenOrClose=false;QTimer::singleShot(20,&window,[&]{auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;for(auto* a:menu->actions())if(a->text()=="打开数据库"||a->text()=="关闭数据库")hasOpenOrClose=true;checkedDbMenu=true;menu->close();});QTest::mouseClick(tree->viewport(),Qt::RightButton,Qt::NoModifier,tree->visualItemRect(database).center());QTRY_VERIFY(checkedDbMenu);QVERIFY(!hasOpenOrClose);
    object=folder->child(2);QCOMPARE(object->text(0),QString("ui_renamed"));tree->scrollToItem(object);bool confirmed=false;
    QTimer::singleShot(20,&window,[&]{auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;for(auto* a:menu->actions())if(a->text()=="删除表"){QTimer::singleShot(20,&window,[&]{auto* dialog=window.findChild<TableTaskDialog*>("tableTaskDialog");if(!dialog)return;auto* ok=dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok);QVERIFY(!ok->isEnabled());dialog->findChild<QLineEdit*>("taskConfirmName")->setText("ui_renamed");QVERIFY(ok->isEnabled());ok->click();confirmed=true;});a->trigger();break;}menu->close();});
    QTest::mouseClick(tree->viewport(),Qt::RightButton,Qt::NoModifier,tree->visualItemRect(object).center());QTRY_VERIFY(confirmed);QVERIFY(!db->tables().contains("ui_renamed"));QCOMPARE(tabs->count(),1);
}

void UiTest::tableGroupingAndFilteredViewConfigurationsPersistLocally() {
    QTemporaryDir directory;MainWindow window(withSqliteFixture(directory.path()));window.show();auto* tree=window.findChild<QTreeWidget*>("connectionTree");auto* root=tree->topLevelItem(0);root->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(root->childCount(),1,3000);auto* database=root->child(0);database->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(database->childCount(),5,3000);auto* folder=database->child(0);folder->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(folder->childCount(),2,3000);auto* customers=folder->child(0);tree->scrollToItem(customers);
    QTimer::singleShot(20,&window,[&]{auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;for(auto* a:menu->actions())if(a->text()=="管理组"){QTimer::singleShot(20,&window,[]{if(auto* dialog=qobject_cast<QInputDialog*>(QApplication::activeModalWidget())){dialog->setTextValue("Owned group");dialog->accept();}});a->menu()->actions()[0]->trigger();break;}menu->close();});
    QTest::mouseClick(tree->viewport(),Qt::RightButton,Qt::NoModifier,tree->visualItemRect(customers).center());QTRY_COMPARE(folder->child(0)->text(0),QString("Owned group"));auto* group=folder->child(0);QCOMPARE(group->childCount(),1);
    QCOMPARE(group->data(0, Qt::AccessibleDescriptionRole).toString(), QString("1"));
    QCOMPARE(folder->data(0, Qt::AccessibleDescriptionRole).toString(), QString("2"));
    customers=group->child(0);QCOMPARE(customers->text(0),QString("customers"));group->setExpanded(true);tree->scrollToItem(customers);
    tree->itemDoubleClicked(customers,0);auto* tabs=window.findChild<QTabWidget*>("queryTabs");auto* data=dynamic_cast<DataPane*>(tabs->currentWidget());QVERIFY(data);QTRY_VERIFY_WITH_TIMEOUT(data->isLoaded(),3000);
    auto *column = data->findChild<QComboBox *>("dataFilterColumn");auto *operation = data->findChild<QComboBox *>("dataFilterOperator");column->setCurrentIndex(column->findData(0));operation->setCurrentIndex(operation->findData(int(quesail::DataFilter::Equal)));data->findChild<QLineEdit *>("dataFilterValue")->setText("1");QTest::mouseClick(data->findChild<QToolButton *>("applyDataFilter"),Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(data->cachedRows().rows.size(),1,3000);
    bool saved=false;QTimer::singleShot(20,&window,[&]{auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;for(auto* a:menu->actions())if(a->text()=="通过配置文件打开表"){for(auto* child:a->menu()->actions())if(child->text()=="保存当前筛选为配置"){QTimer::singleShot(20,&window,[]{if(auto* dialog=qobject_cast<QInputDialog*>(QApplication::activeModalWidget())){dialog->setTextValue("Only customer 1");dialog->accept();}});child->trigger();saved=true;break;}break;}menu->close();});QTest::mouseClick(tree->viewport(),Qt::RightButton,Qt::NoModifier,tree->visualItemRect(customers).center());QTRY_VERIFY(saved);
    quesail::LocalStore settings(quesail::localStorePath(directory.path()));auto stored=settings.document("table-views");QVERIFY(stored);auto bytes=*stored;QVERIFY(bytes.contains("Owned group"));QVERIFY(bytes.contains("Only customer 1"));QVERIFY(!bytes.contains("password"));
    bool opened=false;QTimer::singleShot(20,&window,[&]{auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;for(auto* a:menu->actions())if(a->text()=="通过配置文件打开表"){for(auto* child:a->menu()->actions())if(child->text()=="Only customer 1"){child->trigger();opened=true;break;}break;}menu->close();});QTest::mouseClick(tree->viewport(),Qt::RightButton,Qt::NoModifier,tree->visualItemRect(customers).center());QTRY_VERIFY(opened);auto* restored=dynamic_cast<DataPane*>(tabs->currentWidget());QVERIFY(restored!=data);QTRY_VERIFY_WITH_TIMEOUT(restored->isLoaded(),3000);QCOMPARE(restored->viewSettings()["filter"].toInt(), int(quesail::DataFilter::Equal));QCOMPARE(restored->cachedRows().rows.size(),1);

    bool deleted = false;
    QTimer::singleShot(20, &window, [&] {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        if (!menu) return;
        for (auto *action : menu->actions()) {
            if (action->text() != "删除组（保留表）") continue;
            action->trigger();
            deleted = true;
            break;
        }
        menu->close();
    });
    QTest::mouseClick(tree->viewport(), Qt::RightButton, Qt::NoModifier,
                      tree->visualItemRect(group).center());
    QTRY_VERIFY(deleted);
    const auto afterDelete = settings.document("table-views");
    QVERIFY(afterDelete);
    QVERIFY(!afterDelete->contains("Owned group"));
    QVERIFY(afterDelete->contains("Only customer 1"));
    QCOMPARE(folder->child(0)->text(0), QString("customers"));
    QCOMPARE(restored->cachedRows().rows.size(), 1);
}

void UiTest::navigationMultiSelectStaysInsideOneDirectory() {
    using namespace quesail;
    QTemporaryDir directory;
    ConnectionProfile profile;
    profile.database=quesail::test::sqliteFixture(directory.path());
    auto db=connectDatabase(profile);
    auto token=cancellation();
    for (const auto* name : {"choose_a","choose_b","choose_c"})
        QVERIFY(db->execute(QString("CREATE TABLE %1(id INTEGER)").arg(name),{},token).error.isEmpty());
    QVERIFY(db->execute("CREATE VIEW choose_other AS SELECT 1",{},token).error.isEmpty());
    MainWindow window(withSqliteFixture(directory.path()));
    window.resize(1100,900);
    window.show();
    auto* tree=window.findChild<QTreeWidget*>("connectionTree");
    QVERIFY(tree);
    auto* connection=tree->topLevelItem(0);
    connection->setExpanded(true);
    QTRY_COMPARE(connection->childCount(),1);
    auto* database=connection->child(0);
    database->setExpanded(true);
    QTRY_COMPARE(database->childCount(),5);
    auto* tables=database->child(0);
    auto* views=database->child(1);
    tables->setExpanded(true);
    views->setExpanded(true);
    QTRY_VERIFY(views->childCount()>0);
    const auto pick=[&](QTreeWidgetItem* parent,const QString& name) -> QTreeWidgetItem* {
        for (int i=0;i<parent->childCount();++i)
            if (parent->child(i)->text(0)==name) return parent->child(i);
        return nullptr;
    };
    QTRY_VERIFY(pick(tables,"choose_c") && pick(views,"choose_other"));
    auto* a=pick(tables,"choose_a");
    auto* b=pick(tables,"choose_b");
    auto* c=pick(tables,"choose_c");
    auto* other=pick(views,"choose_other");
    const auto click=[&](QTreeWidgetItem* item, Qt::KeyboardModifiers modifiers) {
        tree->scrollToItem(item);
        QTest::mouseClick(tree->viewport(),Qt::LeftButton,modifiers,tree->visualItemRect(item).center());
    };
    click(a,Qt::NoModifier);
    click(c,Qt::ControlModifier);
    QCOMPARE(tree->selectedItems().size(),2);
    const auto selectedNames=[&] {
        QStringList names;
        for (auto* selected : tree->selectedItems()) names << selected->text(0);
        names.sort();
        return names;
    };
    QCOMPARE(selectedNames(), QStringList({"choose_a","choose_c"}));
    click(other,Qt::ControlModifier);
    QCOMPARE(selectedNames(), QStringList({"choose_a","choose_c"}));
    click(a,Qt::NoModifier);
    click(c,Qt::ShiftModifier);
    QCOMPARE(selectedNames(), QStringList({"choose_a","choose_b","choose_c"}));
    click(other,Qt::ShiftModifier);
    QCOMPARE(selectedNames(), QStringList({"choose_a","choose_b","choose_c"}));

    bool batchMenu = false;
    QTimer::singleShot(40,&window,[&] {
        auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());
        if (!menu) return;
        auto* generate=menu->findChild<QMenu*>("contextGenerateBatchSql");
        batchMenu=generate && menu->findChild<QMenu*>("contextExportBatchSql") &&
            menu->findChild<QAction*>("contextBatchDrop");
        if (batchMenu)
            for (auto* action : generate->actions())
                if (action->text()=="SELECT") { action->trigger(); break; }
        menu->close();
    });
    tree->scrollToItem(b);
    QMetaObject::invokeMethod(tree,"customContextMenuRequested",Qt::DirectConnection,
                              Q_ARG(QPoint,tree->visualItemRect(b).center()));
    QVERIFY(batchMenu);
    QCOMPARE(tree->selectedItems().size(),3);
    auto* tabs=window.findChild<QTabWidget*>("queryTabs");
    QVERIFY(tabs);
    QTRY_VERIFY(qobject_cast<QueryPane*>(tabs->currentWidget()) &&
                qobject_cast<QueryPane*>(tabs->currentWidget())->editor->toPlainText().contains("choose_c"));
    const auto draft=qobject_cast<QueryPane*>(tabs->currentWidget())->editor->toPlainText();
    QVERIFY(draft.contains("choose_a") && draft.contains("choose_b"));
}

void UiTest::tableNavigationUsesFocusedPreviewAndStructure() {
    using namespace quesail;
    QTemporaryDir directory;
    ConnectionProfile fixture;
    fixture.database = quesail::test::sqliteFixture(directory.path());
    auto db = connectDatabase(fixture);
    const auto cancel = cancellation();
    QVERIFY(db->execute("CREATE TABLE preview_owned(id INTEGER PRIMARY KEY)", {}, cancel).error.isEmpty());
    QVERIFY(db->execute("WITH RECURSIVE ids(n) AS (SELECT 1 UNION ALL SELECT n+1 FROM ids WHERE n<103) "
                        "INSERT INTO preview_owned SELECT n FROM ids", {}, cancel).error.isEmpty());
    db.reset();

    MainWindow window(withSqliteFixture(directory.path()));
    window.resize(1100, 760);
    window.show();
    auto* tree = window.findChild<QTreeWidget*>("connectionTree");
    auto* navigation = window.findChild<NavigationPane*>();
    auto* tabs = window.findChild<QTabWidget*>("queryTabs");
    QVERIFY(tree && navigation && tabs);
    auto* query = qobject_cast<QueryPane*>(tabs->currentWidget());
    QVERIFY(query && query->resultTabs->isTabVisible(query->resultTabs->indexOf(query->messages)));
    auto* connection = navigation->connectionItem("sqlite-fixture");
    QVERIFY(connection);
    connection->setExpanded(true);
    QTRY_COMPARE(connection->childCount(), 1);
    auto* database = connection->child(0);
    database->setExpanded(true);
    const auto tablesFolder = [&] {
        return navigation->findCatalogItem("sqlite-fixture", [](const CatalogNode& node) {
            return node.kind == "tables";
        });
    };
    QTRY_VERIFY(tablesFolder());
    tablesFolder()->setExpanded(true);
    const auto target = [&] {
        return navigation->findCatalogItem("sqlite-fixture", [](const CatalogNode& node) {
            return node.kind == "table" && node.object == "preview_owned";
        });
    };
    QTRY_VERIFY(target());
    const auto invokeMenu = [&](const QString& label, bool ddl = false) {
        auto* table = target();
        if (!table) return false;
        tree->setCurrentItem(table);
        bool invoked = false;
        QTimer::singleShot(30, &window, [&] {
            auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            if (!menu) return;
            auto* commands = ddl ? menu->findChild<QMenu*>("contextGenerateSql") : menu;
            if (!commands) { menu->close(); return; }
            for (auto* action : commands->actions())
                if (action->text() == label && action->isEnabled()) {
                    invoked = true;
                    action->trigger();
                    break;
                }
            menu->close();
        });
        tree->scrollToItem(table);
        QMetaObject::invokeMethod(tree, "customContextMenuRequested", Qt::DirectConnection,
                                  Q_ARG(QPoint, tree->visualItemRect(table).center()));
        return invoked;
    };
    const auto visibleResultPages = [](const QueryPane& pane) {
        int visible = 0;
        for (int i = 0; i < pane.resultTabs->count(); ++i)
            visible += pane.resultTabs->isTabVisible(i);
        return visible;
    };

    QVERIFY(invokeMenu("CREATE",true));
    QTRY_VERIFY(qobject_cast<QueryPane*>(tabs->currentWidget()) &&
        qobject_cast<QueryPane*>(tabs->currentWidget())->editor->toPlainText().contains("CREATE TABLE"));
    QVERIFY(invokeMenu("DROP",true));
    QTRY_VERIFY(qobject_cast<QueryPane*>(tabs->currentWidget()) &&
        qobject_cast<QueryPane*>(tabs->currentWidget())->editor->toPlainText().contains("DROP TABLE"));
    db = connectDatabase(fixture);
    QCOMPARE(db->execute("SELECT count(*) FROM preview_owned",{},cancel).rows.value(0).value(0).toInt(),103);
    db.reset();

    QVERIFY(invokeMenu("打开表"));
    auto* data = qobject_cast<DataPane*>(tabs->currentWidget());
    QVERIFY(data);
    QTRY_VERIFY(data->isLoaded());
    QCOMPARE(data->tableNode().object, QString("preview_owned"));

    QVERIFY(invokeMenu("打开表（快速）"));
    auto* preview = qobject_cast<QueryPane*>(tabs->currentWidget());
    QVERIFY(preview && preview->kind == WorkspaceTabKind::Preview);
    QTRY_COMPARE(preview->model->rowCount(), 100);
    QCOMPARE(visibleResultPages(*preview), 1);
    QVERIFY(preview->resultTabs->tabBar()->isHidden());
    QVERIFY(preview->editor->isReadOnly());
    QVERIFY(preview->findChild<QWidget*>("queryViewToolbar")->isHidden());
    QVERIFY(preview->findChild<QToolButton*>("queryResultFilter")->isVisible());
    QVERIFY(preview->exportButton->isVisible());

    QVERIFY(invokeMenu("查看定义 / 结构"));
    auto* ddlPane = qobject_cast<TableDdlPane*>(tabs->currentWidget());
    QVERIFY(ddlPane && ddlPane->kind == WorkspaceTabKind::Definition);
    auto* source = ddlPane->findChild<SqlReadOnlyView*>("returnedDefinitionSql");
    QVERIFY(source && source->isReadOnly());
    QTRY_VERIFY(source->sourceSql().contains("CREATE TABLE preview_owned"));
    const int tabCount = tabs->count();
    QVERIFY(invokeMenu("查看定义 / 结构"));
    QCOMPARE(tabs->count(), tabCount);
    QCOMPARE(tabs->currentWidget(), ddlPane);

    QueryPane definition({}, WorkspaceTabKind::Definition);
    QueryOutcome columns;
    columns.result.columns = {"column_name", "data_type"};
    columns.result.rows = {{"id", "INTEGER"}};
    columns.results = {columns.result};
    definition.applyOutcome(columns, "1 行", nullptr);
    QCOMPARE(definition.activeResultGrid(), static_cast<QTableView *>(definition.table));
    QCOMPARE(visibleResultPages(definition), 1);
    QueryOutcome failure;
    failure.result.error = "目录权限不足";
    definition.applyOutcome(failure, QueryPane::resultSummary(failure.result), nullptr);
    QVERIFY(definition.summary->text().contains(failure.result.error));
    QVERIFY(!definition.resultTabs->isTabVisible(definition.resultTabs->indexOf(definition.messages)));
}

void UiTest::navigationObjectPropertiesAndConfirmedDropUseTheSelectedView() {
    using namespace quesail;
    QTemporaryDir directory;
    auto token = cancellation();
    ConnectionProfile profile;
    profile.database = quesail::test::sqliteFixture(directory.path());
    auto db = connectDatabase(profile);
    QVERIFY(db->execute("CREATE VIEW object_properties_owned AS SELECT 93 AS number", {}, token).error.isEmpty());
    QVERIFY(db->execute("CREATE VIEW object_preserved_owned AS SELECT 95 AS number", {}, token).error.isEmpty());
    MainWindow window(withSqliteFixture(directory.path()));
    window.show();
    auto* tree = window.findChild<QTreeWidget*>("connectionTree");
    QVERIFY(tree);
    auto* connection = tree->topLevelItem(0);
    connection->setExpanded(true);
    QTRY_COMPARE(connection->childCount(), 1);
    auto* database = connection->child(0);
    database->setExpanded(true);
    QTRY_COMPARE(database->childCount(), 5);
    auto viewFolder = database->child(1);
    QCOMPARE(viewFolder->data(0, Qt::UserRole + 2).value<CatalogNode>().kind, QString("views"));
    viewFolder->setExpanded(true);
    const auto findTarget = [&]() -> QTreeWidgetItem* {
        for (int i = 0; i < viewFolder->childCount(); ++i)
            if (viewFolder->child(i)->text(0) == "object_properties_owned") return viewFolder->child(i);
        return nullptr;
    };
    QTRY_VERIFY(findTarget());
    const auto invokeMenu = [&](const QString& id) {
        bool invoked = false;
        QTimer::singleShot(40, &window, [&] {
            auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            if (!menu) return;
            if (auto* action = menu->findChild<QAction*>(id); action && action->isEnabled()) {
                invoked = true;
                action->trigger();
            }
            menu->close();
        });
        QMetaObject::invokeMethod(tree, "customContextMenuRequested", Qt::DirectConnection,
                                  Q_ARG(QPoint, tree->visualItemRect(findTarget()).center()));
        return invoked;
    };
    QVERIFY(invokeMenu("contextObjectProperties"));
    auto* properties = window.findChild<QDialog*>("objectPropertiesDialog");
    QVERIFY(properties);
    auto* sql = properties->findChild<QPlainTextEdit*>("objectPropertiesSql");
    QVERIFY(sql);
    QTRY_VERIFY(sql->toPlainText().contains("SELECT 93"));
    const auto* model = properties->findChild<QTableView*>("objectPropertiesGrid")->model();
    QCOMPARE(model->index(0, 1).data().toString(), QString("object_properties_owned"));
    QVERIFY(!window.findChild<SourcePane*>());
    properties->close();
    QSignalSpy modified(&window, &MainWindow::queryFinished);
    bool correctPreview = false;
    QTimer confirmation;
    confirmation.setInterval(10);
    connect(&confirmation, &QTimer::timeout, &window, [&] {
        auto* dialog = window.findChild<QDialog*>("sourceDropDialog");
        if (!dialog || !dialog->isVisible()) return;
        confirmation.stop();
        auto* name = dialog->findChild<QLineEdit*>("confirmObjectDrop");
        auto* drop = dialog->findChild<QPushButton*>("executeObjectDrop");
        auto* preview = dialog->findChild<QPlainTextEdit*>("dropObjectSqlPreview");
        correctPreview = name && drop && !drop->isEnabled() && preview &&
            preview->toPlainText().contains("DROP VIEW") && preview->toPlainText().contains("object_properties_owned");
        if (!correctPreview) { dialog->reject(); return; }
        name->setText("object_properties_owned");
        drop->click();
    });
    confirmation.start();
    QVERIFY(invokeMenu("contextDropObject"));
    QVERIFY(correctPreview);
    QTRY_COMPARE(modified.size(), 1);
    QVERIFY(db->execute("SELECT name FROM sqlite_schema WHERE name='object_properties_owned'", {}, token).rows.isEmpty());
    QCOMPARE(db->execute("SELECT number FROM object_preserved_owned", {}, token).rows.front().front().toInt(), 95);
    QTRY_VERIFY(!findTarget());
}

void UiTest::queryParameterDialogValidatesExecutesAndCancels() {
    using namespace quesail;
    QTemporaryDir directory;
    MainWindow window(withSqliteFixture(directory.path()));
    window.show();
    auto* pane = qobject_cast<QueryPane*>(window.findChild<QTabWidget*>("queryTabs")->currentWidget());
    QVERIFY(pane);
    pane->editor->setPlainText("SELECT CAST(:id AS INTEGER) AS result, :id AS repeated, ':skip' AS literal");
    QSignalSpy completed(&window, &MainWindow::queryFinished);
    const auto intercept = [&](std::function<void(QDialog*)> action) {
        auto* timer = new QTimer(&window);
        timer->setInterval(10);
        connect(timer, &QTimer::timeout, &window, [&, timer, action] {
            auto* dialog = window.findChild<QDialog*>("queryParameterDialog");
            if (!dialog || !dialog->isVisible()) return;
            timer->stop();
            timer->deleteLater();
            action(dialog);
        });
        timer->start();
    };
    bool validated = false;
    intercept([&](QDialog* dialog) {
        const auto values = dialog->findChildren<QComboBox*>("queryParameterValue");
        const auto types = dialog->findChildren<QComboBox*>("queryParameterType");
        auto* run = dialog->findChild<QPushButton*>("confirmQueryParameterBindings");
        if (values.size() != 1 || types.size() != 1 || !run ||
            types.front()->currentData().toInt() != int(QueryParameterType::Integer)) {
            dialog->reject();
            return;
        }
        values.front()->setEditText("invalid");
        run->click();
        validated = dialog->isVisible() && !dialog->findChild<QLabel*>("queryParameterInputError")->text().isEmpty();
        const auto shotDir = qEnvironmentVariable("QUESAIL_UI_SCREENSHOT_DIR");
        if (!shotDir.isEmpty()) {
            QDir().mkpath(shotDir);
            QApplication::processEvents();
            QVERIFY(dialog->grab().save(shotDir + "/dialog_query_parameters.png"));
        }
        values.front()->setEditText("42");
        run->click();
    });
    window.runCurrent();
    QTRY_VERIFY_WITH_TIMEOUT(validated, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 1, 5000);
    QCOMPARE(pane->model->result().rows.size(), 1);
    QCOMPARE(pane->model->result().rows.front().value(0).toInt(), 42);
    QCOMPARE(pane->model->result().rows.front().value(1).toInt(), 42);
    bool cancelled = false;
    intercept([&](QDialog* dialog) {
        cancelled = true;
        dialog->reject();
    });
    window.runCurrent();
    QTRY_VERIFY_WITH_TIMEOUT(cancelled, 5000);
    QCOMPARE(completed.size(), 1);
}

void UiTest::taskCenterRestoresGenerationAndTracksExportFile() {
    using namespace quesail;
    QTemporaryDir directory;
    ConnectionProfile profile;
    profile.database = quesail::test::sqliteFixture(directory.path());
    auto db = connectDatabase(profile);
    const auto token = cancellation();
    QVERIFY(db->execute("CREATE TABLE queued_generation(id INTEGER PRIMARY KEY, label TEXT)", {}, token).error.isEmpty());
    QMainWindow window;
    BackgroundTasks tasks(&window);
    quesail::ui::TaskCenter center(tasks, *window.statusBar(), window);
    window.show();
    QueryService service;
    const auto gate = cancellation();
    const auto blocker = tasks.submit({"等待测试", {}, QFileInfo(profile.database).canonicalFilePath(), {}},
        [gate](const TaskContext& task) {
            while (!gate->load() && !task.cancel->load()) QThread::msleep(4);
            return TaskResult{};
        });
    QVERIFY(!blocker.isEmpty());

    TableTask request;
    request.action = TableAction::GenerateData;
    request.node.kind = "table";
    request.node.schema = "main";
    request.node.object = "queued_generation";
    request.maxRows = 25;
    TableTaskDialog generation(profile, request, service, &window);
    QString generationId;
    connect(&generation, &TableTaskDialog::backgroundStarted, &window, [&](const QString& id) {
        generationId = id;
        center.rememberDialog(id, generation);
    });
    generation.show();
    auto* buttons = generation.findChild<QDialogButtonBox*>();
    auto* okay = buttons->button(QDialogButtonBox::Ok);
    QTRY_VERIFY(okay->isEnabled());
    okay->click();
    QVERIFY(!generationId.isEmpty());
    QCOMPARE(tasks.info(generationId)->state, TaskState::Queued);
    QVERIFY(!service.busy());
    QVERIFY(generation.findChild<QWidget*>("tableTaskProgress")->isVisible());
    generation.close();
    QVERIFY(!generation.isVisible());
    QCOMPARE(tasks.info(generationId)->state, TaskState::Queued);
    auto* taskCenter = window.findChild<QPushButton*>("taskCenterButton");
    QVERIFY(taskCenter && !taskCenter->icon().isNull());
    taskCenter->click();
    auto* list = window.findChild<QTableView*>("backgroundTaskList");
    QVERIFY(list->isVisible());
    list->selectRow(0);
    auto* restore = window.findChild<QPushButton*>("restoreTaskWindow");
    QVERIFY(restore->isEnabled());
    restore->click();
    QVERIFY(generation.isVisible());
    QCOMPARE(generation.findChild<QLineEdit*>("generationSize")->text(), QString("25"));
    buttons->button(QDialogButtonBox::Cancel)->click();
    QVERIFY(!generation.isVisible());
    gate->store(true);
    QTRY_COMPARE(tasks.info(generationId)->state, TaskState::Succeeded);
    QCOMPARE(tasks.info(generationId)->progress.done, qint64(25));
    QCOMPARE(db->execute("SELECT count(*) FROM queued_generation", {}, token).rows[0][0].toInt(), 25);

    request.action = TableAction::ExportCsv;
    request.path = directory.filePath("generated.csv");
    TableTaskDialog exporter(profile, request, service, &window);
    QString exportId;
    connect(&exporter, &TableTaskDialog::backgroundStarted, &window,
            [&](const QString& id) { exportId = id; });
    exporter.show();
    exporter.findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok)->click();
    QVERIFY(!exportId.isEmpty());
    QTRY_COMPARE(tasks.info(exportId)->state, TaskState::Succeeded);
    QCOMPARE(tasks.info(exportId)->artifacts, QStringList{request.path});
    QFile exported(request.path);
    QVERIFY(exported.open(QIODevice::ReadOnly));
    QCOMPARE(exported.readAll().count('\n'), 26);
    list->selectRow(0);
    QVERIFY(window.findChild<QPushButton*>("openTaskFile")->isEnabled());
    QVERIFY(window.findChild<QPushButton*>("openTaskFolder")->isEnabled());
}
