#include "ui_test.hpp"
#include "cell_inspector_drawer.hpp"
#include "json_code_view.hpp"

void UiTest::dataGenerationAndReportsHaveWorkingNativeControls() {
    using namespace quesail;QTemporaryDir directory;ConnectionProfile p;p.database=quesail::test::sqliteFixture(directory.path());auto db=connectDatabase(p);db->execute("CREATE TABLE ui_generated(id INTEGER PRIMARY KEY,title TEXT UNIQUE NOT NULL,n INTEGER NOT NULL)",{},cancellation());QueryService service;TableTask task;task.node.kind="table";task.node.schema="main";task.node.object="ui_generated";task.action=TableAction::GenerateData;task.maxRows=3;
    TableTaskDialog dialog(p, task, service);
    dialog.show();
    auto* ok = dialog.findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok);
    QTRY_VERIFY_WITH_TIMEOUT(ok->isEnabled(), 3000);
    auto* grid = dialog.findChild<QTableView*>("generationRules");
    QCOMPARE(grid->model()->rowCount(), 3);
    auto* size = dialog.findChild<QLineEdit*>("generationSize");
    auto* estimate = dialog.findChild<QPushButton*>("estimateGeneration");
    auto* message = dialog.findChild<QLabel*>("taskMessage");
    QVERIFY(size && estimate && message);
    size->setText("100,000,000,000,000");
    estimate->click();
    QTRY_VERIFY_WITH_TIMEOUT(message->text().contains("此规模仅估算"), 3000);
    QCOMPARE(db->execute("SELECT count(*) FROM ui_generated", {}, cancellation()).rows[0][0].toInt(), 0);
    size->setText("3");
    ok->click();
    QTRY_VERIFY_WITH_TIMEOUT(dialog.succeeded(), 3000);
    QCOMPARE(db->execute("SELECT count(*) FROM ui_generated", {}, cancellation()).rows[0][0].toInt(), 3);
    dialog.reject();
    task.action=TableAction::ReverseModel;auto model=runTableTask(p,task,cancellation());QVERIFY(model.applied);auto* report=new TableReportDialog(task,model);quesail::ui::applyTheme(report);report->show();auto* view=report->findChild<QGraphicsView*>("tableModelView");QVERIFY(view);QVERIFY(view->scene()->items().size()>=4);
    if(!qEnvironmentVariableIsEmpty("QUESAIL_TABLE_MODEL_SCREENSHOT"))QVERIFY(report->grab().save(qEnvironmentVariable("QUESAIL_TABLE_MODEL_SCREENSHOT")));report->close();
    task.action=TableAction::BuildBI;task.dimension="title";auto result=runTableTask(p,task,cancellation());QVERIFY(result.applied);auto* chart=new TableReportDialog(task,result);quesail::ui::applyTheme(chart);chart->show();QVERIFY(chart->findChild<QWidget*>("distributionChart"));if(!qEnvironmentVariableIsEmpty("QUESAIL_TABLE_BI_SCREENSHOT"))QVERIFY(chart->grab().save(qEnvironmentVariable("QUESAIL_TABLE_BI_SCREENSHOT")));chart->close();
}

void UiTest::dataGenerationConfigurationsRoundTripWithoutWritingRows() {
    using namespace quesail;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    ConnectionProfile profile;
    profile.database = quesail::test::sqliteFixture(directory.path());
    auto db = connectDatabase(profile);
    const auto cancel = cancellation();
    QVERIFY(db->execute("CREATE TABLE preset_source(title TEXT NOT NULL, age INTEGER NOT NULL)",
                        {}, cancel).error.isEmpty());
    QVERIFY(db->execute("CREATE TABLE preset_target(age INTEGER NOT NULL, extra TEXT NOT NULL)",
                        {}, cancel).error.isEmpty());
    QueryService service;
    const auto storePath = localStorePath(directory.path());
    TableTask request;
    request.action = TableAction::GenerateData;
    request.node.kind = "table";
    request.node.schema = "main";
    request.node.object = "preset_source";

    const auto enterPreset = [&](TableTaskDialog& dialog, const char* id, bool naming) {
        auto* button = dialog.findChild<QPushButton*>(id);
        QVERIFY(button && button->isEnabled());
        QTimer answer;
        connect(&answer, &QTimer::timeout, &dialog, [&] {
            if (auto* prompt = qobject_cast<QInputDialog*>(QApplication::activeModalWidget())) {
                if (naming) prompt->setTextValue("Age distribution");
                prompt->accept();
            }
        });
        answer.start(20);
        button->click();
    };
    const auto pickFile = [&](TableTaskDialog& dialog, const char* id, const QString& path) {
        auto* button = dialog.findChild<QPushButton*>(id);
        QVERIFY(button && button->isEnabled());
        QTimer answer;
        int attempts = 0;
        connect(&answer, &QTimer::timeout, &dialog, [&] {
            auto* picker = dialog.findChild<QFileDialog*>();
            if (!picker || !picker->isVisible()) return;
            if (++attempts > 80) { picker->reject(); return; }
            if (auto* name = picker->findChild<QLineEdit*>("fileNameEdit")) {
                name->setText(path);
                QMetaObject::invokeMethod(picker, "accept", Qt::DirectConnection);
            }
        });
        answer.start(20);
        button->click();
    };
    const auto seed = QString("18446744073709551614");
    QJsonObject expectedRules;
    {
        TableTaskDialog dialog(profile, request, service, nullptr, storePath);
        dialog.show();
        QTRY_VERIFY(dialog.findChild<QPushButton*>("saveGenerationConfiguration")->isEnabled());
        dialog.findChild<QComboBox*>("generationSizeMode")->setCurrentIndex(1);
        dialog.findChild<QLineEdit*>("generationSize")->setText("1.5 TiB");
        dialog.findChild<QLineEdit*>("generationSeed")->setText(seed);
        auto* rules = dialog.findChild<QTableView*>("generationRules")->model();
        QCOMPARE(rules->rowCount(), 2);
        QVERIFY(rules->setData(rules->index(0, 3), "[A-Z]{3}-[0-9]{4}"));
        QVERIFY(rules->setData(rules->index(1, 3), "18..65"));
        QVERIFY(rules->setData(rules->index(1, 4), "偏低"));
        expectedRules = dialog.task().generationRules;
        enterPreset(dialog, "saveGenerationConfiguration", true);
        QVERIFY(dialog.findChild<QLabel*>("taskMessage")->text().contains("已保存"));
    }

    const auto configPath = directory.filePath("generation.json");
    {
        TableTaskDialog reopened(profile, request, service, nullptr, storePath);
        reopened.show();
        QTRY_VERIFY(reopened.findChild<QPushButton*>("selectGenerationConfiguration")->isEnabled());
        enterPreset(reopened, "selectGenerationConfiguration", false);
        QCOMPARE(reopened.findChild<QComboBox*>("generationSizeMode")->currentIndex(), 1);
        QCOMPARE(reopened.findChild<QLineEdit*>("generationSize")->text(), QString("1.5 TiB"));
        QCOMPARE(reopened.findChild<QLineEdit*>("generationSeed")->text(), seed);
        QCOMPARE(reopened.task().generationRules, expectedRules);
        pickFile(reopened, "exportGenerationConfiguration", configPath);
        QFile exported(configPath);
        QVERIFY(exported.open(QIODevice::ReadOnly));
        const auto json = QJsonDocument::fromJson(exported.readAll()).object();
        QCOMPARE(json.value("format").toString(), QString("quesail-data-generation"));
        QCOMPARE(json.value("seed").toString(), seed);
        QCOMPARE(json.value("rules").toObject(), expectedRules);
        QCOMPARE(json.size(), 6);
    }

    request.node.object = "preset_target";
    TableTaskDialog destination(profile, request, service, nullptr, storePath);
    destination.show();
    QTRY_VERIFY(destination.findChild<QPushButton*>("importGenerationConfiguration")->isEnabled());
    const auto defaultExtra = destination.task().generationRules.value("extra");
    pickFile(destination, "importGenerationConfiguration", configPath);
    QCOMPARE(destination.task().generation.size, QString("1.5 TiB"));
    QCOMPARE(destination.task().generationRules.value("age"), expectedRules.value("age"));
    QCOMPARE(destination.task().generationRules.value("extra"), defaultExtra);
    QVERIFY(!destination.task().generationRules.contains("title"));
    QVERIFY(destination.findChild<QLabel*>("taskMessage")->text().contains("1 条与当前表不匹配"));
    for (const auto& table : {"preset_source", "preset_target"})
        QCOMPARE(db->execute(QString("SELECT count(*) FROM ") + table, {}, cancel).rows[0][0].toInt(), 0);
}

void UiTest::namespaceDialogCreatesFileAndConnectionAndKeepsFailureDraft() {
    QTemporaryDir directory;MainWindow window(withSqliteFixture(directory.path()));window.show();auto* tree=window.findChild<QTreeWidget*>("connectionTree");auto* root=tree->topLevelItem(0);tree->setCurrentItem(root);
    bool requested=false,created=false;
    QTimer::singleShot(20,&window,[&]{
        auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;
        auto* create=menu->findChild<QAction*>("contextNewDatabase");if(!create){menu->close();return;}requested=true;
        QTimer::singleShot(20,&window,[&]{
            auto* dialog=window.findChild<NamespaceDialog*>("namespaceDialog");if(!dialog)return;
            dialog->findChild<QLineEdit*>("namespaceName")->setText("Owned database");dialog->findChild<QLineEdit*>("namespaceFile")->setText(directory.filePath("created.db"));
            auto* preview=dialog->findChild<QPlainTextEdit*>("namespaceSqlPreview");QVERIFY(preview->toPlainText().contains("created.db"));
            QVERIFY(preview->isVisible());
            if (!qEnvironmentVariableIsEmpty("QUESAIL_NAMESPACE_SCREENSHOT"))
                QVERIFY(dialog->grab().save(qEnvironmentVariable("QUESAIL_NAMESPACE_SCREENSHOT")));
            auto* ok=dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok);QVERIFY(ok->isEnabled());ok->click();created=true;
        });
        create->trigger();menu->close();
    });
    QTest::mouseClick(tree->viewport(),Qt::RightButton,Qt::NoModifier,tree->visualItemRect(root).center());QTRY_VERIFY(requested);QTRY_VERIFY(created);
    quesail::ProfileStore store(directory.filePath("quesail.sqlite"));auto profiles=store.load();auto found=std::find_if(profiles.begin(),profiles.end(),[](const auto& p){return p.name=="Owned database";});QVERIFY(found!=profiles.end());QCOMPARE(found->database,directory.filePath("created.db"));auto db=quesail::connectDatabase(*found);QVERIFY(db->tables().isEmpty());QCOMPARE(tree->topLevelItemCount(),2);
    auto* createdTab=qobject_cast<QueryPane*>(window.findChild<QTabWidget*>("queryTabs")->currentWidget());
    QVERIFY(createdTab && createdTab->profileId==found->id && createdTab->editor->toPlainText().isEmpty());
    quesail::QueryService service;quesail::ConnectionProfile p;NamespaceDialog failure(p,quesail::NamespaceKind::Database,service,&window);failure.findChild<QLineEdit*>("namespaceName")->setText("Existing");failure.findChild<QLineEdit*>("namespaceFile")->setText(found->database);failure.show();
    QTimer dismiss;connect(&dismiss,&QTimer::timeout,&failure,[]{if(auto* box=qobject_cast<quesail::ui::MessageDialog*>(QApplication::activeModalWidget()))box->accept();});dismiss.start(20);
    failure.accept();QTRY_VERIFY_WITH_TIMEOUT(!service.busy(),3000);QVERIFY(failure.isVisible());QCOMPARE(failure.findChild<QLineEdit*>("namespaceName")->text(),QString("Existing"));QVERIFY(failure.findChild<QLabel*>("namespaceMessage")->text().contains("已存在"));
}

void UiTest::firebirdNamespaceDialogPreviewsTheServerPathAndCharset() {
    quesail::QueryService service;
    quesail::ConnectionProfile profile;
    profile.driver = quesail::DatabaseKind::Firebird;
    profile.name = "Firebird fixture";
    profile.database = "/var/lib/firebird/data/current.fdb";
    NamespaceDialog dialog(profile,quesail::NamespaceKind::Database,service);
    dialog.show();
    auto* name = dialog.findChild<QLineEdit*>("namespaceName");
    auto* charset = dialog.findChild<QComboBox*>("namespaceCharset");
    auto* preview = dialog.findChild<QPlainTextEdit*>("namespaceSqlPreview");
    auto* ok = dialog.findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok);
    QVERIFY(name && charset && preview && ok);
    QCOMPARE(charset->currentText(),QString("UTF8"));
    name->setText("relative/new.fdb");
    QVERIFY(!ok->isEnabled());
    name->setText("/var/lib/firebird/data/security5.fdb");
    QVERIFY(!ok->isEnabled());
    name->setText("/var/lib/firebird/data/new database.fdb");
    charset->setEditText("WIN1252");
    QVERIFY(ok->isEnabled());
    QVERIFY(preview->toPlainText().contains("CREATE DATABASE '/var/lib/firebird/data/new database.fdb'"));
    QVERIFY(preview->toPlainText().contains("DEFAULT CHARACTER SET WIN1252"));
    QVERIFY(!service.busy());
}

void UiTest::namespaceDialogFiltersMySqlOptionsAndPreviewsSqlBelowForm() {
    const auto port = qEnvironmentVariableIntValue("QUESAIL_TEST_MYSQL_UI_PORT");
    if (port <= 0 || port > 65535)
        QSKIP("Set QUESAIL_TEST_MYSQL_UI_PORT to a disposable loopback MySQL instance");
    quesail::ConnectionProfile profile;
    profile.name = "本机 MySQL 测试";
    profile.driver = quesail::DatabaseKind::MySQL;
    profile.host = "127.0.0.1";
    profile.port = port;
    profile.user = "root";
    profile.tls = false;
    profile.credentialSource = quesail::CredentialSource::Passwordless;
    quesail::QueryService service;
    NamespaceDialog dialog(profile, quesail::NamespaceKind::Database, service);
    auto* name = dialog.findChild<QLineEdit*>("namespaceName");
    auto* charset = dialog.findChild<QComboBox*>("namespaceCharset");
    auto* collation = dialog.findChild<QComboBox*>("namespaceCollation");
    auto* preview = dialog.findChild<QPlainTextEdit*>("namespaceSqlPreview");
    auto* create = dialog.findChild<QPushButton*>("executeNamespaceCreate");
    dialog.show();
    QVERIFY(preview->isVisible() && preview->isReadOnly());
    QVERIFY(preview->mapTo(&dialog, QPoint{}).y() >
            collation->mapTo(&dialog, QPoint{}).y() + collation->height());
    QVERIFY(!create->isEnabled());
    QTRY_VERIFY_WITH_TIMEOUT(charset->findText("utf8mb4") > 0, 5000);
    name->setText("workbench_dev");

    auto selectMatch = [](QComboBox* combo, const QString& query, const QString& expected) {
        auto* input = combo->lineEdit();
        auto* popup = combo->completer()->popup();
        input->setFocus();
        QTest::keyClicks(input, query);
        QTRY_VERIFY(popup->isVisible());
        QCOMPARE(popup->model()->rowCount(), 1);
        const auto match = popup->model()->index(0, 0);
        QCOMPARE(match.data().toString(), expected);
        QTest::mouseClick(popup->viewport(), Qt::LeftButton, Qt::NoModifier,
                          popup->visualRect(match).center());
        QCOMPARE(combo->currentText(), expected);
    };
    selectMatch(charset, "8MB4", "utf8mb4");
    QCOMPARE(collation->findText("latin1_swedish_ci"), -1);
    selectMatch(collation, "UNICODE_CI", "utf8mb4_unicode_ci");
    QCOMPARE(preview->toPlainText(),
             QString("CREATE DATABASE `workbench_dev` CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci;"));
    QVERIFY(create->isEnabled());
    if (!qEnvironmentVariableIsEmpty("QUESAIL_MYSQL_NAMESPACE_SCREENSHOT"))
        QVERIFY(dialog.grab().save(qEnvironmentVariable("QUESAIL_MYSQL_NAMESPACE_SCREENSHOT")));

    charset->setEditText("LAT");
    QCOMPARE(collation->currentText(), QString("utf8mb4_unicode_ci"));
    charset->setEditText("LATIN1");
    QCOMPARE(collation->currentText(), QString("utf8mb4_unicode_ci"));
    QVERIFY(QMetaObject::invokeMethod(charset->lineEdit(), "editingFinished"));
    QVERIFY(collation->currentText().isEmpty());
    QVERIFY(collation->findText("latin1_swedish_ci") > 0);
    QCOMPARE(collation->findText("utf8mb4_unicode_ci"), -1);
    QVERIFY(!preview->toPlainText().contains("COLLATE"));
    charset->setCurrentIndex(0);
    QVERIFY(collation->findText("utf8mb4_unicode_ci") > 0);
    QCOMPARE(preview->toPlainText(), QString("CREATE DATABASE `workbench_dev`;"));
}

void UiTest::namespaceMenusFollowDriverAndSeparateGroups() {
    QTemporaryDir directory;MainWindow window(withSqliteFixture(directory.path()));window.show();auto* tree=window.findChild<QTreeWidget*>("connectionTree");auto* root=tree->topLevelItem(0);
    auto inspect=[&](QTreeWidgetItem* item,const QStringList& expected,bool enabled){
        bool checked=false;tree->scrollToItem(item);
        QTimer::singleShot(20,&window,[&]{auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;QStringList labels;for(auto* a:menu->actions())labels<< (a->isSeparator()?"---":a->text());const auto* create=menu->findChild<QAction*>("contextNewSchema");const auto* drop=menu->findChild<QAction*>("contextDropNamespace");const auto* cascade=menu->findChild<QAction*>("contextCascadeDrop");const auto screenshot=qEnvironmentVariable("QUESAIL_MENU_SCREENSHOT");const bool captured=item!=root || screenshot.isEmpty() || menu->grab().save(screenshot);checked=true;menu->close();QCOMPARE(labels,expected);if(create)QCOMPARE(create->isEnabled(),enabled);if(drop)QCOMPARE(drop->isEnabled(),enabled);if(cascade)QCOMPARE(cascade->isEnabled(),enabled);QVERIFY(captured);});
        tree->setCurrentItem(item);QTest::keyClick(tree,Qt::Key_F10,Qt::ShiftModifier);QVERIFY(checked);
    };
    inspect(root,{"查看连接","编辑连接","新建连接","删除连接","复制连接","重命名","导出连接","复制连接信息","---","新建数据库","新建查询","执行 SQL 文件","用户与权限","服务器仪表盘","运维与诊断","在连接中查找","同步元数据","---","管理组","---","刷新","---","对象过滤器"},true);
    // Catalog fixtures only; never connect these profiles to any server.
    quesail::ProfileStore store(directory.filePath("quesail.sqlite"));auto profiles=store.load();quesail::ConnectionProfile pg;pg.id="pg-menu-fixture";pg.name="PG fixture";pg.driver=quesail::DatabaseKind::PostgreSQL;pg.database="owned";pg.readOnly=true;profiles<<pg;store.save(profiles);
    MainWindow pgWindow(withSqliteFixture(directory.path()));pgWindow.show();tree=pgWindow.findChild<QTreeWidget*>("connectionTree");auto* parent=tree->topLevelItem(1);
    quesail::CatalogNode node;node.kind="database";node.name=node.database="owned";auto* database=new QTreeWidgetItem(parent,{node.name});database->setData(0,Qt::UserRole,pg.id);database->setData(0,Qt::UserRole+2,QVariant::fromValue(node));
    // Mark the parent loaded before expanding to avoid fixture network access.
    parent->setData(0,Qt::UserRole+3,true);parent->setExpanded(true);
    inspect(database,{"编辑数据库","新建数据库","新建 Schema","级联删除数据库","属性","---","新建查询","---","命令列","执行 SQL 文件","转储 SQL 文件","拷贝数据库","重命名数据库","运维与诊断","数据库字典","逆向到 ER 图","在数据库中查找","---","清空所有表数据","删除所有表","---","生成 SQL","同步元数据","刷新","复制名称","复制连接信息","---","过滤器"},false);
    node.kind="schema";node.name=node.schema="draft";database->setData(0,Qt::UserRole+2,QVariant::fromValue(node));
    inspect(database,{"新建数据库","新建 Schema","删除 Schema","级联删除Schema","属性","---","新建查询","新建表","新建对象","---","命令列","执行 SQL 文件","转储 SQL 文件","拷贝 Schema","重命名 Schema","运维与诊断","数据库字典","逆向到 ER 图","在 Schema 中查找","---","清空所有表数据","删除所有表","---","批量编译","生成 SQL","同步元数据","刷新","复制名称","复制连接信息","---","过滤器"},false);
}

void UiTest::bulkTableMenusRequireExactConfirmation() {
    QTemporaryDir directory;
    MainWindow window(withSqliteFixture(directory.path()));
    window.show();
    auto* navigation=window.findChild<NavigationPane*>("navigationPane");
    auto* tree=window.findChild<QTreeWidget*>("connectionTree");
    auto* root=tree->topLevelItem(0);
    root->setExpanded(true);
    QTRY_VERIFY(root->childCount()>0);
    auto* database=root->child(0);
    for (const auto& name:{QString("contextClearAllTables"),QString("contextDropAllTables")}) {
        QMenu menu;
        navigation->populateContextMenu(&menu,database);
        auto* action=menu.findChild<QAction*>(name);
        QVERIFY(action && action->isEnabled());
        bool checked=false;
        QTimer respond;
        connect(&respond,&QTimer::timeout,&window,[&]{
            auto* dialog=window.findChild<QDialog*>("bulkTableConfirmation");
            if (!dialog || !dialog->isVisible()) return;
            const auto close=qScopeGuard([&]{dialog->reject();});
            auto* input=dialog->findChild<QLineEdit*>("bulkTableConfirmName");
            auto* execute=dialog->findChild<QPushButton*>("executeBulkTablePlan");
            auto* method=dialog->findChild<QComboBox*>("bulkTableMethod");
            QVERIFY(input && execute && method);
            QVERIFY(!execute->isEnabled());
            QCOMPARE(method->currentText(),QString("DELETE（默认）"));
            input->setText("wrong");
            QVERIFY(!execute->isEnabled());
            input->setText("main");
            QVERIFY(execute->isEnabled());
            checked=true;
        });
        respond.start(10);
        action->trigger();
        QTRY_VERIFY(checked);
    }
}

void UiTest::databaseSearchControlsFollowConnectionKind() {
    QTemporaryDir directory;
    quesail::ConnectionProfile demo;
    demo.id = "sqlite-fixture";
    demo.name = "SQLite test fixture";
    demo.database = quesail::test::sqliteFixture(directory.path());
    demo.driver = quesail::DatabaseKind::SQLite;
    QVector<quesail::ConnectionProfile> profiles{demo};
    for (auto kind : {quesail::DatabaseKind::MySQL, quesail::DatabaseKind::PostgreSQL,
                      quesail::DatabaseKind::Oracle, quesail::DatabaseKind::Redis, quesail::DatabaseKind::MongoDb}) {
        quesail::ConnectionProfile fixture;
        fixture.id = fixture.name = quesail::databaseKindKey(kind);
        fixture.driver = kind;
        fixture.database = "owned";
        profiles << fixture;
    }
    quesail::ProfileStore(quesail::localStorePath(directory.path())).save(profiles);
    MainWindow window(withSqliteFixture(directory.path()));
    window.show();
    auto* navigation = window.findChild<NavigationPane*>("navigationPane");
    auto* tree = window.findChild<QTreeWidget*>("connectionTree");
    auto* root = tree->topLevelItem(0);
    QVERIFY(root);
    root->setExpanded(true);
    QTRY_COMPARE(root->childCount(), 1);
    QMenu menu;
    navigation->populateContextMenu(&menu, root->child(0));
    auto* search = menu.findChild<QAction*>("contextDatabaseSearch");
    QVERIFY(search && search->isEnabled());
    search->trigger();
    QTRY_VERIFY(window.findChild<QWidget*>("databaseSearchScope"));
    auto* searchConnection = window.findChild<QComboBox*>("databaseSearchConnection");
    auto* databaseControl = window.findChild<QComboBox*>("databaseSearchDatabase");
    auto* schemaControl = window.findChild<QComboBox*>("databaseSearchSchema");
    auto* scope = window.findChild<QWidget*>("databaseSearchScope");
    auto* kindChooser = window.findChild<QWidget*>("databaseSearchKinds");
    QVERIFY(searchConnection && databaseControl && schemaControl && scope && kindChooser);
    const auto selectConnection = [searchConnection](const QString& id) {
        const auto index = searchConnection->findData(id);
        QVERIFY2(index >= 0, qPrintable(id));
        searchConnection->setCurrentIndex(index);
    };
    selectConnection(quesail::databaseKindKey(quesail::DatabaseKind::MySQL));
    QVERIFY(databaseControl->isVisible() && schemaControl->isHidden());
    QVERIFY(kindChooser->findChild<QCheckBox*>("databaseSearchKinds_event"));
    selectConnection(quesail::databaseKindKey(quesail::DatabaseKind::PostgreSQL));
    QVERIFY(databaseControl->isVisible() && schemaControl->isVisible());
    selectConnection(quesail::databaseKindKey(quesail::DatabaseKind::Oracle));
    QVERIFY(databaseControl->isHidden() && schemaControl->isVisible());
    QVERIFY(kindChooser->findChild<QCheckBox*>("databaseSearchKinds_package"));
    selectConnection(quesail::databaseKindKey(quesail::DatabaseKind::Redis));
    QVERIFY(databaseControl->isVisible() && schemaControl->isHidden());
    QVERIFY(!scope->findChild<QCheckBox*>("databaseSearchScope_definitions"));
    QVERIFY(!scope->findChild<QCheckBox*>("databaseSearchScope_comments"));
    auto* redisData = scope->findChild<QCheckBox*>("databaseSearchScope_data");
    QTRY_VERIFY(redisData && redisData->isVisible() && !redisData->isChecked());
    auto* namespaceHint = window.findChild<QLabel*>("databaseSearchCriteriaHint");
    QVERIFY(namespaceHint && namespaceHint->text().contains("连接下的数据库"));
    const auto hintHeight = namespaceHint->height();
    databaseControl->setCurrentText("5");
    QVERIFY(namespaceHint->text().isEmpty());
    QCOMPARE(namespaceHint->height(), hintHeight);
    QVERIFY(kindChooser->findChild<QCheckBox*>("databaseSearchKinds_redisKey"));
    selectConnection(quesail::databaseKindKey(quesail::DatabaseKind::MongoDb));
    QVERIFY(!scope->findChild<QCheckBox*>("databaseSearchScope_definitions"));
    selectConnection(demo.id);
    QVERIFY(databaseControl->isHidden() && schemaControl->isHidden());
    auto* allKinds = kindChooser->findChild<QCheckBox*>("databaseSearchKinds_all");
    auto* table = kindChooser->findChild<QCheckBox*>("databaseSearchKinds_table");
    auto* trigger = kindChooser->findChild<QCheckBox*>("databaseSearchKinds_trigger");
    auto* field = kindChooser->findChild<QCheckBox*>("databaseSearchKinds_column");
    auto* fieldWarning = kindChooser->findChild<QLabel*>("databaseSearchKinds_column_warning");
    QVERIFY(allKinds && table && trigger && field && fieldWarning);
    QTRY_VERIFY(allKinds->isVisible() && table->isVisible() && trigger->isVisible());
    QVERIFY(!allKinds->isChecked() && table->isChecked() && trigger->isChecked() && !field->isChecked());
    allKinds->click();
    QVERIFY(field->isChecked());
    QVERIFY(fieldWarning->isVisible() && fieldWarning->toolTip().contains("可能较慢"));
    QVERIFY(fieldWarning->x() - field->geometry().right() >= 12);
    allKinds->click();
    QVERIFY(!table->isChecked() && !trigger->isChecked() && !field->isChecked());
    QVERIFY(fieldWarning->isHidden());
    table->click();
    QVERIFY(table->isChecked() && !trigger->isChecked());

    auto* split = window.findChild<QSplitter*>("databaseSearchSplit");
    auto* toggle = window.findChild<QToolButton*>("toggleDatabaseSearchCriteria");
    auto* criteria = window.findChild<QScrollArea*>("databaseSearchCriteria");
    QVERIFY(split && toggle && criteria);
    const auto initialWidth = split->sizes().front();
    auto* handle = split->handle(1);
    const auto center = handle->rect().center();
    QTest::mousePress(handle, Qt::LeftButton, Qt::NoModifier, center);
    QTest::mouseMove(handle, center + QPoint(65, 0));
    QTest::mouseRelease(handle, Qt::LeftButton, Qt::NoModifier, center);
    QTRY_VERIFY(split->sizes().front() > initialWidth);
    const auto adjustedWidth = split->sizes().front();
    toggle->click();
    QVERIFY(criteria->isHidden());
    QTRY_VERIFY(!handle->isVisible());
    toggle->click();
    QTRY_VERIFY(criteria->isVisible() && handle->isVisible());
    QTRY_COMPARE(split->sizes().front(), adjustedWidth);
    QVERIFY(table->isChecked() && !trigger->isChecked());

    // Focus auto-popup on database selector (MySQL profile has {"", "owned"}).
    window.activateWindow();
    QVERIFY(QTest::qWaitForWindowActive(&window));
    selectConnection(quesail::databaseKindKey(quesail::DatabaseKind::MySQL));
    QTRY_VERIFY(databaseControl->isVisible() && databaseControl->count() >= 2);
    databaseControl->lineEdit()->setFocus(Qt::TabFocusReason);
    QTRY_VERIFY_WITH_TIMEOUT([&] {
        auto* popup = databaseControl->findChild<QFrame*>("selectSearchPopup");
        return popup && popup->isVisible();
    }(), 1500);
    auto* dbPopup = databaseControl->findChild<QFrame*>("selectSearchPopup");
    auto* dbSearchInput = dbPopup->findChild<QLineEdit*>("selectPopupSearch");
    QVERIFY(dbSearchInput);
    QTest::keyClick(dbSearchInput, Qt::Key_Escape);
    QTRY_VERIFY(!dbPopup->isVisible());
    // Must stay closed (no reopen loop) even after event processing.
    QTest::qWait(80);
    QVERIFY(!dbPopup->isVisible());
    // Clicking inside the lineEdit when closed reopens the popup and selecting updates currentText.
    QTest::qWait(220);
    QTest::mouseClick(databaseControl->lineEdit(), Qt::LeftButton);
    QTRY_VERIFY(dbPopup->isVisible());
    QTest::keyClicks(dbSearchInput, QStringLiteral("owned"));
    QTest::keyClick(dbSearchInput, Qt::Key_Return);
    QTRY_VERIFY(!dbPopup->isVisible());
    QCOMPARE(databaseControl->currentText(), QStringLiteral("owned"));
    QTest::qWait(80);
    QVERIFY(!dbPopup->isVisible());
    selectConnection(demo.id);
}

void UiTest::restoredDatabaseSearchReloadsNamespacesAndLayout() {
    const int port = qEnvironmentVariableIntValue("QUESAIL_TEST_SEARCH_POSTGRES_PORT");
    if (port <= 0) QSKIP("Requires a temporary PostgreSQL cluster with database quesail_search_restore.");
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto path = quesail::localStorePath(directory.path());
    quesail::ConnectionProfile profile;
    profile.id = "owned-search-postgres";
    profile.name = "Search restore fixture";
    profile.driver = quesail::DatabaseKind::PostgreSQL;
    profile.host = "127.0.0.1";
    profile.port = port;
    profile.user = "postgres";
    profile.database = "postgres";
    profile.tls = false;
    profile.credentialSource = quesail::CredentialSource::Passwordless;
    quesail::ProfileStore(path).save({profile});
    const QJsonObject pane{{"kind", "databaseSearch"}, {"profileId", profile.id},
        {"database", "quesail_search_restore"}, {"schema", "public"},
        {"criteriaWidth", 410}, {"criteriaCollapsed", true}};
    quesail::LocalStore(path).putDocument("workspace-session",
        QJsonDocument(QJsonObject{{"active", 0}, {"queries", QJsonArray{pane}}}).toJson());

    MainWindow restored(withSqliteFixture(directory.path()));
    restored.show();
    auto* criteria = restored.findChild<QScrollArea*>("databaseSearchCriteria");
    auto* toggle = restored.findChild<QToolButton*>("toggleDatabaseSearchCriteria");
    auto* split = restored.findChild<QSplitter*>("databaseSearchSplit");
    auto* database = restored.findChild<QComboBox*>("databaseSearchDatabase");
    auto* schema = restored.findChild<QComboBox*>("databaseSearchSchema");
    auto* status = restored.findChild<QLabel*>("databaseSearchNamespaceStatus");
    auto* excludeSystem = restored.findChild<QCheckBox*>("databaseSearchExcludeSystemObjects");
    auto* field = restored.findChild<QCheckBox*>("databaseSearchKinds_column");
    auto* term = restored.findChild<QLineEdit*>("databaseSearchTerm");
    auto* search = restored.findChild<QToolButton*>("runDatabaseSearch");
    auto* results = restored.findChild<QTableView*>("databaseSearchResults");
    QVERIFY(criteria && toggle && split && database && schema && status && excludeSystem && field && term && search && results);
    QVERIFY(criteria->isHidden());
    QVERIFY(excludeSystem->isChecked());
    auto* tree = restored.findChild<QTreeWidget*>("connectionTree");
    QVERIFY(tree);
    for (int row = 0; row < tree->topLevelItemCount(); ++row)
        QVERIFY(!tree->topLevelItem(row)->isExpanded());
    QTRY_VERIFY2_WITH_TIMEOUT(database->findText("quesail_search_restore") >= 0,
                             qPrintable(status->text() + " " + status->toolTip()), 8000);
    QTRY_VERIFY_WITH_TIMEOUT(schema->findText("owned_live_schema") >= 0, 8000);
    QCOMPARE(database->currentText(), QString("quesail_search_restore"));
    QCOMPARE(schema->currentText(), QString("public"));
    toggle->click();
    QTRY_COMPARE(split->sizes().front(), 410);

    QVERIFY(!restored.findChild<QToolButton*>("refreshDatabaseSearchNamespaces"));
    auto* conditions = criteria->findChild<QFrame*>("connectionSection");
    QVERIFY(conditions);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
    const auto conditionsGeometry = conditions->geometry();
    const auto viewportSize = criteria->viewport()->size();
    QSignalSpy databaseReset(database->model(), &QAbstractItemModel::modelReset);
    QSignalSpy schemaReset(schema->model(), &QAbstractItemModel::modelReset);
    schema->lineEdit()->setSelection(1, 3);
    emit database->lineEdit()->editingFinished();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
    QCOMPARE(conditions->geometry(), conditionsGeometry);
    QCOMPARE(criteria->viewport()->size(), viewportSize);
    QCOMPARE(databaseReset.count(), 0);
    QCOMPARE(schemaReset.count(), 0);
    QCOMPARE(schema->lineEdit()->selectedText(), QString("ubl"));

    auto fixture = profile;
    fixture.database = "quesail_search_restore";
    const auto newSchema = QString("refresh_%1").arg(QUuid::createUuid().toString(QUuid::Id128));
    auto db = quesail::connectDatabase(fixture);
    const auto created = db->execute("CREATE SCHEMA " + newSchema, {}, quesail::cancellation());
    QVERIFY2(created.error.isEmpty(), qPrintable(created.error));
    database->lineEdit()->setText(QString{});
    emit database->lineEdit()->editingFinished();
    QTRY_VERIFY_WITH_TIMEOUT(database->findText("quesail_search_restore") >= 0, 8000);
    database->lineEdit()->setText(QStringLiteral("quesail_search_restore"));
    emit database->lineEdit()->editingFinished();
    QTRY_VERIFY_WITH_TIMEOUT(schema->findText(newSchema) >= 0, 8000);
    QCOMPARE(databaseReset.count(), 0);
    QCOMPARE(database->currentText(), QString("quesail_search_restore"));
    QCOMPARE(conditions->geometry(), conditionsGeometry);
    QCOMPARE(criteria->viewport()->size(), viewportSize);
    QCOMPARE(split->sizes().front(), 410);

    const auto table = newSchema + ".owned_fields";
    const auto exec = [&](const QString& sql) {
        return db->execute(sql, {}, quesail::cancellation()).error;
    };
    QCOMPARE(exec("CREATE TABLE " + table + " (sample_field integer)"), QString{});
    QCOMPARE(exec("COMMENT ON COLUMN " + table + ".sample_field IS 'column_comment_marker'"), QString{});
    schema->setEditText(newSchema);
    term->setText("column_comment_marker");
    search->click();
    QTRY_VERIFY_WITH_TIMEOUT(search->isEnabled(), 12000);
    QCOMPARE(results->model()->rowCount(), 0);
    field->click();
    search->click();
    QTRY_VERIFY_WITH_TIMEOUT(search->isEnabled(), 12000);
    QCOMPARE(results->model()->rowCount(), 1);
    QCOMPARE(results->model()->index(0, 0).data().toString(), table + ".sample_field");
    QCOMPARE(results->model()->index(0, 2).data().toString(), QString("字段"));
    QCOMPARE(results->model()->index(0, 5).data().toString(), QString("注释"));
    field->click();

    database->setCurrentIndex(database->findText("postgres"));
    QVERIFY(QMetaObject::invokeMethod(database, "activated", Q_ARG(int, database->currentIndex())));
    QTRY_VERIFY_WITH_TIMEOUT(schema->findText("public") >= 0, 8000);
    QCOMPARE(schema->findText("owned_live_schema"), -1);

    schema->setEditText({});
    term->setText("pg_class");
    auto* searchStatus = restored.findChild<QLabel*>("databaseSearchStatus");
    QVERIFY(searchStatus);
    search->click();
    QTRY_VERIFY_WITH_TIMEOUT(search->isEnabled(), 12000);
    QCOMPARE(results->model()->rowCount(), 0);
    excludeSystem->click();
    QVERIFY(!excludeSystem->isChecked());
    search->click();
    QTRY_VERIFY_WITH_TIMEOUT(search->isEnabled(), 12000);
    const auto hit = results->model()->match(results->model()->index(0, 0), Qt::DisplayRole,
                                            QString("pg_catalog.pg_class"), 1, Qt::MatchExactly);
    QVERIFY2(!hit.isEmpty(), qPrintable(searchStatus->text()));
    QCOMPARE(hit.front().siblingAtColumn(4).data().toString(), QString("pg_catalog"));
}

void UiTest::databaseMenuRunsConsoleWithCompletion() {
    QTemporaryDir directory;
    ApplicationSettings settings;
    settings.databaseConsole = {15, 17, 2, 2, 50};
    settings.automaticUpdateCheck = false;
    saveApplicationSettings(quesail::localStorePath(directory.path()), settings);
    quesail::ConnectionProfile fixture;
    fixture.driver = quesail::DatabaseKind::SQLite;
    fixture.database = quesail::test::sqliteFixture(directory.path());
    auto db = quesail::connectDatabase(fixture);
    const auto view = db->execute("CREATE VIEW console_order_view AS SELECT customer_id FROM orders",
                                  {}, quesail::cancellation());
    QVERIFY2(view.error.isEmpty(), qPrintable(view.error));
    db.reset();
    MainWindow window(withSqliteFixture(directory.path()));
    window.show();
    auto *navigation = window.findChild<NavigationPane *>("navigationPane");
    auto *tree = window.findChild<QTreeWidget *>("connectionTree");
    auto *root = tree->topLevelItem(0);
    root->setExpanded(true);
    QTRY_COMPARE(root->childCount(), 1);
    auto *database = root->child(0);

    const auto invoke = [&](const QString& name) {
        QMenu menu;
        navigation->populateContextMenu(&menu, database);
        auto *action = menu.findChild<QAction *>(name);
        if (!action || !action->isEnabled()) return false;
        action->trigger();
        return true;
    };
    QVERIFY(invoke("contextDatabaseConsole"));
    QTRY_VERIFY(window.findChild<QPlainTextEdit *>("databaseConsoleInput"));
    auto *command = window.findChild<SqlEditor *>("databaseConsoleInput");
    QVERIFY(command);
    auto* service = window.findChild<quesail::QueryService*>();
    QVERIFY(service);
    const auto profile = quesail::ProfileStore(quesail::localStorePath(directory.path())).load().front();
    quesail::CatalogNode connectionNode;
    connectionNode.kind = "connection";
    if (!service->isConnected(profile.id))
        QVERIFY(service->catalog(profile, connectionNode, "owned-console-metadata"));
    QTRY_VERIFY(service->isConnected(profile.id));
    auto *output = window.findChild<QTextEdit *>("databaseConsoleOutput");
    auto* split = window.findChild<QSplitter *>("databaseConsoleSplit");
    QVERIFY(split && output);
    QCOMPARE(split->orientation(), Qt::Vertical);
    QCOMPARE(command->font().pointSize(), 15);
    QCOMPARE(output->font().pointSize(), 17);
    QCOMPARE(output->lineWrapMode(), QTextEdit::NoWrap);
    QCOMPARE(output->document()->maximumBlockCount(), 50);
    QVERIFY(!window.findChild<QLabel *>("databaseConsolePrompt"));
    QVERIFY(window.findChild<QLabel *>("databaseConsoleContext"));
    QTRY_VERIFY(split->sizes().value(0) > split->sizes().value(1));
    const auto beforeDrag = split->sizes();
    auto* handle = split->handle(1);
    const auto center = handle->rect().center();
    QTest::mousePress(handle, Qt::LeftButton, Qt::NoModifier, center);
    QTest::mouseMove(handle, center - QPoint(0, 55));
    QTest::mouseRelease(handle, Qt::LeftButton, Qt::NoModifier, center);
    QTRY_VERIFY(split->sizes()[1] > beforeDrag[1]);

    QSignalSpy consoleFinished(&window, &MainWindow::queryFinished);
    auto* console = window.findChild<QWidget *>("databaseConsole");
    auto* popup = console->findChild<QTreeView *>("sqlCompletionPopup");
    QVERIFY(popup && popup->parentWidget() == console);
    command->setFocus();
    command->setPlainText("SELECT 1");
    QTRY_VERIFY_WITH_TIMEOUT(command->diagnosticStatus().contains("元数据有效"), 8000);
    command->clear();
    QTest::keyClicks(command, "SEL");
    QTRY_VERIFY(popup->isVisible());
    QTest::keyClick(command, Qt::Key_Return);
    QVERIFY(command->toPlainText().startsWith("SELECT", Qt::CaseInsensitive));
    QVERIFY(output->toPlainText().isEmpty() && consoleFinished.isEmpty());

    // With Enter acceptance off, a visible popup must never cause submission.
    settings.completionAcceptOnEnter = false;
    command->applyPreferences(settings, settings.databaseConsole.inputFontSize);
    command->clear();
    QTest::keyClicks(command, "SEL");
    QTRY_VERIFY(popup->isVisible());
    QTest::keyClick(command, Qt::Key_Return);
    QCOMPARE(command->toPlainText(), QStringLiteral("SEL\n"));
    QVERIFY(output->toPlainText().isEmpty() && consoleFinished.isEmpty());

    const auto completeCandidate = [command, popup](const QString& text, const QString& candidate) {
        command->setPlainText(text);
        command->moveCursor(QTextCursor::End);
        QStringList suggestions;
        const auto selectCandidate = [command, popup, candidate, &suggestions] {
            if (popup->isVisible()) {
                suggestions.clear();
                for (int row = 0; row < popup->model()->rowCount(); ++row) {
                    const auto index = popup->model()->index(row, 0);
                    const auto label = index.data().toString();
                    suggestions << label;
                    if (label.section('.', -1).compare(candidate, Qt::CaseInsensitive) != 0) continue;
                    popup->setCurrentIndex(index);
                    return true;
                }
            }
            command->showCompletion();
            return false;
        };
        QTRY_VERIFY2_WITH_TIMEOUT(selectCandidate(),
            qPrintable(command->property("sqlCompletionStatus").toString() + " · " +
                       command->diagnosticStatus() + " · " + suggestions.join(", ")), 5000);
        QTest::keyClick(command, Qt::Key_Tab);
        QVERIFY(command->toPlainText().contains(candidate, Qt::CaseInsensitive));
    };
    completeCandidate("SELECT * FROM ord", "orders");
    completeCandidate("SELECT * FROM orders WHERE custo", "customer_id");
    completeCandidate("SELECT * FROM console_order_v", "console_order_view");
    QVERIFY(consoleFinished.isEmpty());
    const auto sql = QString("SELECT 'session_marker' AS command_result\n-- ") + QString(3000, 'x');
    command->setPlainText(sql);
    QTRY_VERIFY(!command->document()->firstBlock().layout()->formats().isEmpty());
    QTest::keyClick(command, Qt::Key_Return);
    QTRY_COMPARE(consoleFinished.count(), 1);
    QTRY_VERIFY(command->isEnabled());
    QVERIFY2(output->toPlainText().contains("\ncommand_result\nsession_marker\n"),
             qPrintable(output->toPlainText()));
    QVERIFY(output->height() > command->height());
    QCOMPARE(logCopyTextAt(output->document()->firstBlock()), sql);
    window.findChild<QToolButton *>("copyDatabaseConsoleSql")->click();
    QCOMPARE(QApplication::clipboard()->text(), sql);
    QTest::keyClick(command, Qt::Key_Up);
    QCOMPARE(command->toPlainText(), sql);
    QTest::keyClick(command, Qt::Key_Down);
    QVERIFY(command->toPlainText().isEmpty());

    bool errorDialogShown = false;
    QTimer dismissErrorDialog;
    connect(&dismissErrorDialog, &QTimer::timeout, &window, [&] {
        if (auto* dialog = qobject_cast<quesail::ui::MessageDialog*>(QApplication::activeModalWidget())) {
            errorDialogShown = true;
            dialog->reject();
        }
    });
    dismissErrorDialog.start(20);
    command->setFocus();
    command->setPlainText("SELECT * FROM console_table_does_not_exist");
    command->moveCursor(QTextCursor::End);
    QTest::keyClick(command, Qt::Key_Escape);
    QTest::keyClick(command, Qt::Key_Return);
    const auto* consoleStatus = console->findChild<QLabel*>("databaseConsoleStatus");
    QVERIFY(consoleStatus);
    QTRY_VERIFY2_WITH_TIMEOUT(consoleFinished.count() == 2, qPrintable(consoleStatus->text()), 5000);
    QTRY_VERIFY(command->isEnabled());
    dismissErrorDialog.stop();
    QVERIFY(!errorDialogShown);
    const auto errorLine = output->document()->lastBlock();
    const auto error = logCopyTextAt(errorLine);
    QVERIFY(error.contains("console_table_does_not_exist"));
    const auto errorFormats = errorLine.layout()->formats();
    QVERIFY(!errorFormats.isEmpty());
    QCOMPARE(errorFormats.first().format.foreground().color(), QColor(quesail::activeThemeSpec().colors.danger));
    window.findChild<QToolButton *>("copyDatabaseConsoleError")->click();
    QCOMPARE(QApplication::clipboard()->text(), error);
    command->setFocus();
    command->setPlainText("SELECT 1\n-- second");
    command->moveCursor(QTextCursor::End);
    QTest::keyClick(command, Qt::Key_Return, Qt::ShiftModifier);
    QCOMPARE(command->document()->blockCount(), 2);
    QVERIFY(consoleStatus->text().contains("2 行"));
    command->setPlainText("SELECT 1\n-- second\n-- third");
    command->moveCursor(QTextCursor::End);
    QTest::keyClick(command, Qt::Key_Escape);
    QTest::keyClick(command, Qt::Key_Return);
    QCOMPARE(consoleFinished.count(), 2);
    QVERIFY(command->toPlainText().endsWith("-- third"));

    command->setPlainText("SELECT 1 AS id, '中' AS customer UNION ALL SELECT 23, '中文abc' UNION ALL SELECT 345, 'excluded_row'");
    command->moveCursor(QTextCursor::End);
    QTest::keyClick(command, Qt::Key_Escape);
    QTest::keyClick(command, Qt::Key_Return);
    QTRY_COMPARE(consoleFinished.count(), 3);
    const auto header = output->document()->find("id\t|\tcustomer").block();
    QVERIFY(header.isValid());
    QCOMPARE(header.next().text(), QString("1\t|\t中"));
    QCOMPARE(header.next().next().text(), QString("23\t|\t中文abc"));
    QVERIFY(header.next().next().next().text().contains("已截断"));
    QCOMPARE(output->toPlainText().count("excluded_row"), 1); // Only in the echoed command.
    QVERIFY(!output->toPlainText().contains("sqlite>"));
    output->document()->documentLayout()->documentSize();
    const auto divider = [](const QTextBlock& block) {
        return block.layout()->lineAt(0).cursorToX(int(block.text().indexOf('|')));
    };
    QVERIFY(divider(header) > 0);
    QCOMPARE(divider(header), divider(header.next()));
    QCOMPARE(divider(header), divider(header.next().next()));

    QTimer::singleShot(0, &window, [] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog) return;
        dialog->findChild<QSpinBox *>("settingsConsoleOutputFontSize")->setValue(20);
        dialog->findChild<QSpinBox *>("settingsConsoleRetainedLines")->setValue(5);
        dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
    });
    window.findChild<QAction *>("applicationSettingsAction")->trigger();
    QCOMPARE(command->font().pointSize(), 15);
    QCOMPARE(output->font().pointSize(), 20);
    QCOMPARE(output->document()->blockCount(), 5);
    QVERIFY(!output->toPlainText().contains("session_marker"));
    const auto consoleScreenshot = qEnvironmentVariable("QUESAIL_CONSOLE_SCREENSHOT");
    if (!consoleScreenshot.isEmpty())
        QVERIFY(window.findChild<QWidget *>("databaseConsole")->grab().save(consoleScreenshot));
    window.findChild<QToolButton *>("clearDatabaseConsoleOutput")->click();
    QVERIFY(output->toPlainText().isEmpty());
    QVERIFY(!window.findChild<QToolButton *>("copyDatabaseConsoleError")->isEnabled());

}

void UiTest::databaseMenuRunsSearchAndDictionary() {
    QTemporaryDir directory;
    quesail::ConnectionProfile demo;
    demo.driver = quesail::DatabaseKind::SQLite;
    demo.database = quesail::test::sqliteFixture(directory.path());
    const auto seeded = quesail::connectDatabase(demo)->executeDefinition(
        "CREATE TRIGGER fixture_script AFTER INSERT ON orders BEGIN SELECT NEW.customer_id; END",
        {}, quesail::cancellation());
    QVERIFY2(seeded.error.isEmpty(), qPrintable(seeded.error));
    MainWindow window(withSqliteFixture(directory.path()));
    window.show();
    auto *navigation = window.findChild<NavigationPane *>("navigationPane");
    auto *tree = window.findChild<QTreeWidget *>("connectionTree");
    auto *root = tree->topLevelItem(0);
    root->setExpanded(true);
    QTRY_COMPARE(root->childCount(), 1);
    auto *database = root->child(0);

    const auto invoke = [&](const QString& name) {
        QMenu menu;
        navigation->populateContextMenu(&menu, database);
        auto *action = menu.findChild<QAction *>(name);
        if (!action || !action->isEnabled()) return false;
        action->trigger();
        return true;
    };
    QVERIFY(invoke("contextDatabaseSearch"));
    QTRY_VERIFY(window.findChild<QLineEdit *>("databaseSearchTerm"));
    auto *term = window.findChild<QLineEdit *>("databaseSearchTerm");
    auto* searchConnection = window.findChild<QComboBox*>("databaseSearchConnection");
    auto* databaseControl = window.findChild<QComboBox*>("databaseSearchDatabase");
    auto* schemaControl = window.findChild<QComboBox*>("databaseSearchSchema");
    auto* scope = window.findChild<QWidget*>("databaseSearchScope");
    auto* kindChooser = window.findChild<QWidget*>("databaseSearchKinds");
    QVERIFY(searchConnection && databaseControl && schemaControl && scope && kindChooser);
    auto* names = scope->findChild<QCheckBox*>("databaseSearchScope_names");
    auto* comments = scope->findChild<QCheckBox*>("databaseSearchScope_comments");
    auto* definitions = scope->findChild<QCheckBox*>("databaseSearchScope_definitions");
    auto* data = scope->findChild<QCheckBox*>("databaseSearchScope_data");
    auto* field = kindChooser->findChild<QCheckBox*>("databaseSearchKinds_column");
    auto* excludeSystem = window.findChild<QCheckBox*>("databaseSearchExcludeSystemObjects");
    QVERIFY(names && comments && definitions && data && field && excludeSystem);
    QVERIFY(excludeSystem->isVisible() && excludeSystem->isChecked());
    QVERIFY(names->isChecked() && comments->isChecked());
    QVERIFY(!definitions->isChecked() && !data->isChecked() && !field->isChecked());
    QCOMPARE(scope->findChildren<QCheckBox*>().size(), 4);

    auto* runSearch = window.findChild<QToolButton*>("runDatabaseSearch");
    auto* grid = window.findChild<QTableView*>("databaseSearchResults");
    const auto* searchStatus = window.findChild<QLabel*>("databaseSearchStatus");
    auto* wholeWord = window.findChild<QRadioButton*>("databaseSearchMatch_wholeWord");
    auto* contains = window.findChild<QRadioButton*>("databaseSearchMatch_contains");
    auto* regex = window.findChild<QRadioButton*>("databaseSearchMatch_regex");
    auto* criteriaHint = window.findChild<QLabel*>("databaseSearchCriteriaHint");
    auto* dataWarning = scope->findChild<QLabel*>("databaseSearchScope_data_warning");
    QVERIFY(runSearch && grid && searchStatus && wholeWord && contains && regex && criteriaHint && dataWarning);
    QVERIFY(names->isVisible() && comments->isVisible() && definitions->isVisible() && data->isVisible());
    QVERIFY(field->isVisible());
    QVERIFY(wholeWord->isVisible() && contains->isVisible());
    QVERIFY(grid->isColumnHidden(3) && grid->isColumnHidden(4));
    wholeWord->click();
    term->setText("order");
    runSearch->click();
    QTRY_VERIFY(runSearch->isEnabled());
    QCOMPARE(grid->model()->rowCount(), 0);

    term->setText("orders");
    runSearch->click();
    QTRY_VERIFY(runSearch->isEnabled());
    QModelIndex matchedName;
    for (int row = 0; row < grid->model()->rowCount(); ++row) {
        const auto candidate = grid->model()->index(row, 0);
        if (candidate.data().toString() == "orders") {
            matchedName = candidate;
            break;
        }
    }
    QVERIFY(matchedName.isValid());
    const auto nameRanges = matchedName.data(Qt::UserRole + 1).toList();
    QCOMPARE(nameRanges.size(), 1);
    QCOMPARE(nameRanges.front().toPoint(), QPoint(0, 6));
    grid->scrollTo(matchedName);
    const auto spec = quesail::activeThemeSpec(); const auto pal = quesail::ui::searchHighlightPalette();
    const auto blend = [&](const QColor &bg) { const qreal a = pal.matchBg.alphaF(); return QColor(qRound(pal.matchBg.red() * a + bg.red() * (1 - a)), qRound(pal.matchBg.green() * a + bg.green() * (1 - a)), qRound(pal.matchBg.blue() * a + bg.blue() * (1 - a))); };
    const QColor expected[] = {blend(QColor(spec.colors.bgSurface)), blend(QColor(spec.colors.bgSubtle)), blend(QColor(spec.colors.accentSoft)), blend(QColor(spec.colors.bgSelected))};
    const auto highlightRendered = [&] { const auto rect = grid->visualRect(matchedName); if (rect.isEmpty()) return false;
        const auto pixels = grid->viewport()->grab(rect).toImage();
        for (int y = 0; y < pixels.height(); ++y) for (int x = 0; x < pixels.width(); ++x) {
            const auto c = pixels.pixelColor(x, y);
            for (const auto &e : expected) if (qAbs(c.red() - e.red()) <= 8 && qAbs(c.green() - e.green()) <= 8 && qAbs(c.blue() - e.blue()) <= 8) return true;
        } return false; };
    QTRY_VERIFY(highlightRendered());

    term->setText("paid");
    runSearch->click();
    QTRY_VERIFY(runSearch->isEnabled());
    QCOMPARE(grid->model()->rowCount(), 0);

    names->setChecked(false);
    comments->setChecked(false);
    QVERIFY(!runSearch->isEnabled());
    QVERIFY(criteriaHint->text().isEmpty() && dataWarning->isHidden());
    const auto hintGeometry = criteriaHint->geometry();
    data->setChecked(true);
    QVERIFY(dataWarning->isVisible() && dataWarning->toolTip().contains("可能较慢"));
    QVERIFY(dataWarning->x() - data->geometry().right() >= 12);
    QVERIFY(criteriaHint->text().contains("可能较慢"));
    QCOMPARE(criteriaHint->geometry(), hintGeometry);
    regex->click();
    term->setText("[");
    QVERIFY(!runSearch->isEnabled());
    QCOMPARE(criteriaHint->text(), QString("正则表达式无效"));
    QCOMPARE(criteriaHint->geometry(), hintGeometry);
    term->setText("^p[ai]{2}d$");
    runSearch->click();
    QTRY_VERIFY(runSearch->isEnabled());
    const auto ordersData = grid->model()->match(grid->model()->index(0, 0),
        Qt::DisplayRole, QString("orders"), 1, Qt::MatchExactly);
    QCOMPARE(ordersData.size(), 1);
    QCOMPARE(ordersData.front().siblingAtColumn(5).data().toString(), QString("数据"));
    QVERIFY(ordersData.front().siblingAtColumn(6).data().toString().contains("paid"));
    QVERIFY(!ordersData.front().siblingAtColumn(6).data(Qt::UserRole + 1).toList().isEmpty());
    data->setChecked(false);
    QVERIFY(dataWarning->isHidden() && criteriaHint->text().isEmpty());

    term->setText("customer_id");
    definitions->setChecked(true);
    wholeWord->click();
    runSearch->click();
    QTRY_VERIFY(runSearch->isEnabled());
    QCOMPARE(grid->model()->rowCount(), 1);
    QCOMPARE(grid->model()->index(0, 0).data().toString(), QString("fixture_script"));
    QCOMPARE(grid->model()->index(0, 5).data().toString(), QString("定义"));
    definitions->setChecked(false);
    names->setChecked(true);
    comments->setChecked(true);

    term->setText("customer_id");
    runSearch->click();
    QTRY_VERIFY(runSearch->isEnabled());
    QCOMPARE(grid->model()->rowCount(), 0);
    field->setChecked(true);
    bool deliveredWhileSearching = false;
    connect(grid->model(), &QAbstractItemModel::rowsInserted, &window, [&](const QModelIndex&, int, int) {
        deliveredWhileSearching |= !runSearch->isEnabled();
    });
    runSearch->click();
    QTRY_VERIFY2_WITH_TIMEOUT(grid->model()->rowCount() > 0, qPrintable(searchStatus->text()), 10000);
    QTRY_VERIFY(runSearch->isEnabled());
    QVERIFY(deliveredWhileSearching);
    const auto fields = grid->model()->match(grid->model()->index(0, 0),
        Qt::DisplayRole, QString("orders.customer_id"), 1, Qt::MatchExactly);
    QCOMPARE(fields.size(), 1);
    const auto fieldRanges = fields.front().data(Qt::UserRole + 1).toList();
    QCOMPARE(fieldRanges.size(), 1);
    QCOMPARE(fieldRanges.front().toPoint(), QPoint(7, 11));
    QCOMPARE(fields.front().siblingAtColumn(2).data().toString(), QString("字段"));
    QCOMPARE(fields.front().siblingAtColumn(5).data().toString(), QString("名称"));
    QVERIFY(grid->model()->index(0, 1).data().toLongLong() > 0);
    QCOMPARE(grid->model()->columnCount(),7);
    QVERIFY(!grid->model()->index(0, 0).data(Qt::DecorationRole).value<QIcon>().isNull());
    QCOMPARE(searchConnection->width(), term->width());
    QVERIFY(scope->isVisible() && kindChooser->isVisible());
    field->setChecked(false);

    // Checkbox alignment across columns under 搜索内容 and 对象类型.
    QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
    QCOMPARE(names->mapTo(scope, QPoint(0, 0)).x(), definitions->mapTo(scope, QPoint(0, 0)).x());
    QCOMPARE(comments->mapTo(scope, QPoint(0, 0)).x(), data->mapTo(scope, QPoint(0, 0)).x());
    auto* tableBox = kindChooser->findChild<QCheckBox*>("databaseSearchKinds_table");
    QVERIFY(tableBox);
    QCOMPARE(tableBox->mapTo(kindChooser, QPoint(0, 0)).x(), field->mapTo(kindChooser, QPoint(0, 0)).x());
    if (auto* indexBox = kindChooser->findChild<QCheckBox*>("databaseSearchKinds_index")) {
        QCOMPARE(tableBox->mapTo(kindChooser, QPoint(0, 0)).x(), indexBox->mapTo(kindChooser, QPoint(0, 0)).x());
    }

    // 忽略大小写 checkbox under 匹配方式.
    auto* ignoreCase = window.findChild<QCheckBox*>("databaseSearchIgnoreCase");
    QVERIFY(ignoreCase && ignoreCase->isVisible() && ignoreCase->isChecked());
    term->setText("ORDERS");
    runSearch->click();
    QTRY_VERIFY(runSearch->isEnabled());
    QVERIFY(!grid->model()->match(grid->model()->index(0, 0), Qt::DisplayRole, QString("orders"), 1, Qt::MatchExactly).isEmpty());
    ignoreCase->click();
    QVERIFY(!ignoreCase->isChecked());
    runSearch->click();
    QTRY_VERIFY(runSearch->isEnabled());
    QVERIFY(grid->model()->match(grid->model()->index(0, 0), Qt::DisplayRole, QString("orders"), 1, Qt::MatchExactly).isEmpty());
    ignoreCase->click();
    QVERIFY(ignoreCase->isChecked());

    // Empty search text stays enabled (even with all scope boxes unchecked) and lists objects.
    term->clear();
    names->setChecked(false);
    comments->setChecked(false);
    definitions->setChecked(false);
    data->setChecked(false);
    QVERIFY(runSearch->isEnabled());
    runSearch->click();
    QTRY_VERIFY(runSearch->isEnabled());
    QVERIFY(grid->model()->rowCount() > 0);
    names->setChecked(true);
    comments->setChecked(true);
    term->setText("orders");
    runSearch->click();
    QTRY_VERIFY(runSearch->isEnabled());
    QStringList resultMenu;
    QTimer::singleShot(30, &window, [&] {
        auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        if (!menu) return;
        QAction* copyName = nullptr;
        if (menu->objectName() == "databaseSearchContextMenu") {
            for (auto* action : menu->actions()) {
                resultMenu << action->text();
                if (action->text() == "复制名称") copyName = action;
            }
        }
        if (copyName) copyName->trigger();
        menu->close();
    });
    const auto hitIndex = grid->model()->index(0, 0);
    QTest::mouseClick(grid->viewport(), Qt::RightButton, Qt::NoModifier, grid->visualRect(hitIndex).center());
    QTRY_VERIFY(resultMenu.contains("打开表"));
    QVERIFY(resultMenu.contains("修改表") && resultMenu.contains("删除表"));
    QCOMPARE(QApplication::clipboard()->text(), hitIndex.data().toString().section('.', -1));
    const auto searchScreenshot=qEnvironmentVariable("QUESAIL_SEARCH_SCREENSHOT");
    if(!searchScreenshot.isEmpty())QVERIFY(window.grab().save(searchScreenshot));

    QVERIFY(invoke("contextDatabaseDictionary"));
    QTRY_VERIFY(window.findChild<QDialog *>("databaseDictionary"));
    auto *dictionaryDialog = window.findChild<QDialog *>("databaseDictionary");
    auto *next = dictionaryDialog->findChild<QToolButton *>("dictionaryNext");
    auto *objects = dictionaryDialog->findChild<QTreeWidget *>("dictionaryObjectTree");
    QVERIFY(next->isEnabled());
    next->click();
    QTRY_VERIFY(objects->isVisible());
    QVERIFY(objects->topLevelItemCount() > 0);
    auto *tables = objects->topLevelItem(0)->child(1)->child(1);
    int orderIndex = -1;
    for (int i = 0; i < tables->childCount(); ++i)
        if (tables->child(i)->text(0) == "orders") orderIndex = i;
    QVERIFY(orderIndex > 0);
    objects->setCurrentItem(tables->child(orderIndex));
    dictionaryDialog->findChild<QToolButton *>("dictionaryMoveUp")->click();
    QCOMPARE(tables->child(orderIndex-1)->text(0), QString("orders"));
    next->click();
    dictionaryDialog->findChild<QToolButton *>("dictionaryTheme4")->click();
    next->click();
    auto *title = dictionaryDialog->findChild<QLineEdit *>("dictionaryTitle");
    QVERIFY(title->isVisible());
    title->setText("测试字典标题");
    const auto presetAction = [&](const char* button, const QString& label) -> QAction* {
        const auto commands = dictionaryDialog->findChild<QToolButton *>(button)->menu()->actions();
        for (auto* action : commands) if (action->text() == label) return action;
        return nullptr;
    };
    const auto runPresetDialog = [&](QAction* action,bool saving) {
        QVERIFY(action);
        QTimer respond;
        connect(&respond,&QTimer::timeout,dictionaryDialog,[&] {
            auto* prompt = dictionaryDialog->findChild<QInputDialog *>();
            if (!prompt || !prompt->isVisible()) return;
            if (saving) prompt->setTextValue("测试方案");
            prompt->accept();
        });
        respond.start(25);
        action->trigger();
    };
    runPresetDialog(presetAction("dictionarySaveConfiguration","保存为本地方案"),true);
    const auto configPath = directory.filePath("dictionary-settings.json");
    const auto selectConfigurationFile = [&](QAction* action) {
        QVERIFY(action);
        QTimer reply;
        int attempts = 0;
        connect(&reply,&QTimer::timeout,dictionaryDialog,[&] {
            auto* picker = dictionaryDialog->findChild<QFileDialog *>();
            if (!picker || !picker->isVisible()) return;
            if (++attempts >= 100) { picker->reject(); return; }
            if (auto* name = picker->findChild<QLineEdit *>("fileNameEdit")) {
                name->setText(configPath);
                QMetaObject::invokeMethod(picker,"accept",Qt::DirectConnection);
            }
        });
        reply.start(25);
        action->trigger();
    };
    selectConfigurationFile(presetAction("dictionarySaveConfiguration","另存为配置文件"));
    QFile configFile(configPath);
    QVERIFY(configFile.open(QIODevice::ReadOnly));
    QCOMPARE(QJsonDocument::fromJson(configFile.readAll()).object()["format"].toString(),QString("quesail-dictionary"));
    configFile.close();
    selectConfigurationFile(presetAction("dictionaryLoadConfiguration","从配置文件加载"));
    QTRY_VERIFY(dictionaryDialog->findChild<QTreeWidget *>("dictionaryScopeTree")->isVisible());
    title->setText("临时修改");
    runPresetDialog(presetAction("dictionaryLoadConfiguration","选择本地方案"),false);
    QTRY_VERIFY(dictionaryDialog->findChild<QTreeWidget *>("dictionaryScopeTree")->isVisible());
    next->click();
    QTRY_VERIFY(objects->isVisible());
    QCOMPARE(objects->topLevelItem(0)->child(1)->child(1)->child(orderIndex-1)->text(0),QString("orders"));
    next->click();
    QVERIFY(dictionaryDialog->findChild<QToolButton *>("dictionaryTheme4")->isChecked());
    next->click();
    QCOMPARE(title->text(),QString("测试字典标题"));
    next->click();
    auto *dictionary = dictionaryDialog->findChild<QTextBrowser *>("dictionaryExportPreview");
    QTRY_VERIFY(dictionary->toPlainText().contains("orders"));
    QVERIFY(dictionary->toPlainText().contains("测试字典标题"));
    const auto verifyExport = [&](const char* buttonName, const char* extension, const QByteArray& header) {
        const auto path = directory.filePath(QString("dictionary.") + extension);
        auto *button = dictionaryDialog->findChild<QToolButton *>(buttonName);
        QVERIFY(button && button->isEnabled());
        QTimer selectPath;
        int attempts = 0;
        connect(&selectPath, &QTimer::timeout, dictionaryDialog, [&] {
            auto *picker = dictionaryDialog->findChild<QFileDialog *>();
            if (!picker || !picker->isVisible()) return;
            if (++attempts >= 100) { picker->reject(); return; }
            if (auto *name = picker->findChild<QLineEdit *>("fileNameEdit")) {
                name->setText(path);
                QMetaObject::invokeMethod(picker, "accept", Qt::DirectConnection);
            }
        });
        selectPath.start(25);
        button->click();
        selectPath.stop();
        QTRY_VERIFY(QFile::exists(path));
        QTRY_VERIFY(button->isEnabled());
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.read(header.size()), header);
    };
    verifyExport("dictionaryExportPdf", "pdf", "%PDF");
    verifyExport("dictionaryExportWord", "docx", "PK");
    verifyExport("dictionaryExportHtml", "html", "<!doctype html>");
    dictionaryDialog->close();

    {
        using namespace quesail;
        ConnectionProfile mysql;
        mysql.driver = DatabaseKind::MySQL;
        CatalogNode fixture;
        fixture.kind = "database";
        fixture.name = fixture.database = "workbench_dev";
        quesail::ui::ObjectDetailsDialog properties(mysql, fixture, &window);
        CatalogObjectDetails details;
        details.properties = {{"名称", fixture.name}, {"对象类型", "数据库"}, {"连接", "本地开发"},
                              {"数据库", fixture.name}, {"Schema", fixture.name}, {"SCHEMA_NAME", fixture.name},
                              {"DEFAULT_CHARACTER_SET_NAME", "utf8mb4"},
                              {"DEFAULT_COLLATION_NAME", "utf8mb4_unicode_ci"}};
        properties.showDetails(details);
        const auto* grid = properties.findChild<QTableView*>("objectPropertiesGrid");
        QVERIFY(grid);
        QCOMPARE(grid->model()->rowCount(), 4);
        QCOMPARE(grid->model()->index(2, 0).data().toString(), QString("默认字符集"));
        QCOMPARE(grid->model()->index(3, 1).data().toString(), QString("utf8mb4_unicode_ci"));
        if (const auto screenshots = qEnvironmentVariable("QUESAIL_DATABASE_DIALOG_PREVIEW_DIR"); !screenshots.isEmpty()) {
            properties.show();
            QApplication::processEvents();
            QVERIFY(properties.grab().save(QDir(screenshots).filePath("database-properties.png")));
        }
    }
    QVERIFY(invoke("contextEditDatabase"));
    QTRY_VERIFY(window.findChild<QSpinBox *>("databasePropertyVersion"));
    auto *version = window.findChild<QSpinBox *>("databasePropertyVersion");
    QTRY_VERIFY(version->isEnabled());
    auto *preview = window.findChild<QPlainTextEdit *>("databasePropertiesSql");
    auto *edit = window.findChild<QDialog *>("databasePropertiesEditor");
    QVERIFY(preview && edit);
    auto* save=edit->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save);
    QVERIFY(preview->toPlainText().isEmpty());
    QVERIFY(!save->isEnabled());
    QVERIFY(preview->width() > edit->width() * 0.8);
    const int originalVersion = version->value();
    version->setValue(17);
    QVERIFY(preview->toPlainText().contains("user_version = 17"));
    QVERIFY(save->isEnabled());
    const auto saveIcon = save->icon().pixmap(save->iconSize()).toImage();
    bool hasDarkStroke = false;
    for (int y = 0; y < saveIcon.height(); ++y)
        for (int x = 0; x < saveIcon.width(); ++x) {
            const auto color = saveIcon.pixelColor(x, y);
            hasDarkStroke |= color.alpha() > 127 && qGray(color.rgb()) < 150;
        }
    QVERIFY(hasDarkStroke);
    version->setValue(originalVersion);
    QVERIFY(!save->isEnabled());
    QVERIFY(preview->toPlainText().isEmpty());
    version->setValue(17);
    if (const auto screenshots = qEnvironmentVariable("QUESAIL_DATABASE_DIALOG_PREVIEW_DIR"); !screenshots.isEmpty()) {
        QApplication::processEvents();
        QVERIFY(edit->grab().save(QDir(screenshots).filePath("edit-database.png")));
    }
    save->click();
    QTRY_VERIFY(!window.findChild<QDialog *>("databasePropertiesEditor"));
    quesail::ConnectionProfile sqlite;
    sqlite.database = directory.filePath("sqlite-fixture.db");
    auto db = quesail::connectDatabase(sqlite);
    QCOMPARE(db->execute("PRAGMA user_version", {}, quesail::cancellation()).rows.value(0).value(0).toInt(), 17);
}

void UiTest::dictionaryCombinesScopesInSelectedOrder() {
    using namespace quesail;
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVector<ConnectionProfile> profiles;
    for (const auto& name : {QString("Fixture A"),QString("Fixture B")}) {
        ConnectionProfile profile;
        profile.name = profile.id = name;
        profile.database = dir.filePath(name + ".sqlite");
        { QFile file(profile.database); QVERIFY(file.open(QIODevice::WriteOnly)); }
        const auto table = profiles.isEmpty() ? "first_table" : "second_table";
        auto db = connectDatabase(profile);
        QVERIFY(db->execute(QString("CREATE TABLE ")+table+" (id INTEGER)",{},cancellation()).error.isEmpty());
        profiles.push_back(profile);
    }
    QWidget owner;
    owner.show();
    CatalogNode node;
    node.kind = "database";
    node.name = node.database = "main";
    ui::showDictionaryWizard(&owner,profiles,profiles[0].id,node,dir.filePath("presets.sqlite"),
        [&](const QString& id,const CatalogNode&) -> std::optional<ConnectionProfile> {
            for (const auto& profile : profiles) if (profile.id == id) return profile;
            return {};
        },[](const QString&) { return QVector<CatalogNode>{}; });
    auto* wizard = owner.findChild<QDialog*>("databaseDictionary");
    auto* scopes = wizard->findChild<QTreeWidget*>("dictionaryScopeTree");
    scopes->topLevelItem(0)->child(1)->child(0)->setCheckState(0,Qt::Checked);
    auto* next = wizard->findChild<QToolButton*>("dictionaryNext");
    next->click();
    auto* objects = wizard->findChild<QTreeWidget*>("dictionaryObjectTree");
    QTRY_COMPARE(objects->topLevelItemCount(),2);
    objects->setCurrentItem(objects->topLevelItem(1));
    wizard->findChild<QToolButton*>("dictionaryMoveUp")->click();
    next->click();
    next->click();
    next->click();
    auto* browser = wizard->findChild<QTextBrowser*>("dictionaryExportPreview");
    QTRY_VERIFY(browser->toPlainText().contains("first_table"));
    const auto text = browser->toPlainText();
    QVERIFY(text.contains("second_table"));
    QVERIFY(text.indexOf("second_table") < text.indexOf("first_table"));
}

void UiTest::databaseMenuRunsAndDumpsSqlFiles() {
    using namespace quesail;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    quesail::ConnectionProfile profile;
    profile.id = "owned-sql-files";
    profile.name = "SQL file fixture";
    profile.database = directory.filePath("fixture.sqlite");
    { QFile file(profile.database); QVERIFY(file.open(QIODevice::WriteOnly)); }
    const auto targetProfile = [](DatabaseKind driver, const QString& id) {
        ConnectionProfile target;
        target.driver = driver;
        target.id = id;
        target.name = id;
        return target;
    };
    auto mysql = targetProfile(DatabaseKind::MySQL, "sql-file-mysql");
    auto postgres = targetProfile(DatabaseKind::PostgreSQL, "sql-file-postgres");
    auto oracle = targetProfile(DatabaseKind::Oracle, "sql-file-oracle");
    quesail::ProfileStore(quesail::localStorePath(directory.path())).save({profile, mysql, postgres, oracle});
    const auto script = directory.filePath("setup.sql");
    { QFile file(script); QVERIFY(file.open(QIODevice::WriteOnly));
      QVERIFY(file.write("CREATE TABLE menu_fixture (value TEXT);\n"
                         "INSERT INTO menu_fixture VALUES ('owned-marker');\n") > 0); }
    const auto brokenScript = directory.filePath("broken.sql");
    { QFile file(brokenScript); QVERIFY(file.open(QIODevice::WriteOnly));
      QVERIFY(file.write("SELECT * FROM missing_script_table;\n") > 0); }

    MainWindow window(withSqliteFixture(directory.path()));
    window.show();
    auto *navigation = window.findChild<NavigationPane *>("navigationPane");
    auto *root = navigation->connectionItem(profile.id);
    QVERIFY(root);
    root->setExpanded(true);
    QTRY_COMPARE(root->childCount(), 1);
    QMenu menu;
    navigation->populateContextMenu(&menu, root->child(0));

    QString selectedPath;
    bool confirmScript = false;
    int dialogTicks = 0;
    QTimer respond;
    connect(&respond, &QTimer::timeout, &window, [&] {
        auto *modal = QApplication::activeModalWidget();
        if (!modal) modal = window.findChild<QFileDialog *>();
        if (auto *picker = qobject_cast<QFileDialog *>(modal); picker && picker->isVisible()) {
            if (++dialogTicks >= 100) { picker->reject(); return; }
            if (auto *name = picker->findChild<QLineEdit *>("fileNameEdit")) {
                name->setText(selectedPath);
                QMetaObject::invokeMethod(picker, "accept", Qt::DirectConnection);
            }
        } else if (auto *question = qobject_cast<quesail::ui::MessageDialog *>(modal)) {
            if (confirmScript && question->button(QMessageBox::Yes)) {
                confirmScript = false;
                question->button(QMessageBox::Yes)->click();
            }
        }
    });
    auto *run = menu.findChild<QAction *>("contextRunDatabaseSqlFile");
    QVERIFY(run && run->isEnabled() && !run->icon().isNull());
    auto* tasks = window.findChild<BackgroundTasks*>("backgroundTasks");
    QVERIFY(tasks);
    const auto gate = cancellation();
    const auto blocker = tasks->submit({"Hold test", {}, QFileInfo(profile.database).canonicalFilePath(), {}},
        [gate](const TaskContext& context) {
            while (!gate->load() && !context.cancel->load()) QThread::msleep(4);
            return TaskResult{};
        });
    QVERIFY(!blocker.isEmpty());
    run->trigger();
    QTRY_VERIFY(window.findChild<QDialog*>("sqlFileTaskDialog"));
    auto* runner = window.findChild<QDialog*>("sqlFileTaskDialog");
    QVERIFY(runner->isVisible());
    QVERIFY(!runner->isModal());
    auto* connection = runner->findChild<QComboBox*>("sqlTaskConnection");
    auto* database = runner->findChild<QComboBox*>("sqlTaskDatabase");
    auto* schema = runner->findChild<QComboBox*>("sqlTaskSchema");
    QVERIFY(connection && database && schema);
    QVERIFY(!database->isVisible() && !schema->isVisible());
    connection->setCurrentIndex(connection->findData(mysql.id));
    QVERIFY(database->isVisible() && !schema->isVisible());
    connection->setCurrentIndex(connection->findData(postgres.id));
    QVERIFY(database->isVisible() && schema->isVisible());
    connection->setCurrentIndex(connection->findData(oracle.id));
    QVERIFY(!database->isVisible() && schema->isVisible());
    connection->setCurrentIndex(connection->findData(profile.id));
    auto* browse = runner->findChild<QPushButton*>("browseSqlTaskFiles");
    auto* files = runner->findChild<QTableWidget*>("sqlTaskFiles");
    auto* start = runner->findChild<QPushButton*>("executeSqlFiles");
    QVERIFY(browse && files && start);
    const auto cancelPicker = [&] {
        browse->click();
        QPointer<QFileDialog> picker = runner->findChild<QFileDialog*>("sqlTaskFilePicker");
        QVERIFY(picker && picker->isVisible());
        QTest::keyClick(picker, Qt::Key_Escape);
        QTRY_VERIFY(!picker);
        QVERIFY(runner->isVisible() && browse->isEnabled());
    };
    cancelPicker();
    QCOMPARE(files->rowCount(), 0);
    QVERIFY(!start->isEnabled());
    selectedPath = script;
    confirmScript = true;
    respond.start(25);
    browse->click();
    QTRY_COMPARE(files->rowCount(), 1);
    QCOMPARE(files->item(0, 0)->data(Qt::UserRole).toString(), script);
    QCOMPARE(files->columnCount(), 4); QCOMPARE(files->item(0, 1)->text(), QLocale().formattedDataSize(QFileInfo(script).size())); QCOMPARE(files->item(0, 2)->text(), QStringLiteral("UTF-8")); if (auto* enc = runner->findChild<QComboBox*>("sqlTaskEncoding")) { enc->setCurrentIndex(enc->findData(int(ScriptEncoding::Gb18030))); QCOMPARE(files->item(0, 2)->text(), QStringLiteral("GB18030")); enc->setCurrentIndex(0); }
    respond.stop();
    cancelPicker();
    QCOMPARE(files->rowCount(), 1);
    QVERIFY(start->isEnabled());
    respond.start(25);
    if (!qEnvironmentVariableIsEmpty("QUESAIL_SQL_FILE_SCREENSHOT"))
        QVERIFY(runner->grab().save(qEnvironmentVariable("QUESAIL_SQL_FILE_SCREENSHOT")));
    start->click();
    QVERIFY(!confirmScript);
    const auto taskId = tasks->history().value(0).id;
    QVERIFY(!taskId.isEmpty() && taskId != blocker);
    QCOMPARE(tasks->info(taskId)->state, TaskState::Queued);
    auto* progress = window.findChild<QDialog*>("sqlFileProgressDialog");
    QVERIFY(progress && progress->isVisible() && !runner->isVisible());
    progress->findChild<QPushButton*>("backToSqlTaskFiles")->click();
    QVERIFY(runner->isVisible() && !progress->isVisible());
    QCOMPARE(files->item(0, 0)->data(Qt::UserRole).toString(), script);
    QCOMPARE(tasks->info(taskId)->state, TaskState::Queued);
    window.findChild<QPushButton*>("taskCenterButton")->click();
    auto* taskList = window.findChild<QTableView*>("backgroundTaskList");
    QVERIFY(taskList && taskList->isVisible());
    taskList->selectRow(0);
    auto* restoreTask = window.findChild<QPushButton*>("restoreTaskWindow");
    QVERIFY(restoreTask->isEnabled());
    restoreTask->click();
    QVERIFY(progress->isVisible());
    progress->findChild<QPushButton*>("hideSqlFileTask")->click();
    gate->store(true);
    QTRY_COMPARE(tasks->info(taskId)->state, TaskState::Succeeded);
    QVERIFY(!progress->isVisible());
    QVERIFY(restoreTask->isEnabled());
    if (!qEnvironmentVariableIsEmpty("QUESAIL_SQL_TASK_CENTER_SCREENSHOT"))
        QVERIFY(taskList->window()->grab().save(qEnvironmentVariable("QUESAIL_SQL_TASK_CENTER_SCREENSHOT")));
    if (auto* tabs = window.findChild<QTabWidget*>("queryTabs")) if (auto* p = window.findChild<QWidget*>("taskCenter")) emit tabs->tabCloseRequested(tabs->indexOf(p));
    auto db = quesail::connectDatabase(profile);
    const auto rows = db->execute("SELECT value FROM menu_fixture", {}, quesail::cancellation()).rows;
    QCOMPARE(rows.value(0).value(0).toString(), QString("owned-marker"));

    files->selectRow(0);
    runner->findChild<QPushButton*>("removeSqlTaskFile")->click();
    selectedPath = brokenScript;
    dialogTicks = 0;
    browse->click();
    QTRY_COMPARE(files->rowCount(), 1);
    confirmScript = true;
    start->click();
    const auto failedId = tasks->history().value(0).id;
    QVERIFY(failedId != taskId);
    QTRY_COMPARE(tasks->info(failedId)->state, TaskState::Failed);
    QDialog* failed = nullptr;
    for (auto* candidate : window.findChildren<QDialog*>("sqlFileProgressDialog"))
        if (candidate->isVisible()) failed = candidate;
    QVERIFY(failed && failed != progress);
    auto* failureDetail = failed->findChild<QPlainTextEdit*>("sqlFileTaskDetails");
    QVERIFY(failureDetail->toPlainText().contains("missing_script_table"));
    QCOMPARE(failureDetail->document()->lastBlock().begin().fragment().charFormat().foreground().color(), QColor("#8d3331"));
    failed->findChild<QPushButton*>("backToSqlTaskFiles")->click();
    QVERIFY(runner->isVisible());
    QCOMPARE(files->item(0, 0)->data(Qt::UserRole).toString(), brokenScript);

    const auto client = QStandardPaths::findExecutable("sqlite3");
    if (client.isEmpty()) return;
    for (const bool withData : {false, true}) {
        auto *action = menu.findChild<QAction *>(withData ? "dumpDatabaseWithData" : "dumpDatabaseSchemaOnly");
        QVERIFY(action && action->isEnabled());
        selectedPath = directory.filePath(withData ? "all.sql" : "schema.sql");
        dialogTicks = 0;
        action->trigger();
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(selectedPath), 10000);
        QFile file(selectedPath);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto sql = file.readAll();
        QVERIFY(sql.contains("CREATE TABLE menu_fixture"));
        QCOMPARE(sql.contains("owned-marker"), withData);
        auto restored = profile;
        restored.database = selectedPath + ".sqlite";
        QProcess restore;
        restore.setStandardInputFile(selectedPath);
        restore.start(client, {"-batch", "-bail", "-init", QProcess::nullDevice(), restored.database});
        QVERIFY(restore.waitForFinished(5000));
        QCOMPARE(restore.exitCode(), 0);
        const auto restoredRows = quesail::connectDatabase(restored)->execute(
            "SELECT value FROM menu_fixture", {}, quesail::cancellation()).rows;
        QCOMPARE(restoredRows.size(), withData ? 1 : 0);
    }
}

void UiTest::namespacePickersFollowSystemObjectVisibility_data() {
    QTest::addColumn<bool>("highGo");
    QTest::newRow("postgresql") << false;
    QTest::newRow("highgo") << true;
}

void UiTest::namespacePickersFollowSystemObjectVisibility() {
    using namespace quesail;
    QFETCH(bool, highGo);
    const QString systemSchema = highGo ? "dbms_output" : "pg_catalog";
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    ConnectionProfile profile;
    profile.id = "owned-pg";
    profile.name = "Owned picker fixture";
    profile.driver = highGo ? DatabaseKind::HighGo : DatabaseKind::PostgreSQL;
    profile.database = "business";
    ProfileStore(localStorePath(directory.path())).saveWorkspace({{profile}, {}});
    struct DraftPage final : WorkspacePane {
        QString schema;
        QJsonObject sessionState() const override {
            return {{"kind", "query"}, {"profileId", "owned-pg"}, {"database", "business"},
                    {"schema", schema}, {"sql", "SELECT 1"}};
        }
    };
    {
        QMainWindow holder;
        QTabWidget tabs;
        auto *draft = new DraftPage;
        draft->schema = systemSchema;
        tabs.addTab(draft, "Owned query");
        WorkspaceSessionStore(directory.path()).save(holder, tabs, true);
    }

    MainWindow window(directory.path(), nullptr, nullptr, false);
    window.show();
    auto *navigation = window.findChild<NavigationPane *>("navigationPane");
    auto *pane = window.findChild<QueryPane *>();
    auto *preferences = window.findChild<QAction *>("applicationSettingsAction");
    QVERIFY(navigation && pane && preferences);
    QCOMPARE(preferences->text(), QString("首选项"));
    QCOMPARE(preferences->menuRole(), QAction::PreferencesRole);
    QCOMPARE(pane->profileId, profile.id);
    QCOMPARE(pane->schema, systemSchema);

    CatalogResult databases;
    databases.nodes = {{"database", "business", "business"},
                       {"database", "template1", "template1"}};
    CatalogResult schemas;
    schemas.nodes = {{"schema", "public", "business", "public"},
                     {"schema", systemSchema, "business", systemSchema}};
    const auto publishCatalog = [&] {
        navigation->catalogLoaded(profile.id, {"connection"}, databases);
        navigation->catalogLoaded(profile.id, {"database", "business", "business"}, schemas);
    };
    const auto showSystemObjects = [&](bool enabled) {
        QTimer::singleShot(0, &window, [&] {
            auto *dialog = window.findChild<QDialog *>("applicationSettings");
            QVERIFY(dialog);
            auto *toggle = dialog->findChild<QAbstractButton *>("settingsNavigationShowSystemObjects");
            auto *buttons = dialog->findChild<QDialogButtonBox *>();
            if (!toggle || !buttons || !buttons->button(QDialogButtonBox::Save)) {
                dialog->reject();
                QFAIL("Missing object navigation preference");
            }
            toggle->setChecked(enabled);
            buttons->button(QDialogButtonBox::Save)->click();
        });
        preferences->trigger();
    };
    publishCatalog();
    QVERIFY(pane->databaseContext->findText("template1") >= 0);
    QVERIFY(pane->schemaContext->findData(systemSchema) >= 0);

    showSystemObjects(false);
    publishCatalog();
    QCOMPARE(pane->databaseContext->findText("template1"), -1);
    QVERIFY(pane->databaseContext->findData("business") >= 0);
    QCOMPARE(pane->schemaContext->findText(systemSchema), -1);
    QVERIFY(pane->schemaContext->findData("public") >= 0);
    QCOMPARE(pane->schemaContext->currentText(), systemSchema);
    QCOMPARE(pane->schema, systemSchema);

    showSystemObjects(true);
    QVERIFY(pane->databaseContext->findData("template1") >= 0);
    QVERIFY(pane->schemaContext->findData(systemSchema) >= 0);
}

void UiTest::connectionManagementRowsStayAtBottomAfterCatalogRefresh() {
    using namespace quesail;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    ConnectionProfile profile;
    profile.id = "owned-ordering";
    profile.name = "Owned catalog ordering fixture";
    profile.database = quesail::test::sqliteFixture(directory.path());
    ProfileStore(localStorePath(directory.path())).saveWorkspace({{profile}, {}});
    MainWindow window(directory.path(), nullptr, nullptr, false);
    auto* navigation = window.findChild<NavigationPane*>("navigationPane");
    auto* service = window.findChild<QueryService*>();
    QVERIFY(navigation && service);
    auto* root = navigation->connectionItem(profile.id);
    QVERIFY(root);
    const auto request = root->data(0, Qt::UserRole + 4).toString();
    QVERIFY(!request.isEmpty());

    const auto node = [](const QString& kind, const QString& name) {
        CatalogNode value;
        value.kind = kind;
        value.name = name;
        if (kind == "database") value.database = name;
        if (kind == "schema") value.schema = name;
        return value;
    };
    const auto names = [&] {
        QStringList result;
        for (int i = 0; i < root->childCount(); ++i)
            result << root->child(i)->text(0);
        return result;
    };
    const auto submitCatalog = [&](const QVector<CatalogNode>& nodes) {
        navigation->expandCatalog(root, true);
        QVERIFY(service->catalogBusy());
        // Deliver the test catalog while the owned SQLite catalog read is in flight.
        CatalogResult result;
        result.nodes = nodes;
        service->catalogCompleted(request, result);
        QTRY_VERIFY(!service->catalogBusy());
    };

    const auto accounts = node("serverAccounts", "用户与权限");
    const auto tablespaces = node("tablespaces", "表空间");
    const auto first = node("database", "first");
    submitCatalog({tablespaces, first, accounts});
    QCOMPARE(names(), (QStringList{"first", "用户与权限", "表空间"}));
    const auto accountIndex = navigation->indexFor(root->child(1));
    const auto tablespaceIndex = navigation->indexFor(root->child(2));

    const auto second = node("database", "second");
    const auto schema = node("schema", "example_schema");
    submitCatalog({first, second, accounts, tablespaces, schema});
    QCOMPARE(names(), (QStringList{"first", "second", "example_schema", "用户与权限", "表空间"}));
    QCOMPARE(navigation->indexFor(root->child(3)), accountIndex);
    QCOMPARE(navigation->indexFor(root->child(4)), tablespaceIndex);
}

void UiTest::catalogCompletionWaitsForAnOpenNavigationMenu() {
    QTemporaryDir directory;
    MainWindow window(withSqliteFixture(directory.path()));
    window.show();
    auto* tree=window.findChild<QTreeWidget*>("connectionTree");
    auto* service=window.findChild<quesail::QueryService*>();
    auto* navigation=window.findChild<NavigationPane*>("navigationPane");
    QVERIFY(tree && service && navigation);
    auto* root=tree->topLevelItem(0);
    root->setExpanded(true);
    QTRY_VERIFY(root->childCount()>0);
    auto* database=root->child(0);
    database->setExpanded(true);
    QTRY_VERIFY(database->childCount()>0);
    auto* folder=database->child(0);
    folder->setExpanded(true);
    QTRY_VERIFY(folder->childCount()>0);
    auto* table=folder->child(folder->childCount()-1);
    QCOMPARE(table->data(0,Qt::UserRole+2).value<quesail::CatalogNode>().kind,QString("table"));
    QCOMPARE(table->text(0), QString("orders"));
    const auto request=folder->data(0,Qt::UserRole+4).toString();
    QVERIFY(!request.isEmpty());
    const QPersistentModelIndex selected=tree->indexFromItem(table);
    tree->scrollToItem(table);
    {
        quesail::ConnectionProfile fixture;
        fixture.database = directory.filePath("sqlite-fixture.db");
        auto db = quesail::connectDatabase(fixture);
        const auto dropped = db->execute("DROP TABLE orders", {}, quesail::cancellation());
        QVERIFY2(dropped.error.isEmpty(), qPrintable(dropped.error));
    }
    bool menuPreservedNode=false;
    QPointer<QMenu> openMenu;
    connect(service, &quesail::QueryService::catalogCompleted, &window,
            [&](const QString &id, const quesail::CatalogResult &result) {
        if (id != request || !openMenu)
            return;
        menuPreservedNode = result.error.isEmpty() && selected.isValid();
        openMenu->close();
    });
    QTimer::singleShot(20,&window,[&] {
        openMenu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        if (!openMenu) return;
        QTimer::singleShot(3000, openMenu.data(), &QWidget::close);
        navigation->expandCatalog(folder, true);
    });
    QMetaObject::invokeMethod(tree,"customContextMenuRequested",Qt::DirectConnection,
                              Q_ARG(QPoint,tree->visualItemRect(table).center()));
    QVERIFY(menuPreservedNode);
    QTRY_VERIFY(!selected.isValid());
}

void UiTest::contextMenusAndOpenDatabaseAndCompactTabs() {
    QTemporaryDir directory;MainWindow window(withSqliteFixture(directory.path()));window.show();
    auto* tree=window.findChild<QTreeWidget*>("connectionTree");auto* connection=tree->topLevelItem(0);connection->setExpanded(true);
    QTRY_COMPARE_WITH_TIMEOUT(connection->childCount(),1,3000);auto* database=connection->child(0);
    bool dbMenuChecked=false, queryHasIcon=false;
    QTimer::singleShot(20,&window,[&] {
        auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;
        QStringList labels;for(auto* a:menu->actions())labels<<a->text();
        QVERIFY(!labels.contains("新建连接") && !labels.contains("删除连接") && !labels.contains("打开数据库") && !labels.contains("关闭数据库"));
        for(auto* a:menu->actions())if(a->text()=="新建查询"){queryHasIcon = a->isIconVisibleInMenu() && !a->icon().pixmap(16, 16).isNull();break;}
        dbMenuChecked=true;menu->close();
    });
    QMetaObject::invokeMethod(tree,"customContextMenuRequested",Qt::DirectConnection,Q_ARG(QPoint,tree->visualItemRect(database).center()));
    QVERIFY(dbMenuChecked);QVERIFY(queryHasIcon);database->setExpanded(true);
    QTRY_COMPARE_WITH_TIMEOUT(database->childCount(),5,3000);QVERIFY(database->isExpanded());
    auto* tables=database->child(0);tables->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(tables->childCount(),2,3000);
    auto* table=tables->child(0);tree->scrollToItem(table);bool checked=false, submenuHasIcon=false;
    QTimer::singleShot(20,&window,[&]{
        auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;
        QStringList labels;
        for (auto* action : menu->actions()) {
            labels << action->text();
            if (action->text() != "生成 SQL" || !action->menu()) continue;
            const auto children = action->menu()->actions();
            submenuHasIcon = !action->icon().pixmap(16, 16).isNull() &&
                !children.isEmpty() && std::all_of(children.cbegin(), children.cend(), [](QAction* child) {
                    return child->isSeparator() || !child->icon().pixmap(16, 16).isNull();
                });
        }
        checked = labels.contains("打开表") && !labels.contains("新建连接") && !labels.contains("删除连接");
        menu->close();
    });
    QMetaObject::invokeMethod(tree,"customContextMenuRequested",Qt::DirectConnection,Q_ARG(QPoint,tree->visualItemRect(table).center()));QVERIFY(checked);QVERIFY(submenuHasIcon);
    QVERIFY(window.findChild<QToolButton*>("addConnection")->isEnabled());QVERIFY(!window.findChild<QToolButton*>("removeConnection")->isEnabled());
    auto* tabs=window.findChild<QTabWidget*>("queryTabs");QVERIFY(!tabs->tabBar()->expanding());QVERIFY(tabs->tabBar()->height()<=36);
    auto* tabTools = tabs->cornerWidget(Qt::TopRightCorner);
    QVERIFY(tabTools && tabTools->findChild<QToolButton*>("workspaceTabPicker"));
    auto* createTab = tabTools->findChild<QToolButton*>("workspaceNewTab");
    QVERIFY(createTab);
    QCOMPARE(tabs->count(), 1); QTest::mouseClick(createTab, Qt::LeftButton);
    QCOMPARE(tabs->count(), 2);
    tabs->setCurrentIndex(0);
    auto* close = tabs->tabBar()->tabButton(0, QTabBar::RightSide);
    QVERIFY(close);
    QTRY_VERIFY(close->isVisible());
    QTest::mouseClick(close, Qt::LeftButton);
    QTRY_COMPARE(tabs->count(), 1);
    tree->scrollToItem(database);bool closedMenuChecked=false, stillHasOpenOrClose=false;
    QTimer::singleShot(20,&window,[&]{auto* menu=qobject_cast<QMenu*>(QApplication::activePopupWidget());if(!menu)return;for(auto* a:menu->actions())if(a->text()=="打开数据库"||a->text()=="关闭数据库")stillHasOpenOrClose=true;closedMenuChecked=true;menu->close();});
    QMetaObject::invokeMethod(tree,"customContextMenuRequested",Qt::DirectConnection,Q_ARG(QPoint,tree->visualItemRect(database).center()));QVERIFY(closedMenuChecked);QVERIFY(!stillHasOpenOrClose);QCOMPARE(database->childCount(),5);
}

void UiTest::queryTabsRestoreWithoutExecutingSql() {
    QTemporaryDir directory;
    {MainWindow window(withSqliteFixture(directory.path()));window.show();auto* editor=window.findChild<SqlEditor*>();editor->setPlainText("SELECT 'saved work';");QVERIFY(window.close());}
    MainWindow restored(withSqliteFixture(directory.path()));QVERIFY(restored.restoredSession());auto* tabs=restored.findChild<QTabWidget*>("queryTabs");auto* editor=tabs->currentWidget()->findChild<SqlEditor*>();QCOMPARE(editor->toPlainText(),QString("SELECT 'saved work';"));
    QVERIFY(!tabs->tabIcon(tabs->currentIndex()).isNull());
    QVERIFY(!tabs->currentWidget()->findChild<QToolButton*>("runQuery")->icon().isNull());
    auto* table=restored.findChild<QTableView*>("resultTable");QCOMPARE(table->model()->rowCount(),0);
}

void UiTest::freshTableAndSourceDraftsHaveNoChanges() {
    using namespace quesail;
    QTemporaryDir directory;
    MainWindow window(withSqliteFixture(directory.path()));
    window.show();
    auto* tree = window.findChild<QTreeWidget*>("connectionTree");
    auto* tabs = window.findChild<QTabWidget*>("queryTabs");
    auto* root = tree->topLevelItem(0);
    root->setExpanded(true);
    QTRY_VERIFY(root->childCount()>0);
    auto* database = root->child(0);
    database->setExpanded(true);
    QTRY_VERIFY(database->childCount()>0);
    tree->setCurrentItem(database);
    auto* create = window.findChild<QAction*>("menuNewTable");
    QVERIFY(create && create->isEnabled());
    create->trigger();
    auto* table = dynamic_cast<TablePane*>(tabs->currentWidget());
    QVERIFY(table);
    QTRY_VERIFY(table->name->hasFocus());
    QVERIFY(!table->dirty());
    QVERIFY(!table->tabTitle().endsWith('*'));
    QPointer<TablePane> fresh(table);
    QTimer dismissUnexpectedPrompt;
    connect(&dismissUnexpectedPrompt, &QTimer::timeout, &window, [] {
        if (auto* dialog=qobject_cast<QDialog*>(QApplication::activeModalWidget())) dialog->reject();
    });
    dismissUnexpectedPrompt.start(50);
    emit tabs->tabCloseRequested(tabs->currentIndex());
    QTRY_VERIFY(!fresh);
    dismissUnexpectedPrompt.stop();

    ConnectionProfile profile;
    profile.driver=DatabaseKind::MySQL;
    CatalogNode object;
    object.kind="view";
    object.database="owned";
    SourcePane source(profile, object, false);
    QVERIFY(!source.dirty());
    source.name->setText("owned_view");
    QVERIFY(source.dirty());

    TableColumnModel columns(DatabaseKind::MySQL);
    columns.resetColumns({{.name="label",.type="VARCHAR(255)"},{.name="amount",.type="DECIMAL(12,2)"}});
    auto scale=columns.index(0,12);
    QVERIFY(!(columns.flags(scale)&Qt::ItemIsEditable));
    QVERIFY(!columns.setData(scale,"34",Qt::EditRole));
    QVERIFY(columns.setData(columns.index(0,11),"2000",Qt::EditRole));
    QCOMPARE(columns.columns[0].type,QString("VARCHAR(2000)"));
    QVERIFY(columns.setData(columns.index(1,12),"4",Qt::EditRole));
    QCOMPARE(columns.columns[1].type,QString("DECIMAL(12,4)"));
}

void UiTest::sqlServerPersistedIsADisplayLabelOnly() {
    using namespace quesail;
    TableColumnModel columns(DatabaseKind::SQLServer);
    TableColumn computed;
    computed.name = "balance";
    computed.type = "int";
    computed.generatedExpression = "[gross]-[tax]";
    computed.generation = "STORED";
    computed.protectedReason = "computed";
    columns.resetColumns({computed});
    QCOMPARE(columns.index(0,10).data().toString(),QString("PERSISTED"));
    QCOMPARE(columns.index(0,10).data(Qt::EditRole).toString(),QString("STORED"));
    QVERIFY(columns.index(0,5).data().toString().contains("[gross]-[tax]"));
    QVERIFY(columns.index(0,5).data().toString().contains("PERSISTED"));
    QVERIFY(!(columns.flags(columns.index(0,10)) & Qt::ItemIsEditable));
    computed.generation = "VIRTUAL";
    columns.resetColumns({computed});
    QVERIFY(!columns.index(0,5).data().toString().contains("PERSISTED"));
    computed.generation = "STORED";
    TableColumnModel mysql(DatabaseKind::MySQL);
    mysql.resetColumns({computed});
    QCOMPARE(mysql.index(0,10).data().toString(),QString("STORED"));
}

void UiTest::chineseInputKeepsSqlLineSpacing() {
    SqlEditor editor;
    editor.setPlainText("SELECT 1\nSELECT 2\nSELECT 3");
    editor.resize(700,400);
    editor.show();
    auto* layout=editor.document()->documentLayout();
    const auto block=editor.document()->firstBlock();
    const auto height=layout->blockBoundingRect(block).height();
    editor.moveCursor(QTextCursor::StartOfLine);
    QInputMethodEvent preedit("中文输入",{});
    QApplication::sendEvent(&editor,&preedit);
    QCOMPARE(layout->blockBoundingRect(block).height(),height);
    QInputMethodEvent commit;
    commit.setCommitString("中文输入");
    QApplication::sendEvent(&editor,&commit);
    QVERIFY(editor.toPlainText().contains("中文输入"));
    QCOMPARE(layout->blockBoundingRect(block).height(),height);
}

void UiTest::tableDesignerPrimaryKeyOrderIsIndependentOfColumnOrder() {
    using namespace quesail;
    TableColumnModel model(DatabaseKind::SQLite);
    model.resetColumns({{.name="a", .type="INTEGER"},
                        {.name="b", .type="INTEGER"},
                        {.name="c", .type="INTEGER"}});
    QVERIFY(model.setData(model.index(2, 3), Qt::Checked, Qt::CheckStateRole));
    QVERIFY(model.setData(model.index(0, 3), Qt::Checked, Qt::CheckStateRole));
    QCOMPARE(model.index(2, 3).data().toInt(), 1);
    QCOMPARE(model.index(0, 3).data().toInt(), 2);
    model.movePrimaryKey(0, -1);
    QCOMPARE(model.index(0, 3).data().toInt(), 1);
    QCOMPARE(model.index(2, 3).data().toInt(), 2);
    model.removeColumn(0);
    QCOMPARE(model.index(1, 3).data().toInt(), 1);
    QVERIFY(model.setData(model.index(0, 3), Qt::Checked, Qt::CheckStateRole));
    ConnectionProfile profile;
    profile.driver = DatabaseKind::SQLite;
    TableDefinition draft;
    draft.node.object = "owned_key_order";
    draft.columns = model.columns;
    QVERIFY(createTableSql(profile, draft).contains("PRIMARY KEY (\"c\", \"b\")"));
}

void UiTest::damengQueryAndTableDesignerUseSchema() {
    using namespace quesail;
    QTemporaryDir directory;
    ConnectionProfile profile;
    profile.id = "owned-dameng";
    profile.name = "Fixture DM8";
    profile.driver = DatabaseKind::Dameng;
    ProfileStore(localStorePath(directory.path())).save({profile});
    MainWindow window(withSqliteFixture(directory.path()));
    window.show();
    auto* pane = qobject_cast<QueryPane*>(window.findChild<QTabWidget*>("queryTabs")->currentWidget());
    QVERIFY(pane);
    const auto connection = pane->connection->findData(profile.id);
    QVERIFY(connection >= 0);
    pane->connection->setCurrentIndex(connection);
    QVERIFY(pane->databaseContext->isHidden());
    QVERIFY(!pane->schemaContext->isHidden());
    QVERIFY(pane->schemaContext->isEnabled());
    pane->schemaContext->setEditText("OWNED_SCHEMA");
    QVERIFY(QMetaObject::invokeMethod(pane->schemaContext->lineEdit(), "editingFinished"));
    QCOMPARE(pane->schema, QString("OWNED_SCHEMA"));
    QVERIFY(pane->database.isEmpty());
    QCOMPARE(window.findChild<QueryService*>()->sessionCount(), 0);
    pane->connection->setCurrentIndex(pane->connection->findData("sqlite-fixture"));
    QVERIFY(!pane->databaseContext->isHidden());

    CatalogNode node;
    node.kind = "table";
    node.schema = "OWNED_SCHEMA";
    TablePane designer(profile, node, false);
    designer.name->setText("OWNED_TABLE");
    designer.setSchemaChoices({"OWNED_SCHEMA","SECOND_SCHEMA"});
    auto* schema = designer.findChild<QComboBox*>("tableCreateSchema");
    QVERIFY(schema);
    QCOMPARE(schema->currentText(), QString("OWNED_SCHEMA"));
    schema->setEditText("SECOND_SCHEMA");
    QCOMPARE(designer.sessionState()["schema"].toString(), QString("SECOND_SCHEMA"));
    QCOMPARE(designer.definition().node.schema, QString("SECOND_SCHEMA"));
    const auto* fields = designer.findChild<QTableView*>("tableFields");
    QVERIFY(fields && !fields->isColumnHidden(6));
    for (const auto kind : {TableObjectKind::Index, TableObjectKind::Check,
                            TableObjectKind::ForeignKey, TableObjectKind::Trigger}) {
        designer.focusObject(tableObjectKindKey(kind), {}, 1);
        QVERIFY(designer.sections->isTabVisible(designer.sections->currentIndex()));
        auto* grid = designer.findChild<QTableView*>("table_" + tableObjectKindKey(kind));
        QVERIFY(grid);
        QCOMPARE(grid->model()->rowCount(), 1);
        if (kind == TableObjectKind::Index) {
            auto* model = grid->model();
            QVERIFY(model->setData(model->index(0, 7), Qt::Checked, Qt::CheckStateRole));
            QCOMPARE(model->data(model->index(0, 2), Qt::CheckStateRole).toInt(), int(Qt::Checked));
        }
    }
    const auto* trigger = designer.findChild<SqlEditor*>("tableTriggerSql");
    QVERIFY(trigger && trigger->toPlainText().contains("CREATE OR REPLACE TRIGGER"));
}

void UiTest::damengAndSqlDialectsEnableFormatConvertAndAst() {
    using namespace quesail;
    QTemporaryDir directory;
    ConnectionProfile dm;
    dm.id = "owned-dameng-tools";
    dm.name = "Fixture DM8 Tools";
    dm.driver = DatabaseKind::Dameng;

    ConnectionProfile influx;
    influx.id = "owned-influx3-tools";
    influx.name = "Fixture InfluxDB 3";
    influx.driver = DatabaseKind::InfluxDb3;

    ConnectionProfile cassandra;
    cassandra.id = "owned-cassandra-tools";
    cassandra.name = "Fixture Cassandra";
    cassandra.driver = DatabaseKind::Cassandra;

    ConnectionProfile redis;
    redis.id = "owned-redis-tools";
    redis.name = "Fixture Redis";
    redis.driver = DatabaseKind::Redis;

    ProfileStore(localStorePath(directory.path())).save({dm, influx, cassandra, redis});
    MainWindow window(withSqliteFixture(directory.path()));
    window.show();
    auto* pane = qobject_cast<QueryPane*>(window.findChild<QTabWidget*>("queryTabs")->currentWidget());
    QVERIFY(pane);

    const auto selectProfile = [&](const QString& id) {
        const int idx = pane->connection->findData(id);
        QVERIFY(idx >= 0);
        pane->connection->setCurrentIndex(idx);
    };

    QSignalSpy done(&window, &MainWindow::queryFinished);
    int expectedFinished = 0;
    struct DialectCheck {
        QString id;
        DatabaseKind kind;
        QString rawSql;
        QString expectedIdent;
    };
    const QVector<DialectCheck> checks{
        {dm.id, DatabaseKind::Dameng,
         QStringLiteral("select\n\n\n  \"id\"\nfrom \"test\".\"testddd\";"),
         QStringLiteral("testddd")},
        {influx.id, DatabaseKind::InfluxDb3,
         QStringLiteral("select\n\n\n  time, value\nfrom cpu;"),
         QStringLiteral("cpu")},
        {cassandra.id, DatabaseKind::Cassandra,
         QStringLiteral("select\n\n\n  id\nfrom users;"),
         QStringLiteral("users")},
    };

    for (const auto& check : checks) {
        selectProfile(check.id);
        QVERIFY(pane->format->isEnabled());
        QVERIFY(pane->conversion->isEnabled());
        QVERIFY(pane->parseAst->isEnabled());
        if (check.kind == DatabaseKind::Dameng || check.kind == DatabaseKind::InfluxDb3)
            QVERIFY(pane->optimize->isEnabled());

        pane->editor->setPlainText(check.rawSql);
        pane->format->click();
        QTRY_VERIFY_WITH_TIMEOUT(!pane->editor->property("sqlFormatting").toBool() &&
                                 !pane->editor->toPlainText().contains(QStringLiteral("\n\n\n")) &&
                                 pane->editor->toPlainText().contains(QStringLiteral("SELECT")) &&
                                 pane->editor->toPlainText().contains(QStringLiteral("FROM")) &&
                                 pane->editor->toPlainText().contains(check.expectedIdent),
                                 3000);

        pane->parseAst->click();
        ++expectedFinished;
        QTRY_COMPARE_WITH_TIMEOUT(done.count(), expectedFinished, 3000);
        QCOMPARE(pane->resultTabs->currentWidget(), pane->astView);
        pane->resultTabs->setCurrentWidget(pane->generatedSql->parentWidget());
        QVERIFY(pane->generatedSql->toPlainText().contains(QStringLiteral("SELECT")));
        QCOMPARE(window.findChild<QueryService*>()->sessionCount(), 0);

        bool conversionChecked = false;
        DatabaseKind selectedSourceKind = DatabaseKind::Unknown;
        int selectedSourceIndex = -1;
        QTimer::singleShot(0, &window, [&] {
            if (auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget())) {
                if (auto* sourceCombo = dialog->findChild<QComboBox*>(QStringLiteral("conversionSourceDialect"))) {
                    selectedSourceIndex = sourceCombo->currentIndex();
                    if (selectedSourceIndex >= 0) {
                        selectedSourceKind = sourceCombo->itemData(selectedSourceIndex, Qt::UserRole + 2).value<DatabaseKind>();
                        conversionChecked = true;
                    }
                }
                dialog->reject();
            }
        });
        pane->conversion->click();
        QVERIFY(conversionChecked);
        QVERIFY(selectedSourceIndex >= 0);
        QCOMPARE(selectedSourceKind, check.kind);
    }

    selectProfile(redis.id);
    QVERIFY(!pane->format->isEnabled());
    QVERIFY(!pane->conversion->isEnabled());
    QVERIFY(!pane->parseAst->isEnabled());
    QVERIFY(!pane->optimize->isEnabled());
}

void UiTest::newObjectSubmenuUsesObjectSpecificIcons() {
    using namespace quesail;
    using Icon = quesail::ui::QuickActionIcon;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    ConnectionProfile pg;
    pg.id = "owned-pg-new-object-icons";
    pg.name = "Owned PostgreSQL";
    pg.driver = DatabaseKind::PostgreSQL;
    pg.host = "127.0.0.1";
    pg.port = 1;
    pg.database = "owned";
    pg.credentialSource = CredentialSource::Passwordless;
    ProfileStore(localStorePath(directory.path())).save({pg});

    MainWindow window(withSqliteFixture(directory.path()));
    window.show();
    auto* nav = window.findChild<NavigationPane*>("navigationPane");
    QVERIFY(nav);

    QTreeWidgetItem item;
    CatalogNode schemaNode;
    schemaNode.kind = "schema";
    schemaNode.database = "owned";
    schemaNode.schema = "public";
    schemaNode.name = "public";
    item.setData(0, Qt::UserRole, pg.id);
    item.setData(0, Qt::UserRole + 2, QVariant::fromValue(schemaNode));

    QMenu menu;
    nav->populateContextMenu(&menu, &item);
    auto* submenu = menu.findChild<QMenu*>("contextNewSourceObjects");
    QVERIFY(submenu);

    const QImage addImg = quesail::ui::quickActionIcon(Icon::Add, false).pixmap(16, 16).toImage();
    const QMap<QString, Icon> expected{
        {QStringLiteral("view"), Icon::Views},
        {QStringLiteral("materializedView"), Icon::Views},
        {QStringLiteral("function"), Icon::Functions},
        {QStringLiteral("procedure"), Icon::Procedures},
        {QStringLiteral("trigger"), Icon::Automation},
        {QStringLiteral("sequence"), Icon::Sequence},
    };
    int checked = 0;
    for (auto it = expected.cbegin(); it != expected.cend(); ++it) {
        const QString targetKey = quesail::catalogObjectTypeName(it.key());
        QAction* matched = nullptr;
        for (auto* act : submenu->actions()) {
            if (act->property("i18nKey").toString() == targetKey || act->text() == quesail::trText(targetKey)) {
                matched = act;
                break;
            }
        }
        QVERIFY(matched);
        QVERIFY(!matched->icon().isNull());
        const QImage actualImg = matched->icon().pixmap(16, 16).toImage();
        const QImage expectedImg = quesail::ui::quickActionIcon(it.value(), false).pixmap(16, 16).toImage();
        QCOMPARE(actualImg, expectedImg);
        QVERIFY(actualImg != addImg);
        ++checked;
    }
    QCOMPARE(checked, expected.size());
}

void UiTest::tableDesignerOptionsShowIconsAndDistinguishWarningsFromStatus() {
    quesail::ConnectionProfile profile;
    profile.name = "本机 MySQL 测试";
    profile.driver = quesail::DatabaseKind::MySQL;
    quesail::CatalogNode node;
    node.database = "workbench_dev";
    TablePane pane(profile, node, false);
    pane.resize(1000, 540);
    pane.show();
    auto* options = pane.findChild<QWidget*>("tableOptionsPage");
    QVERIFY(options);
    pane.sections->setCurrentWidget(options);
    for (int index = 0; index < pane.sections->count(); ++index)
        QVERIFY(!pane.sections->tabIcon(index).isNull());
    auto* engine = pane.findChild<QLineEdit*>("tableOption_engine");
    auto* charset = pane.findChild<QLineEdit*>("tableOption_charset");
    QVERIFY(engine && charset && engine->isVisible() && charset->isVisible());
    QVERIFY(engine->isReadOnly() && charset->isReadOnly());
    auto* enginePicker=dynamic_cast<quesail::ui::ContextSelect*>(pane.findChild<QComboBox*>("tablePicker_engine"));
    QVERIFY(enginePicker && enginePicker->opening);
    pane.setReferenceLoader([](QObject*, const quesail::CatalogNode& node, TablePane::ReferenceChoices complete) {
        if (node.kind=="tableChoice_engine") complete({"InnoDB", "MEMORY"}, {});
    });
    enginePicker->opening();
    QVERIFY(enginePicker->findText("InnoDB")>0);
    const auto* rowFormat=pane.findChild<QComboBox*>("tablePicker_rowFormat");
    QVERIFY(rowFormat && rowFormat->findText("DYNAMIC")>0);
    QVERIFY(engine->mapTo(options, QPoint{}).y() < charset->mapTo(options, QPoint{}).y());
    QCOMPARE(pane.message->text(), QString("请填写表名"));
    QCOMPARE(pane.message->property("level").toString(), QString("error"));
    QVERIFY(pane.findChild<QLabel*>("tableDesignFeedbackIcon")->isVisible());
    if (!qEnvironmentVariableIsEmpty("QUESAIL_TABLE_OPTIONS_SCREENSHOT"))
        QVERIFY(pane.grab().save(qEnvironmentVariable("QUESAIL_TABLE_OPTIONS_SCREENSHOT")));

    pane.name->setText("owned_table");
    engine->setText("InnoDB");
    charset->setText("utf8mb4");
    QVERIFY(pane.canSave());
    QVERIFY(pane.sql->toPlainText().contains("utf8mb4"));
    QVERIFY(pane.message->text().contains("DDL 会自动提交"));
    QCOMPARE(pane.message->property("level").toString(), QString("warning"));

    pane.setDesignInProgress(true, "正在保存表结构…");
    QCOMPARE(pane.message->text(), QString("正在保存表结构…"));
    QCOMPARE(pane.message->property("level").toString(), QString("info"));
    pane.setDesignInProgress(false);
    quesail::TableDesignResult result;
    result.error = "服务器拒绝了本次操作。";
    pane.applyDesignResult(result, true);
    QCOMPARE(pane.message->text(), result.error);
    QCOMPARE(pane.message->property("level").toString(), QString("error"));
}

void UiTest::tableDesignerCreatesChangesAndRestoresDrafts() {
    QTemporaryDir directory;
    {
        MainWindow window(withSqliteFixture(directory.path()));window.show();
        auto* tree=window.findChild<QTreeWidget*>("connectionTree");auto* root=tree->topLevelItem(0);root->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(root->childCount(),1,3000);
        auto* database=root->child(0);database->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(database->childCount(),5,3000);auto* folder=database->child(0);tree->setCurrentItem(folder);
        auto* action=window.findChild<QAction*>("menuNewTable");QVERIFY(action->isEnabled());action->trigger();
        auto* tabs=window.findChild<QTabWidget*>("queryTabs");auto* pane=dynamic_cast<TablePane*>(tabs->currentWidget());QVERIFY(pane);
        QVERIFY(!pane->findChild<QToolButton*>("runQuery"));QVERIFY(pane->save->isVisible());QVERIFY(pane->mapTo(&window,QPoint(0,0)).y()>tabs->tabBar()->mapTo(&window,QPoint(0,0)).y());
        pane->name->setText("ui_designed_table");QVERIFY(pane->sql->toPlainText().contains("CREATE TABLE"));QVERIFY(pane->save->isEnabled());
        QSignalSpy done(&window,&MainWindow::queryFinished);QTest::mouseClick(pane->save,Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(done.count(),1,3000);
        QVERIFY(pane->originalDefinition().exists);QCOMPARE(pane->originalDefinition().columns.size(),1);QVERIFY(!pane->dirty());
        pane->model->addColumn(quesail::DatabaseKind::SQLite);pane->model->setData(pane->model->index(1,0),"note",Qt::EditRole);pane->model->setData(pane->model->index(1,1),"TEXT",Qt::EditRole);
        QVERIFY(pane->sql->toPlainText().contains("ADD"));QTRY_VERIFY(pane->save->isEnabled());QTest::mouseClick(pane->save,Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(done.count(),2,3000);QCOMPARE(pane->originalDefinition().columns.size(),2);
        quesail::ProfileStore store(directory.filePath("quesail.sqlite"));auto profile=store.load().first();auto db=quesail::connectDatabase(profile);auto result=db->execute("SELECT * FROM ui_designed_table",{},quesail::cancellation());QCOMPARE(result.columns,QStringList({"id","note"}));
        tabs->setCurrentIndex(0);auto* queryTools=tabs->currentWidget()->findChild<QWidget*>("queryToolbar");QVERIFY(queryTools->isVisible());QVERIFY(!pane->save->isVisible());tabs->setCurrentWidget(pane);
        if(!qEnvironmentVariableIsEmpty("QUESAIL_TABLE_SCREENSHOT"))QVERIFY(window.grab().save(qEnvironmentVariable("QUESAIL_TABLE_SCREENSHOT")));
        pane->model->addColumn(quesail::DatabaseKind::SQLite);pane->model->setData(pane->model->index(2,0),"pending_draft",Qt::EditRole);QVERIFY(pane->dirty());QVERIFY(window.close());
    }
    MainWindow restored(withSqliteFixture(directory.path()));QVERIFY(restored.restoredSession());auto* tabs=restored.findChild<QTabWidget*>("queryTabs");auto* pane=dynamic_cast<TablePane*>(tabs->currentWidget());QVERIFY(pane);QCOMPARE(pane->model->rowCount(),3);QCOMPARE(pane->originalDefinition().columns.size(),2);QVERIFY(pane->dirty());
}

void UiTest::tableDesignerProtectsDataDraftsAndInvalidatesLoadedRows() {
    QTemporaryDir directory;
    MainWindow window(withSqliteFixture(directory.path()));
    window.show();
    auto *tree = window.findChild<QTreeWidget *>("connectionTree");
    auto *root = tree->topLevelItem(0);
    root->setExpanded(true);
    QTRY_COMPARE_WITH_TIMEOUT(root->childCount(), 1, 3000);
    auto *database = root->child(0);
    database->setExpanded(true);
    QTRY_COMPARE_WITH_TIMEOUT(database->childCount(), 5, 3000);
    auto *tables = database->child(0);
    tables->setExpanded(true);
    QTRY_COMPARE_WITH_TIMEOUT(tables->childCount(), 2, 3000);
    auto *customers = tables->child(0);
    QCOMPARE(customers->text(0), QString("customers"));
    tree->itemDoubleClicked(customers, 0);

    auto *tabs = window.findChild<QTabWidget *>("queryTabs");
    auto *data = qobject_cast<DataPane *>(tabs->currentWidget());
    QVERIFY(data);
    QTRY_VERIFY_WITH_TIMEOUT(data->isLoaded(), 3000);
    auto *grid = data->findChild<QTableView *>("dataGrid");
    auto *model = grid->model();
    const auto name = model->index(0, 1);
    QVERIFY(model->setData(name, "edited only in the data tab", Qt::EditRole));
    QVERIFY(data->dirty());

    tree->setCurrentItem(customers);
    window.findChild<QAction *>("menuAlterTable")->trigger();
    auto *design = qobject_cast<TablePane *>(tabs->currentWidget());
    QVERIFY(design);
    QTRY_VERIFY_WITH_TIMEOUT(design->isLoaded(), 3000);
    QVERIFY(data->matchesTable(design->profileId, design->tableNode()));
    design->model->addColumn(quesail::DatabaseKind::SQLite);
    const auto column = design->model->rowCount() - 1;
    QVERIFY(design->model->setData(design->model->index(column, 0), "design_owned_note", Qt::EditRole));
    QVERIFY(design->model->setData(design->model->index(column, 1), "TEXT", Qt::EditRole));
    auto *service = window.findChild<quesail::QueryService *>();
    QVERIFY(service);
    QTRY_VERIFY_WITH_TIMEOUT(!service->busy(), 3000);
    QVERIFY(design->canSave());
    QVERIFY(data->dirty());
    QSignalSpy finished(&window, &MainWindow::queryFinished);
    QString prompt;
    QTimer closePrompt;
    closePrompt.setInterval(10);
    connect(&closePrompt, &QTimer::timeout, &window, [&] {
        if (auto *box = qobject_cast<quesail::ui::MessageDialog *>(QApplication::activeModalWidget())) {
            prompt = box->text();
            box->accept();
        }
    });
    closePrompt.start();
    design->requestSave();
    closePrompt.stop();
    QVERIFY(!design->designInProgress());
    QVERIFY(prompt.contains("请先提交或放弃此表数据页中的修改"));
    QCOMPARE(finished.count(), 0);
    QVERIFY(data->dirty());
    QVERIFY(design->dirty());

    data->findChild<QToolButton *>("discardData")->click();
    QVERIFY(!data->dirty());
    design->requestSave();
    QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 3000);
    QVERIFY(!design->dirty());
    QVERIFY(!(model->flags(model->index(0, 1)) & Qt::ItemIsEditable));
    QVERIFY(data->findChild<QLabel *>("dataSummary")->text().contains("表结构已更新"));
}

void UiTest::tableDesignerChildPagesSaveAndRestoreObjectDrafts() {
    using namespace quesail;QTemporaryDir dir;auto file=quesail::test::sqliteFixture(dir.path());ConnectionProfile profile;profile.database=file;auto db=connectDatabase(profile);auto token=cancellation();db->execute("CREATE TABLE ui_children(id INTEGER PRIMARY KEY,note TEXT)",{},token);db->execute("CREATE TABLE ui_child_audit(note TEXT)",{},token);
    {
        MainWindow window(withSqliteFixture(dir.path()));window.show();auto* tree=window.findChild<QTreeWidget*>("connectionTree");auto* root=tree->topLevelItem(0);root->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(root->childCount(),1,3000);auto* database=root->child(0);database->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(database->childCount(),5,3000);auto* folder=database->child(0);folder->setExpanded(true);QTRY_VERIFY_WITH_TIMEOUT(folder->childCount()>=4,3000);QTreeWidgetItem* table=nullptr;for(int i=0;i<folder->childCount();++i)if(folder->child(i)->text(0)=="ui_children")table=folder->child(i);QVERIFY(table);tree->setCurrentItem(table);window.findChild<QAction*>("menuAlterTable")->trigger();auto* tabs=window.findChild<QTabWidget*>("queryTabs");auto* pane=dynamic_cast<TablePane*>(tabs->currentWidget());QVERIFY(pane);QTRY_VERIFY_WITH_TIMEOUT(pane->isLoaded(),3000);QVERIFY(!pane->dirty());QSignalSpy done(&window,&MainWindow::queryFinished);
        auto* context = pane->findChild<QLabel*>("tableDesignContext");
        QVERIFY(context && !context->wordWrap());
        auto* fields = pane->fields;
        auto* header = fields->verticalHeader();
        QTest::mouseClick(header->viewport(), Qt::LeftButton, Qt::NoModifier,
                          QPoint(header->width() / 2, header->sectionViewportPosition(1) + 10));
        QCOMPARE(fields->currentIndex().row(), 1);
        QCOMPARE(fields->selectionModel()->selectedIndexes().size(), pane->model->columnCount());
        QTest::mouseClick(fields->viewport(), Qt::LeftButton, Qt::NoModifier,
                          fields->visualRect(pane->model->index(0, 0)).center());
        QCOMPARE(fields->currentIndex().row(), 0);
        QCOMPARE(fields->selectionModel()->selectedIndexes().size(), pane->model->columnCount());

        pane->focusObject("foreignKeys", {}, 1);
        pane->commitEditor();
        auto* foreignKeys = pane->objectModels[int(TableObjectKind::ForeignKey)];
        auto* foreignKeyView = pane->objectViews[int(TableObjectKind::ForeignKey)];
        QCOMPARE(foreignKeys->rowCount(), 1);
        const auto choose = [foreignKeyView, foreignKeys](int column, const QString& value) {
            const auto cell = foreignKeys->index(0, column);
            foreignKeyView->scrollTo(cell);
            foreignKeyView->setCurrentIndex(cell);
            foreignKeyView->edit(cell);
            QPointer<QComboBox> picker;
            for (auto* candidate : foreignKeyView->findChildren<QComboBox*>("tableReferenceSelect")) {
                if (candidate->isVisible()) {
                    picker = candidate;
                    break;
                }
            }
            QVERIFY(picker);
            QTRY_VERIFY_WITH_TIMEOUT(picker && picker->findData(value) >= 0, 3000);
            const auto item = picker->model()->index(picker->findData(value), 0);
            picker->showPopup();
            picker->view()->scrollTo(item);
            QTRY_VERIFY(picker && picker->view()->isVisible());
            QTest::mouseClick(picker->view()->viewport(), Qt::LeftButton, Qt::NoModifier, picker->view()->visualRect(item).center());
            QTRY_VERIFY(!picker || !picker->view()->isVisible()); QCoreApplication::processEvents();
        };
        choose(1, "id");
        choose(1, "note");
        pane->commitEditor();
        QCOMPARE(foreignKeys->objects[0].columns, QStringList({"id", "note"}));
        const auto localFields = foreignKeys->index(0, 1);
        QCOMPARE(localFields.data(Qt::DisplayRole).toString(), QString("id, note"));
        QCOMPARE(localFields.data(Qt::EditRole).toString(), QString("id, note"));

        choose(3, "orders");
        pane->commitEditor();
        QCOMPARE(foreignKeys->objects[0].referenceTable, QString("orders"));
        choose(4, "customer_id");
        choose(4, "id");
        pane->commitEditor();
        QCOMPARE(foreignKeys->objects[0].referenceColumns, QStringList({"customer_id", "id"}));
        const auto referencedFields = foreignKeys->index(0, 4);
        QCOMPARE(referencedFields.data(Qt::DisplayRole).toString(), QString("customer_id, id"));
        QCOMPARE(referencedFields.data(Qt::EditRole).toString(), QString("customer_id, id"));
        const auto ddl = pane->sql->toPlainText();
        QVERIFY2(ddl.contains("FOREIGN KEY (\"id\", \"note\") REFERENCES \"orders\" (\"customer_id\", \"id\")"),
                 qPrintable(ddl));
        QVERIFY(foreignKeys->setData(localFields, "id, \"字段, 别名\""));
        QCOMPARE(localFields.data(Qt::DisplayRole).toString(), QString("id, \"字段, 别名\""));
        QCOMPARE(foreignKeys->objects[0].columns, QStringList({"id", "字段, 别名"}));
        QVERIFY(foreignKeys->setData(localFields, "id, note"));

        choose(3, "ui_children");
        pane->commitEditor();
        QVERIFY(foreignKeys->objects[0].referenceColumns.isEmpty());
        choose(4, "note");
        pane->commitEditor();
        QCOMPARE(foreignKeys->objects[0].referenceColumns, QStringList({"note"}));
        foreignKeys->remove(0);
        pane->focusObject("indexes",{},1);pane->commitEditor();auto* indexes=pane->objectModels[int(TableObjectKind::Index)];QCOMPARE(indexes->rowCount(),1);indexes->setData(indexes->index(0,1),"note");QVERIFY(pane->sql->toPlainText().contains("CREATE INDEX"));QTRY_VERIFY(pane->save->isEnabled());QTest::mouseClick(pane->save,Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(done.count(),1,3000);QVERIFY(!pane->dirty());QCOMPARE(db->execute("SELECT count(*) FROM pragma_index_list('ui_children')",{},token).rows[0][0].toInt(),1);
        QCoreApplication::sendPostedEvents();
        QCoreApplication::processEvents();
        QTRY_VERIFY_WITH_TIMEOUT(pane->add->isEnabled(), 3000);
        pane->focusObject("checks",{},1);pane->commitEditor();auto* checks=pane->objectModels[int(TableObjectKind::Check)];QCOMPARE(checks->rowCount(), 1);QVERIFY(checks->setData(checks->index(0,1),"length(note)<20"));QTRY_VERIFY(pane->save->isEnabled());QTest::mouseClick(pane->save,Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(done.count(),2,3000);QVERIFY(!pane->dirty());
        QCoreApplication::sendPostedEvents();
        QCoreApplication::processEvents();
        QTRY_VERIFY_WITH_TIMEOUT(pane->add->isEnabled(), 3000);
        pane->focusObject("triggers", {}, 1);
        pane->commitEditor();
        auto *completion = pane->triggerSql->findChild<SqlCompletionController *>();
        QVERIFY(completion);
        QSignalSpy triggerReady(completion, &SqlCompletionController::ready);
        const QString prefix = "CREATE TRIGGER trigger_1 AFTER INSERT ON ui_children "
                               "BEGIN INSERT INTO ui_child_audit SELECT NEW.no";
        pane->triggerSql->setPlainText(prefix + "; END");
        auto triggerCursor = pane->triggerSql->textCursor();
        triggerCursor.setPosition(int(prefix.size()));
        pane->triggerSql->setTextCursor(triggerCursor);
        auto hasNote = [&] {
            for (const auto &notification : triggerReady) {
                const auto result = qvariant_cast<EditorCompletionResult>(notification.at(0));
                for (const auto &item : result.items)
                    if (item.label == "note" && item.kind == "column") return true;
            }
            completion->request(SqlCompletionController::Activation::Manual);
            return false;
        };
        QTRY_VERIFY_WITH_TIMEOUT(hasNote(), 3000);
        pane->triggerSql->setPlainText("CREATE TRIGGER trigger_1 AFTER INSERT ON ui_children BEGIN INSERT INTO ui_child_audit VALUES(NEW.note); END");QTRY_VERIFY(pane->save->isEnabled());QTest::mouseClick(pane->save,Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(done.count(),3,3000);QVERIFY(!pane->dirty());db->execute("INSERT INTO ui_children VALUES(1,'saved')",{},token);QCOMPARE(db->execute("SELECT note FROM ui_child_audit",{},token).rows[0][0].toString(),QString("saved"));
        QCoreApplication::sendPostedEvents();
        QCoreApplication::processEvents();
        QTRY_VERIFY_WITH_TIMEOUT(pane->remove->isEnabled(), 3000);
        pane->focusObject("index",pane->objectModels[int(TableObjectKind::Index)]->objects[0].name,2);QVERIFY(pane->dirty());QVERIFY(pane->sql->toPlainText().contains("DROP INDEX"));QTRY_VERIFY(window.close());
    }
    MainWindow restored(withSqliteFixture(dir.path()));auto* pane=dynamic_cast<TablePane*>(restored.findChild<QTabWidget*>("queryTabs")->currentWidget());QVERIFY(pane);QVERIFY(pane->dirty());QCOMPARE(pane->originalDefinition().objects.size(),3);QCOMPARE(pane->definition().objects.size(),2);QCOMPARE(db->execute("SELECT count(*) FROM pragma_index_list('ui_children')",{},token).rows[0][0].toInt(),1);

    // MySQL index & foreign key column pickers toggle cleanly without duplicating backtick columns
    {
        ConnectionProfile mysql;
        mysql.id = QStringLiteral("mysql-dup-check");
        mysql.name = QStringLiteral("MySQL Dup Check");
        mysql.driver = DatabaseKind::MySQL;
        mysql.database = QStringLiteral("shop");
        CatalogNode node;
        node.kind = QStringLiteral("table");
        node.database = QStringLiteral("shop");
        node.object = QStringLiteral("testaaaaa");
        TablePane mysqlPane(mysql, node, false);
        mysqlPane.resize(1000, 560);
        mysqlPane.show();
        QVERIFY(QTest::qWaitForWindowExposed(&mysqlPane));

        mysqlPane.model->addColumn(DatabaseKind::MySQL);
        QVERIFY(mysqlPane.model->setData(mysqlPane.model->index(1, 0), QStringLiteral("column_3"), Qt::EditRole));
        mysqlPane.model->addColumn(DatabaseKind::MySQL);
        QVERIFY(mysqlPane.model->setData(mysqlPane.model->index(2, 0), QStringLiteral("column_4"), Qt::EditRole));

        const auto chooseField = [](QTableView *view, TableObjectModel *mdl, int row, int col, const QString &val) {
            const auto cell = mdl->index(row, col);
            view->scrollTo(cell);
            view->setCurrentIndex(cell);
            view->edit(cell);
            QPointer<QComboBox> picker;
            for (auto *candidate : view->findChildren<QComboBox *>(QStringLiteral("tableReferenceSelect"))) {
                if (candidate->isVisible()) {
                    picker = candidate;
                    break;
                }
            }
            QVERIFY(picker);
            QTRY_VERIFY_WITH_TIMEOUT(picker && picker->findData(val) >= 0, 3000);
            const auto item = picker->model()->index(picker->findData(val), 0);
            picker->showPopup();
            picker->view()->scrollTo(item);
            QTRY_VERIFY(picker && picker->view()->isVisible());
            QTest::mouseClick(picker->view()->viewport(), Qt::LeftButton, Qt::NoModifier, picker->view()->visualRect(item).center());
            QTRY_VERIFY(!picker || !picker->view()->isVisible()); QCoreApplication::processEvents();
        };

        mysqlPane.focusObject(QStringLiteral("indexes"), {}, 1);
        mysqlPane.commitEditor();
        auto *mysqlIdxModel = mysqlPane.objectModels[int(TableObjectKind::Index)];
        auto *mysqlIdxView = mysqlPane.objectViews[int(TableObjectKind::Index)];
        QCOMPARE(mysqlIdxModel->rowCount(), 1);

        chooseField(mysqlIdxView, mysqlIdxModel, 0, 1, QStringLiteral("column_3"));
        mysqlPane.commitEditor();
        QCOMPARE(mysqlIdxModel->objects[0].expression, QStringLiteral("`column_3`"));

        // Selecting column_3 again removes it rather than appending "`column_3`, `column_3`"
        chooseField(mysqlIdxView, mysqlIdxModel, 0, 1, QStringLiteral("column_3"));
        mysqlPane.commitEditor();
        QCOMPARE(mysqlIdxModel->objects[0].expression, QString{});

        chooseField(mysqlIdxView, mysqlIdxModel, 0, 1, QStringLiteral("column_3"));
        chooseField(mysqlIdxView, mysqlIdxModel, 0, 1, QStringLiteral("column_4"));
        mysqlPane.commitEditor();
        QCOMPARE(mysqlIdxModel->objects[0].expression, QStringLiteral("`column_3`, `column_4`"));
        QVERIFY(mysqlPane.save->isEnabled());

        // Manually entering duplicate columns disables Save and reports duplicate error
        QVERIFY(mysqlIdxModel->setData(mysqlIdxModel->index(0, 1), QStringLiteral("`column_3`, `column_3`"), Qt::EditRole));
        auto *feedback = mysqlPane.findChild<QLabel *>(QStringLiteral("tableDesignMessage"));
        QVERIFY(feedback);
        QVERIFY(!mysqlPane.save->isEnabled());
        QVERIFY2(feedback->text().contains(QStringLiteral("索引字段重复")), qPrintable(feedback->text()));

        mysqlIdxModel->remove(0);

        // Foreign key local columns: toggling and duplicate rejection
        mysqlPane.focusObject(QStringLiteral("foreignKeys"), {}, 1);
        mysqlPane.commitEditor();
        auto *mysqlFkModel = mysqlPane.objectModels[int(TableObjectKind::ForeignKey)];
        auto *mysqlFkView = mysqlPane.objectViews[int(TableObjectKind::ForeignKey)];
        QCOMPARE(mysqlFkModel->rowCount(), 1);
        QVERIFY(mysqlFkModel->setData(mysqlFkModel->index(0, 3), QStringLiteral("parents"), Qt::EditRole));
        QVERIFY(mysqlFkModel->setData(mysqlFkModel->index(0, 4), QStringLiteral("p1"), Qt::EditRole));

        chooseField(mysqlFkView, mysqlFkModel, 0, 1, QStringLiteral("column_3"));
        mysqlPane.commitEditor();
        QCOMPARE(mysqlFkModel->objects[0].columns, (QStringList{QStringLiteral("column_3")}));

        chooseField(mysqlFkView, mysqlFkModel, 0, 1, QStringLiteral("column_3"));
        mysqlPane.commitEditor();
        QCOMPARE(mysqlFkModel->objects[0].columns, QStringList{});

        QVERIFY(mysqlFkModel->setData(mysqlFkModel->index(0, 1), QStringLiteral("column_3, column_3"), Qt::EditRole));
        QVERIFY(mysqlFkModel->setData(mysqlFkModel->index(0, 4), QStringLiteral("p1, p2"), Qt::EditRole));
        QVERIFY(!mysqlPane.save->isEnabled());
        QVERIFY2(feedback->text().contains(QStringLiteral("外键本地字段重复")), qPrintable(feedback->text()));
    }
}

void UiTest::legacyDockerProfilesBecomeManualWithoutDockerCalls() {
    QTemporaryDir dir;quesail::ConnectionProfile profile;profile.id="old-docker";profile.name="Stopped Docker";profile.driver=quesail::DatabaseKind::MySQL;profile.database="owned";profile.credentialSource=quesail::CredentialSource::LocalDocker;profile.credentialContainer="does-not-exist";profile.credentialVariable="PASSWORD";
    quesail::ProfileStore store(dir.filePath("quesail.sqlite"));store.save({profile});MainWindow window(withSqliteFixture(dir.path()));auto saved=store.load();auto it=std::find_if(saved.begin(),saved.end(),[](auto p){return p.id=="old-docker";});QVERIFY(it!=saved.end());QCOMPARE(it->credentialSource,quesail::CredentialSource::Prompt);QVERIFY(it->credentialContainer.isEmpty());
    for(auto* label:window.findChildren<QLabel*>())QVERIFY(!label->text().contains("密码仅在本次会话"));
}

void UiTest::nativeFileDataPaneOffersTablePropertiesAndCsvTools() {
    using namespace quesail;
    QueryService service;
    const auto resolver = [] { return std::optional<ConnectionProfile>{}; };
    for (const auto driver : {DatabaseKind::DuckDb, DatabaseKind::Firebird}) {
        ConnectionProfile profile;
        profile.driver = driver;
        const CatalogNode table{"table","records",{},"fixture","records"};
        DataPane editable(profile,table,service,resolver);
        QVERIFY(editable.findChild<QToolButton*>("dataEditTableStructure"));
        QVERIFY(editable.findChild<QToolButton*>("dataShowTableProperties"));
        auto* tools = editable.findChild<QToolButton*>("dataTableTools");
        QVERIFY(tools && tools->menu());
        QStringList commands;
        for (const auto* action : tools->menu()->actions()) commands << action->text();
        QStringList expected{"导入向导","导出整表","数据字典"};
        if (driver == DatabaseKind::DuckDb) expected << "数据生成";
        QCOMPARE(commands,expected);
        profile.readOnly = true;
        DataPane readOnly(profile,table,service,resolver);
        auto* readOnlyTools = readOnly.findChild<QToolButton*>("dataTableTools");
        QVERIFY(readOnlyTools && readOnlyTools->menu());
        commands.clear();
        for (const auto* action : readOnlyTools->menu()->actions()) commands << action->text();
        QCOMPARE(commands,(QStringList{"导出整表","数据字典"}));
    }
}

void UiTest::cqlDataPaneShowsWriteControlsOnlyForWritableTables() {
    using namespace quesail;
    QueryService service;
    ConnectionProfile profile;
    profile.driver = DatabaseKind::ScyllaDb;
    const auto resolver = [] { return std::optional<ConnectionProfile>{}; };
    const CatalogNode table{"table","records",{},"fixture","records"};
    DataPane editable(profile,table,service,resolver);
    auto view = table;
    view.kind = "view";
    DataPane readOnlyView(profile,view,service,resolver);
    profile.readOnly = true;
    DataPane readOnlyTable(profile,table,service,resolver);
    editable.resize(2000,650);
    editable.show();
    auto* structure = editable.findChild<QToolButton*>("dataEditTableStructure");
    QVERIFY(structure && structure->menu());
    QStringList commands;
    for (const auto* action : structure->menu()->actions()) commands << action->text();
    QCOMPARE(commands,(QStringList{"编辑表属性","添加字段","删除字段","重命名主键字段"}));
    QVERIFY(!structure->isEnabled());
    QVERIFY(!readOnlyView.findChild<QToolButton*>("dataEditTableStructure"));
    QVERIFY(!readOnlyTable.findChild<QToolButton*>("dataEditTableStructure"));
    for (auto* pane : {&editable, &readOnlyTable}) {
        auto* tools = pane->findChild<QToolButton*>("dataTableTools");
        QVERIFY(tools && tools->menu());
        QStringList commands;
        for (const auto* action : tools->menu()->actions()) commands << action->text();
        const auto expected = pane == &editable
            ? QStringList{"导入向导", "导出整表", "数据字典", "数据生成"}
            : QStringList{"导出整表", "数据字典"};
        QCOMPARE(commands, expected);
    }
    QVERIFY(!readOnlyView.findChild<QToolButton*>("dataTableTools"));
    for (const auto* name : {"insertDataRow","deleteDataRow","commitData","discardData"}) {
        auto* control = editable.findChild<QToolButton*>(name);
        QVERIFY(control);
        QTRY_VERIFY(control->isVisibleTo(&editable));
        QVERIFY(!control->isEnabled());
        QVERIFY(readOnlyView.findChild<QToolButton*>(name)->isHidden());
        QVERIFY(readOnlyTable.findChild<QToolButton*>(name)->isHidden());
    }
}

void UiTest::cqlGridAllowsOneDraftAndKeepsExistingPrimaryKeysFixed() {
    using namespace quesail;
    DataPageResult page;
    page.canInsertSingleRow = page.canModifyCqlRow = true;
    TableColumn key;
    key.name = "id";
    key.primaryKey = 1;
    TableColumn value;
    value.name = "label";
    TableColumn staticValue;
    staticValue.name = "shared";
    staticValue.protectedReason = "static";
    page.schema.columns = {key, value, staticValue};
    page.schema.node.tableProperties["cqlStaticColumns"] = QStringList{"shared"};
    page.result.rows = {{1,"first","partition"}, {2,"second","partition"}, {3,QVariant{},"partition"}};

    DataGridModel model;
    model.setPage(page);
    QVERIFY(!(model.flags(model.index(0,0)) & Qt::ItemIsEditable));
    QVERIFY(!(model.flags(model.index(0,2)) & Qt::ItemIsEditable));
    QVERIFY(!(model.flags(model.index(2,1)) & Qt::ItemIsEditable));
    QVERIFY(!model.canDeleteStagedRows({2}));
    QVERIFY(model.setData(model.index(0,1), "changed"));
    QVERIFY(model.canDeleteStagedRows({0}));
    QVERIFY(!model.canDeleteStagedRows({1}));
    QVERIFY(!model.setData(model.index(1,1), "another change"));
    model.addRow();
    QCOMPARE(model.rowCount(), 3);
    model.deleteRows({0,1});
    QCOMPARE(model.changes().front().state, DataRowState::Modified);
    model.deleteRows({0});
    QCOMPARE(model.changes().front().state, DataRowState::Deleted);
    model.deleteRows({0});
    QCOMPARE(model.changes().front().state, DataRowState::Modified);
    model.discard();
    model.addRow();
    QVERIFY(model.setData(model.index(3,0), 4));
    model.deleteRows({3});
    QCOMPARE(model.rowCount(), 3);
    QVERIFY(model.changes().isEmpty());
}

void UiTest::cqlGridGroupsOnlyDeletesFromTheSamePartition() {
    using namespace quesail;
    DataPageResult page;
    page.canInsertSingleRow = page.canModifyCqlRow = true;
    TableColumn tenant, region, item, label;
    tenant.name = "tenant";
    tenant.primaryKey = 1;
    region.name = "region";
    region.primaryKey = 2;
    item.name = "item";
    item.primaryKey = 3;
    label.name = "label";
    page.schema.columns = {tenant,region,item,label};
    page.schema.node.tableProperties["cqlPartitionFields"] = QStringList{"tenant","region"};
    page.result.rows = {{1,"east",1,"one"}, {1,"east",2,"two"}, {1,"west",1,"one"}};
    DataGridModel model;
    model.setPage(page);
    QVERIFY(model.canDeleteStagedRows({0,1}));
    QVERIFY(!model.canDeleteStagedRows({0,2}));
    model.deleteRows({0,2});
    QVERIFY(model.changes().isEmpty());
    model.deleteRows({0,1});
    QCOMPARE(model.changes().size(), 2);
    QVERIFY(!model.canDeleteStagedRows({2}));
    QVERIFY(!model.setData(model.index(2,3),"separate action"));
    model.deleteRows({0});
    QCOMPARE(model.changes().size(), 1);
    model.discard();
    QVERIFY(model.setData(model.index(1,3),"change that needs a separate commit"));
    QVERIFY(!model.canDeleteStagedRows({0,1}));
    QCOMPARE(model.changes().front().state, DataRowState::Modified);
}

void UiTest::dataGridCommitsPagesFiltersAndKeepsFailedDrafts() {
    QTemporaryDir directory;quesail::ConnectionProfile profile;profile.database=quesail::test::sqliteFixture(directory.path());auto db=quesail::connectDatabase(profile);auto token=quesail::cancellation();
    db->execute("CREATE TABLE ui_data(id INTEGER PRIMARY KEY,label TEXT UNIQUE NOT NULL DEFAULT 'todo',note TEXT,payload BLOB)",{},token);
    db->execute("WITH RECURSIVE n(x) AS (VALUES(1) UNION ALL SELECT x+1 FROM n WHERE x<125) INSERT INTO ui_data SELECT x,'row-'||x,'note',X'00FF' FROM n",{},token);
    {
        MainWindow window(withSqliteFixture(directory.path()));window.show();auto* tree=window.findChild<QTreeWidget*>("connectionTree");auto* root=tree->topLevelItem(0);root->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(root->childCount(),1,3000);auto* database=root->child(0);database->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(database->childCount(),5,3000);auto* folder=database->child(0);folder->setExpanded(true);QTRY_COMPARE_WITH_TIMEOUT(folder->childCount(),3,3000);auto* object=folder->child(2);QCOMPARE(object->text(0),QString("ui_data"));tree->scrollToItem(object);
        QSignalSpy done(&window,&MainWindow::queryFinished);tree->itemDoubleClicked(object,0);QTRY_COMPARE_WITH_TIMEOUT(done.count(),1,3000);
        auto* tabs=window.findChild<QTabWidget*>("queryTabs");auto* pane=dynamic_cast<DataPane*>(tabs->currentWidget());QVERIFY(pane);QVERIFY(pane->isLoaded());
        auto *grid = pane->findChild<QTableView *>("dataGrid");
        QVERIFY(grid);
        auto *model = qobject_cast<DataGridModel *>(grid->model());
        QVERIFY(model);
        const auto button = [pane](const char *name) { return pane->findChild<QToolButton *>(name); };
        auto *next = button("nextDataPage");
        auto *commit = button("commitData");
        auto *filterColumn = pane->findChild<QComboBox *>("dataFilterColumn");
        auto *filterOp = pane->findChild<QComboBox *>("dataFilterOperator");
        auto *sortColumn = pane->findChild<QComboBox *>("dataSortColumn");
        auto *direction = pane->findChild<QComboBox *>("dataSortDirection");
        QVERIFY(model->editable);QCOMPARE(model->rowCount(),100);QVERIFY(next->isEnabled());QVERIFY(model->headerData(0,Qt::Horizontal,Qt::DisplayRole).toString().contains("INTEGER"));
        auto index=model->index(0,1);grid->setCurrentIndex(index);grid->edit(index);auto* cellEditor=grid->findChild<QLineEdit*>();QVERIFY(cellEditor);cellEditor->selectAll();QTest::keyClicks(cellEditor,"edited-from-ui");QTest::keyClick(cellEditor,Qt::Key_Return);QTRY_COMPARE(model->rows[0].values[1].toString(),QString("edited-from-ui"));
        model->setData(model->index(0,2),QVariant{});QVERIFY(pane->dirty());QVERIFY(!next->isEnabled());QVERIFY(commit->isEnabled());
        grid->setCurrentIndex(model->index(1,0));QTest::mouseClick(button("deleteDataRow"),Qt::LeftButton);QCOMPARE(model->rows[1].state,quesail::DataRowState::Deleted);
        QTest::mouseClick(button("insertDataRow"),Qt::LeftButton);QCOMPARE(model->rowCount(),101);model->setData(model->index(100,1),"inserted-from-ui");model->setData(model->index(100,2),QString(""));
        if(!qEnvironmentVariableIsEmpty("QUESAIL_DATA_SCREENSHOT"))QVERIFY(window.grab().save(qEnvironmentVariable("QUESAIL_DATA_SCREENSHOT")));
        QTest::mouseClick(commit,Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(done.count(),2,3000);QVERIFY(!pane->dirty());
        auto actual=db->execute("SELECT label,note FROM ui_data WHERE id=1",{},token);QCOMPARE(actual.rows[0][0].toString(),QString("edited-from-ui"));QVERIFY(!actual.rows[0][1].isValid());actual=db->execute("SELECT count(*) FROM ui_data",{},token);QCOMPARE(actual.rows[0][0].toInt(),125);
        auto *service = window.findChild<quesail::QueryService *>();
        QVERIFY(service);
        bool keyset = false;
        connect(service, &quesail::QueryService::dataPageCompleted, &window,
                [&keyset](const QString &, const quesail::DataPageResult &result) {
                    keyset = result.keyset;
                });
        QTest::mouseClick(next,Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(done.count(),3,3000);QVERIFY(keyset);QCOMPARE(model->rowCount(),25);QCOMPARE(model->rows[0].values[0].toInt(),102);
        QTest::mouseClick(button("previousDataPage"),Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(done.count(),4,3000);QCOMPARE(model->rows[0].values[0].toInt(),1);
        filterColumn->setCurrentIndex(filterColumn->findData(1));filterOp->setCurrentIndex(filterOp->findData(int(quesail::DataFilter::Contains)));pane->findChild<QLineEdit *>("dataFilterValue")->setText("edited");QTest::mouseClick(button("applyDataFilter"),Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(done.count(),5,3000);QCOMPARE(model->rowCount(),1);
        filterOp->setCurrentIndex(filterOp->findData(int(quesail::DataFilter::None)));sortColumn->setCurrentIndex(sortColumn->findData(0));direction->setCurrentIndex(1);QTest::mouseClick(button("applyDataFilter"),Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(done.count(),6,3000);QCOMPARE(model->rows[0].values[0].toInt(),126);
        model->addRow();model->setData(model->index(100,1),"inserted-from-ui");QTest::mouseClick(commit,Qt::LeftButton);QTRY_COMPARE_WITH_TIMEOUT(done.count(),7,3000);auto* error=window.findChild<QDialog*>("databaseErrorDialog");QVERIFY(error);QVERIFY(error->findChild<QPlainTextEdit*>("databaseErrorDetails")->toPlainText().contains("回滚"));QVERIFY(pane->dirty());error->accept();model->discard();QVERIFY(window.close());
    }
    MainWindow restored(withSqliteFixture(directory.path()));auto* tabs=restored.findChild<QTabWidget*>("queryTabs");auto* pane=dynamic_cast<DataPane*>(tabs->currentWidget());QVERIFY(pane);QVERIFY(!pane->isLoaded());QVERIFY(!pane->dirty());QVERIFY(pane->viewSettings()["descending"].toBool());
}

void UiTest::dataPanesIgnoreClosedReadAndRouteNextResultToItsOwner() {
    QTemporaryDir directory;
    quesail::ConnectionProfile profile;
    profile.id = "data-pane-owned";
    profile.database = quesail::test::sqliteFixture(directory.path());
    quesail::CatalogNode customers;
    customers.kind = "table";
    customers.object = customers.name = "customers";
    auto orders = customers;
    orders.object = orders.name = "orders";
    quesail::QueryService service;
    const auto resolve = [&profile] { return std::optional{profile}; };
    DataPane first(profile, customers, service, resolve);
    DataPane second(profile, orders, service, resolve);
    QSignalSpy completed(&service, &quesail::QueryService::dataPageCompleted);
    QSignalSpy firstFinished(&first, &DataPane::operationFinished);
    QSignalSpy secondFinished(&second, &DataPane::operationFinished);

    first.requestRefresh();
    QVERIFY(service.busy());
    first.cancelLoad();
    QTRY_COMPARE_WITH_TIMEOUT(completed.count(), 1, 3000);
    QVERIFY(!first.isLoaded());
    QCOMPARE(firstFinished.count(), 0);

    second.requestRefresh();
    QTRY_COMPARE_WITH_TIMEOUT(secondFinished.count(), 1, 3000);
    QCOMPARE(completed.count(), 2);
    QVERIFY(second.isLoaded());
    QVERIFY(second.cachedRows().columns.contains("order_no"));
    QVERIFY(!first.isLoaded());
    QCOMPARE(firstFinished.count(), 0);
}

void UiTest::dataFieldPickersPreserveColumnIdentity() {
    QTemporaryDir directory;
    quesail::ConnectionProfile profile;
    profile.id = "field-picker";
    profile.database = quesail::test::sqliteFixture(directory.path());
    auto db = quesail::connectDatabase(profile);
    QVERIFY(db->execute("CREATE TABLE picker_fields(id INTEGER PRIMARY KEY, phone_number TEXT, "
                        "phoneNumber TEXT, 手机_号码 TEXT)", {}, quesail::cancellation()).error.isEmpty());
    quesail::CatalogNode node;
    node.kind = "table";
    node.name = node.object = "picker_fields";
    node.schema = "main";
    quesail::QueryService service;
    DataPane pane(profile, node, service, [&profile] { return std::optional{profile}; });
    pane.resize(960, 580);
    pane.show();
    pane.requestRefresh();
    QTRY_VERIFY(pane.isLoaded());
    for (const auto* id : {"dataFilterColumn", "dataSortColumn"}) {
        auto* picker = pane.findChild<QComboBox*>(id);
        QVERIFY(picker);
        auto* search = picker->findChild<QLineEdit*>("contextPickerSearch");
        auto* list = picker->findChild<QListView*>("contextPickerList");
        QVERIFY(search && list);
        QSignalSpy activated(picker, qOverload<int>(&QComboBox::activated));
        picker->showPopup();
        search->setText("PHONEnum");
        QCOMPARE(list->model()->rowCount(), 2);
        QCOMPARE(picker->currentData().toInt(), -1);
        search->setText("phonenumber");
        QCOMPARE(list->currentIndex().data().toString(), QString("phoneNumber"));
        search->setText("phone_");
        QCOMPARE(list->model()->rowCount(), 1);
        QTest::keyClick(search, Qt::Key_Return);
        QCOMPARE(activated.count(), 1);
        QCOMPARE(picker->currentData().toInt(), 1);
        QCOMPARE(picker->currentText(), QString("phone_number"));
        picker->showPopup();
        QVERIFY(search->text().isEmpty());
        QCOMPARE(list->model()->rowCount(), 5);
        search->setText("nobody");
        QTest::keyClick(search, Qt::Key_Return);
        QCOMPARE(activated.count(), 1);
        search->setText("手机号");
        QCOMPARE(list->currentIndex().data().toString(), QString("手机_号码"));
        QTest::keyClick(search, Qt::Key_Escape);
        QCOMPARE(picker->currentData().toInt(), 1);
        QCOMPARE(activated.count(), 1);
    }
}

void UiTest::dataPaneEditsAndRestoresAdvancedCriteria() {
    QTemporaryDir directory;
    quesail::ConnectionProfile profile;
    profile.id = "criteria-owned";
    profile.database = quesail::test::sqliteFixture(directory.path());
    auto db = quesail::connectDatabase(profile);
    const auto token = quesail::cancellation();
    QVERIFY(db->execute("CREATE TABLE owned_criteria(id INTEGER PRIMARY KEY, label TEXT, priority INTEGER)", {}, token).error.isEmpty());
    QVERIFY(db->execute("INSERT INTO owned_criteria VALUES "
        "(1,'alpha',1),(2,'beta',2),(3,'alpha',2),(4,'alpha',2)", {}, token).error.isEmpty());
    quesail::CatalogNode node;
    node.kind = "table";
    node.name = node.object = "owned_criteria";
    node.schema = "main";
    quesail::QueryService service;
    const auto resolver = [&profile] { return std::optional{profile}; };
    DataPane pane(profile, node, service, resolver);
    pane.resize(960, 580);
    pane.show();
    QSignalSpy finished(&pane, &DataPane::operationFinished);
    pane.requestRefresh();
    QTRY_VERIFY(pane.isLoaded());
    auto* advanced = pane.findChild<QToolButton*>("editDataCriteria");
    QVERIFY(advanced);
    bool applied = false;
    QTimer::singleShot(0, &pane, [&] {
        auto* dialog = pane.findChild<QDialog*>("dataCriteriaDialog");
        if (!dialog) return;
        const auto close = qScopeGuard([&] { if (!applied) dialog->reject(); });
        const auto add = [dialog](const char* id) { dialog->findChild<QToolButton*>(id)->click(); };
        const auto field = [](auto* row, QString name) {
            auto* select = row->template findChild<QComboBox*>("dataCriteriaField");
            auto* search = select->template findChild<QLineEdit*>("contextPickerSearch");
            QVERIFY(search);
            select->showPopup();
            search->setText(name);
            QTest::keyClick(search, Qt::Key_Return);
            QCOMPARE(select->currentData().toString(), name);
        };
        add("addDataCondition");
        add("addDataCondition");
        const auto conditions = dialog->findChildren<QWidget*>("dataConditionRow");
        QCOMPARE(conditions.size(), 2);
        field(conditions[0], "label");
        conditions[0]->findChild<QLineEdit*>("dataCriteriaValue")->setText("alpha");
        field(conditions[1], "id");
        auto* op = conditions[1]->findChild<QComboBox*>("dataCriteriaOperation");
        op->setCurrentIndex(op->findData(int(quesail::DataFilter::AtLeast)));
        conditions[1]->findChild<QLineEdit*>("dataCriteriaValue")->setText("3");
        add("addDataOrdering");
        add("addDataOrdering");
        const auto order = dialog->findChildren<QWidget*>("dataOrderingRow");
        QCOMPARE(order.size(), 2);
        field(order[0], "priority");
        field(order[1], "id");
        order[0]->findChild<QComboBox*>("dataCriteriaOperation")->setCurrentIndex(1);
        order[1]->findChild<QComboBox*>("dataCriteriaOperation")->setCurrentIndex(1);
        order[1]->findChild<QToolButton*>("moveDataOrderUp")->click();
        dialog->findChild<QPushButton*>("applyDataCriteria")->click();
        applied = dialog->result() == QDialog::Accepted;
    });
    advanced->click();
    QVERIFY(applied);
    QTRY_COMPARE(finished.count(), 2);
    const auto settings = pane.viewSettings();
    QCOMPARE(settings["sortTerms"].toArray().first().toObject()["column"].toString(), QString("id"));
    QCOMPARE(settings["filterTerms"].toArray().size(), 2);
    QCOMPARE(pane.cachedRows().rows.size(), 2);
    QCOMPARE(pane.cachedRows().rows[0][0].toInt(), 4);
    auto* grid = pane.findChild<QTableView*>("dataGrid");
    QCOMPARE(grid->horizontalHeader()->sortIndicatorSection(), 0);
    QCOMPARE(grid->horizontalHeader()->sortIndicatorOrder(), Qt::DescendingOrder);
    QVERIFY(!pane.findChild<QComboBox*>("dataFilterColumn")->isEnabled());

    DataPane restored(profile, node, service, resolver);
    restored.restoreState(pane.sessionState());
    restored.requestRefresh();
    QTRY_VERIFY(restored.isLoaded());
    QCOMPARE(restored.cachedRows().rows, pane.cachedRows().rows);
    QCOMPARE(restored.viewSettings(), settings);

    QSignalSpy refiltered(&restored, &DataPane::operationFinished);
    auto* restoredOptions = restored.findChild<QToolButton*>("editDataCriteria");
    bool rawApplied = false;
    QTimer::singleShot(0, &restored, [&] {
        auto* dialog = restored.findChild<QDialog*>("dataCriteriaDialog");
        if (!dialog) return;
        const auto close = qScopeGuard([&] { if (!rawApplied) dialog->reject(); });
        auto* mode = dialog->findChild<QCheckBox*>("useCustomDataWhere");
        QVERIFY(mode);
        mode->setChecked(true);
        auto* expression = dialog->findChild<QPlainTextEdit*>("customDataWhere");
        QVERIFY(expression);
        QVERIFY(expression->isVisible());
        expression->setPlainText("WHERE id = 2");
        dialog->findChild<QPushButton*>("applyDataCriteria")->click();
        rawApplied = dialog->result() == QDialog::Accepted;
    });
    restoredOptions->click();
    QVERIFY(rawApplied);
    QTRY_COMPARE(refiltered.count(), 1);
    QCOMPARE(restored.cachedRows().rows.size(), 1);
    QCOMPARE(restored.cachedRows().rows[0][0].toInt(), 2);
    QCOMPARE(restored.viewSettings()["filterExpression"].toString(), QString("id = 2"));
}

void UiTest::batchResultEditTargetsFollowTheSelectedGrid() {
    using namespace quesail;
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    ConnectionProfile profile;
    profile.id = "owned-batch";
    profile.database = dir.filePath("batch.db");
    QFile file(profile.database);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.close();
    auto database = connectDatabase(profile);
    for (const auto *sql : {"CREATE TABLE a(id INTEGER PRIMARY KEY, label TEXT NOT NULL)",
                            "CREATE TABLE b(id INTEGER PRIMARY KEY, label TEXT NOT NULL)",
                            "INSERT INTO a VALUES (1,'left')", "INSERT INTO b VALUES (1,'right')"})
        QVERIFY(database->execute(sql, {}, cancellation()).error.isEmpty());

    QueryService service;
    QueryPane pane({profile}, WorkspaceTabKind::Query);
    pane.profileId = profile.id;
    pane.database = profile.database;
    pane.setConnectionCapabilities(profile.driver, true);
    pane.show();
    connect(&pane, &QueryPane::autoEditResultRequested, &pane, [&](const QueryDataSource &source, QWidget *targetPage) {
        if (source.editableSnapshot)
            pane.editResultRows(service, profile, *source.editableSnapshot, [=] { return profile; }, false, targetPage);
    });
    QSignalSpy done(&service, &QueryService::completed);
    QSignalSpy committed(&service, &QueryService::dataCommitCompleted);
    QueryExecutionOptions options;
    options.sessionId = pane.sessionId;
    options.trackResultSource = true;
    const auto run = [&](const QString &sql) {
        pane.startExecution(false, TransactionAction::None);
        QVERIFY(service.run(profile, sql, {}, options));
        QTRY_COMPARE_WITH_TIMEOUT(done.count(), 1, 5000);
        const auto outcome = qvariant_cast<QueryOutcome>(done.takeFirst().front());
        QVERIFY2(outcome.result.error.isEmpty(), qPrintable(outcome.result.error));
        pane.applyOutcome(outcome, {}, &profile);
    };
    const auto gridAt = [&](int index) -> QTableView * {
        QWidget *w = pane.resultTabs->widget(index);
        if (!w)
            return nullptr;
        if (auto *direct = qobject_cast<QTableView *>(w))
            return direct;
        if (auto *result = w->findChild<QTableView *>(QStringLiteral("resultTable")))
            return result;
        if (auto *pinned = w->findChild<QTableView *>(QStringLiteral("pinnedResultTable")))
            return pinned;
        return w->findChild<QTableView *>();
    };
    run("SELECT * FROM main.a; SELECT COUNT(*) FROM main.b; SELECT * FROM main.b;");
    QVERIFY(qobject_cast<DataGridModel*>(pane.table->model()));
    pane.resultTabs->setCurrentIndex(1);
    QVERIFY(gridAt(1));
    QVERIFY(!qobject_cast<DataGridModel*>(gridAt(1)->model()));
    QVERIFY(!pane.hasActiveResultEdits());
    pane.resultTabs->setCurrentIndex(2);
    auto *third = pane.activeResultGrid();
    QVERIFY(third && third == gridAt(2));
    auto *draft = qobject_cast<DataGridModel*>(third->model());
    QVERIFY(draft);
    QCOMPARE(draft->index(0, 1).data(Qt::EditRole).toString(), QString("right"));
    QVERIFY(draft->setData(draft->index(0, 1), "updated"));
    pane.resultTabs->setCurrentIndex(0);
    QVERIFY(pane.hasResultEdits());
    QVERIFY(!pane.hasActiveResultEdits());
    QVERIFY(qobject_cast<DataGridModel*>(pane.table->model()));
    QCOMPARE(qobject_cast<DataGridModel*>(pane.table->model())->pendingCount(), 0);
    pane.resultTabs->setCurrentIndex(2);
    QCOMPARE(third->model(), draft);
    QVERIFY(pane.hasActiveResultEdits());
    auto *edit = pane.resultTabs->currentWidget()->findChild<CachedQueryRowsEditor*>("queryResultEditor");
    QVERIFY(edit);
    edit->findChild<QToolButton*>("commitCachedQueryRows")->click();
    QTRY_COMPARE_WITH_TIMEOUT(committed.count(), 1, 5000);
    QTRY_VERIFY(!pane.hasResultEdits());
    QVERIFY(pane.editingResultRows());
    const auto saved = database->execute("SELECT a.label, b.label FROM a, b", {}, cancellation());
    QCOMPARE(saved.rows, (QVector<QVector<QVariant>>{{"left", "updated"}}));
    pane.resultTabs->setCurrentIndex(0);
    QVERIFY(qobject_cast<DataGridModel*>(pane.table->model()));
    run("SELECT 1; SELECT * FROM main.a;");
    QVERIFY(!qobject_cast<DataGridModel*>(pane.table->model()));
    pane.resultTabs->setCurrentIndex(1);
    QVERIFY(gridAt(1) && qobject_cast<DataGridModel*>(gridAt(1)->model()));
    QVERIFY(pane.editingResultRows());
    run("SELECT * FROM main.a; SELECT * FROM main.b;");
    QVERIFY(pane.editingResultRows());
    pane.resultTabs->setCurrentIndex(1);
    QVERIFY(gridAt(1) && qobject_cast<DataGridModel*>(gridAt(1)->model()));
    pane.resultTabs->setCurrentIndex(0);
    QVERIFY(qobject_cast<DataGridModel*>(pane.table->model()));
    run("SELECT * FROM main.a; UPDATE b SET label=label WHERE id=1;");
    QVERIFY(!pane.editingResultRows());
    run("SELECT * FROM main.a" + QString(4110, ' ') + " ORDER BY id; SELECT 1;");
    QVERIFY(!pane.editingResultRows());
}

void UiTest::queryResultEditsAndInsertsInTheExistingGrid() {
    using namespace quesail;
    QTemporaryDir directory;
    ConnectionProfile fixture;
    fixture.database = quesail::test::sqliteFixture(directory.path());
    auto database = connectDatabase(fixture);
    const auto cancel = cancellation();
    QVERIFY(database->execute("CREATE TABLE inline_rows(id INTEGER PRIMARY KEY, label TEXT NOT NULL DEFAULT 'default label')", {}, cancel).error.isEmpty());
    QVERIFY(database->execute("INSERT INTO inline_rows VALUES (1, 'first'), (2, 'second')", {}, cancel).error.isEmpty());

    MainWindow window(withSqliteFixture(directory.path()));
    window.resize(1250, 850);
    window.show();
    auto* tabs = window.findChild<QTabWidget*>("queryTabs");
    auto* pane = qobject_cast<QueryPane*>(tabs->currentWidget());
    auto* service = window.findChild<QueryService*>();
    QVERIFY(pane && service);
    QSignalSpy queried(service, &QueryService::completed);
    QSignalSpy committed(service, &QueryService::dataCommitCompleted);
    auto* source = pane->findChild<QToolButton*>("queryEditSourceTable");
    const auto run = [&](const QString& sql) { pane->editor->setPlainText(sql); pane->run->click(); };
    run("SELECT * FROM main.inline_rows;");
    QTRY_COMPARE(queried.size(), 1);
    QTRY_VERIFY(pane->editingResultRows());
    const auto tabCount = tabs->count();
    auto* grid = pane->table;
    QCOMPARE(tabs->count(), tabCount);
    QCOMPARE(pane->activeResultGrid(), static_cast<QTableView *>(grid));
    QVERIFY(!QApplication::activeModalWidget());
    QVERIFY(source->isHidden());
    auto* edit = pane->findChild<CachedQueryRowsEditor*>("queryResultEditor");
    QVERIFY(edit && edit->isVisible());
    QVERIFY(pane->run->isEnabled());
    pane->model->setSortColumn(0, Qt::DescendingOrder);
    pane->model->setFilter(ResultModel::Filter{0, ResultModel::FilterOperator::Equals, "2"});
    QTRY_COMPARE(qobject_cast<DataGridModel*>(grid->model())->rowCount(), 1);
    edit = pane->findChild<CachedQueryRowsEditor*>("queryResultEditor");
    QVERIFY(edit && edit->isVisible());
    auto* model = qobject_cast<DataGridModel*>(grid->model());
    QVERIFY(model);
    QCOMPARE(model->rowCount(), 1);
    QCOMPARE(model->index(0, 0).data(Qt::UserRole).toInt(), 2);

    const auto cell = model->index(0, 1);
    grid->setCurrentIndex(cell);
    const auto cellPoint = grid->visualRect(cell).center();
    QTest::mouseClick(grid->viewport(), Qt::LeftButton, Qt::NoModifier, cellPoint);
    QTest::mouseDClick(grid->viewport(), Qt::LeftButton, Qt::NoModifier, cellPoint);
    QTRY_VERIFY(grid->isEditingCell());
    auto* field = grid->findChild<QLineEdit*>();
    QVERIFY(field);
    field->setText("discard me");
    QTest::keyClick(field, Qt::Key_Return);
    QTRY_COMPARE(model->index(0, 1).data(Qt::EditRole).toString(), QString("discard me"));
    QVERIFY(!pane->run->isEnabled());
    edit->findChild<QToolButton*>("discardCachedQueryRows")->click();
    QCOMPARE(model->index(0, 1).data(Qt::EditRole).toString(), QString("second"));
    QVERIFY(pane->run->isEnabled());
    QVERIFY(model->setData(model->index(0, 1), "changed"));
    auto* add = edit->findChild<QToolButton*>("insertCachedQueryRow");
    auto* commit = edit->findChild<QToolButton*>("commitCachedQueryRows");
    QVERIFY(add && commit && add->isEnabled());
    add->click();
    QCOMPARE(model->rowCount(), 2);
    QVERIFY(model->setData(model->index(1, 0), 1));
    commit->click();
    QTRY_COMPARE(committed.size(), 1);
    QVERIFY(pane->editingResultRows());
    QCOMPARE(model->pendingCount(), 2);
    const auto original = database->execute("SELECT label FROM inline_rows WHERE id = 2", {}, cancel);
    QCOMPARE(original.rows.front().front().toString(), QString("second"));

    QVERIFY(model->setData(model->index(1, 0), 3));
    commit->click();
    QTRY_COMPARE(committed.size(), 2);
    // Server DEFAULT on the inserted row triggers an automatic single-SELECT refresh and keeps the grid editable.
    auto* editStatus = pane->findChild<QLabel*>("queryResultEditStatus");
    QVERIFY(editStatus);
    QTRY_VERIFY(pane->editingResultRows() && editStatus->text().contains(QStringLiteral("可继续编辑")));
    auto* refreshedEdit = pane->findChild<CachedQueryRowsEditor*>("queryResultEditor");
    QVERIFY(refreshedEdit && !refreshedEdit->busy());
    auto* refreshedModel = qobject_cast<DataGridModel*>(grid->model());
    QVERIFY(refreshedModel && refreshedModel->pendingCount() == 0);
    QCOMPARE(refreshedModel->rowCount(), 1);
    QCOMPARE(refreshedModel->index(0, 1).data(Qt::EditRole).toString(), QStringLiteral("changed"));
    QVERIFY(source->isHidden());
    QVERIFY(pane->summary->text().contains("已提交"));
    auto* footer = pane->findChild<QWidget*>("queryResultFooter");
    auto* statusStrip = pane->findChild<QWidget*>("queryResultStatusStrip");
    auto* selectionLabel = pane->findChild<QLabel*>("querySelectionSummary");
    auto* filteredLabel = pane->findChild<QLabel*>("queryFilteredResultCount");
    auto* resultHeader = pane->findChild<QWidget*>("resultHeader");
    auto* pageProgress = pane->findChild<QLabel*>("queryResultPageProgress");
    auto* totalRowLabel = pane->findChild<QLabel*>("queryResultRowCount");
    auto* firstPage = pane->findChild<QToolButton*>("firstResultPage");
    auto* prevPage = pane->findChild<QToolButton*>("previousResultPage");
    auto* nextPage = pane->findChild<QToolButton*>("nextResultPage");
    auto* lastPage = pane->findChild<QToolButton*>("lastResultPage");
    auto* pageSizeBox = pane->findChild<QComboBox*>("queryResultPageSize");
    auto* footerExport = pane->findChild<QToolButton*>("exportResultFooter");
    QVERIFY(footer && statusStrip && selectionLabel && filteredLabel && resultHeader &&
            pageProgress && totalRowLabel && firstPage && prevPage && nextPage && lastPage &&
            pageSizeBox && footerExport);
    QVERIFY(statusStrip->isVisible() && editStatus->isVisible());
    QVERIFY(editStatus->text().contains("已提交"));
    QVERIFY(footer->isVisible() && footerExport->isEnabled());
    QVERIFY(!resultHeader->isAncestorOf(selectionLabel));
    QVERIFY(!resultHeader->isAncestorOf(filteredLabel));
    QVERIFY(statusStrip->isAncestorOf(selectionLabel));
    QVERIFY(statusStrip->isAncestorOf(filteredLabel));
    QVERIFY(statusStrip->isAncestorOf(editStatus));
    QVERIFY(statusStrip->mapTo(pane, QPoint(0, 0)).y() < footer->mapTo(pane, QPoint(0, 0)).y());
    const auto saved = database->execute("SELECT label FROM inline_rows ORDER BY id", {}, cancel);
    QCOMPARE(saved.rows, (QVector<QVector<QVariant>>{{"first"}, {"changed"}, {"default label"}}));

    // Pure UPDATE commit continues editing in place without requiring query re-execution.
    QVERIFY(refreshedModel->setData(refreshedModel->index(0, 1), QStringLiteral("changed-again")));
    refreshedEdit->findChild<QToolButton*>("commitCachedQueryRows")->click();
    QTRY_COMPARE(committed.size(), 3);
    QVERIFY(pane->editingResultRows());
    QCOMPARE(refreshedModel->pendingCount(), 0);
    QVERIFY(editStatus->text().contains(QStringLiteral("可继续编辑")));
    const auto secondSaved = database->execute("SELECT label FROM inline_rows WHERE id = 2", {}, cancel);
    QCOMPARE(secondSaved.rows.front().front().toString(), QStringLiteral("changed-again"));
    QVERIFY(refreshedModel->setData(refreshedModel->index(0, 1), QStringLiteral("changed")));
    refreshedEdit->findChild<QToolButton*>("commitCachedQueryRows")->click();
    QTRY_COMPARE(committed.size(), 4);
    QCOMPARE(refreshedModel->pendingCount(), 0);

    run("SELECT * FROM main.inline_rows WHERE id = 100;");
    QTRY_COMPARE(queried.size(), 2);
    QCOMPARE(pane->model->rowCount(), 0);
    QTRY_VERIFY(pane->editingResultRows());
    auto* emptyEdit = pane->findChild<CachedQueryRowsEditor*>("queryResultEditor");
    QVERIFY(emptyEdit && emptyEdit->findChild<QToolButton*>("insertCachedQueryRow")->isEnabled());
    QVERIFY(!emptyEdit->findChild<QToolButton*>("closeCachedQueryRows"));
    QVERIFY(footer->isAncestorOf(emptyEdit));
    QVERIFY(emptyEdit->mapTo(pane, QPoint(0, 0)).y() >= grid->mapTo(pane, QPoint(0, 0)).y());
    QVERIFY(source->isHidden());

    // Populate 105 more rows (total 108) and verify bottom pagination, selection strip above footer,
    // and secondary result set footer controls without explicit enter/exit edit transitions.
    run("WITH RECURSIVE cnt(x) AS (SELECT 10 UNION ALL SELECT x + 1 FROM cnt WHERE x < 114) "
        "INSERT INTO main.inline_rows(id, label) SELECT x, 'row-' || x FROM cnt;");
    QTRY_COMPARE(queried.size(), 3);
    run("SELECT * FROM main.inline_rows;");
    QTRY_COMPARE(queried.size(), 4);
    QTRY_VERIFY(pane->editingResultRows());
    QVERIFY(source->isHidden());
    QCOMPARE(pane->model->totalViewRowCount(), 108);
    QCOMPARE(pane->model->rowCount(), 100);
    QCOMPARE(pageProgress->text(), QStringLiteral("第 1 / 2 页"));
    QCOMPARE(totalRowLabel->text(), QStringLiteral("108 行"));
    QVERIFY(!firstPage->isEnabled() && !prevPage->isEnabled());
    QVERIFY(nextPage->isEnabled() && lastPage->isEnabled());

    // Multi-cell selection places statistics in the strip above the footer, not top-right header.
    grid->selectionModel()->select(
        QItemSelection(grid->model()->index(0, 0), grid->model()->index(1, 1)),
        QItemSelectionModel::ClearAndSelect);
    QTRY_VERIFY(selectionLabel->isVisible() && !selectionLabel->text().isEmpty());
    QVERIFY(statusStrip->isVisible());

    // Navigate to Page 2 while staying inline-editable.
    nextPage->click();
    QTRY_VERIFY(pane->editingResultRows());
    auto* page2Model = qobject_cast<DataGridModel*>(grid->model());
    QVERIFY(page2Model);
    QCOMPARE(page2Model->rowCount(), 8);
    QCOMPARE(page2Model->headerData(0, Qt::Vertical, Qt::DisplayRole).toString(), QStringLiteral("101"));
    QCOMPARE(pageProgress->text(), QStringLiteral("第 2 / 2 页"));
    QVERIFY(firstPage->isEnabled() && prevPage->isEnabled());
    QVERIFY(!nextPage->isEnabled() && !lastPage->isEnabled());

    // Uncommitted edit blocks page navigation until discarded.
    QVERIFY(page2Model->setData(page2Model->index(0, 1), QStringLiteral("page2-dirty")));
    QVERIFY(!prevPage->isEnabled());
    auto* page2Edit = pane->findChild<CachedQueryRowsEditor*>("queryResultEditor");
    QVERIFY(page2Edit);
    page2Edit->findChild<QToolButton*>("discardCachedQueryRows")->click();
    QVERIFY(prevPage->isEnabled());

    // Changing page size shows all 108 rows on a single page.
    const int idx250 = pageSizeBox->findData(250);
    QVERIFY(idx250 >= 0);
    pageSizeBox->setCurrentIndex(idx250);
    emit pageSizeBox->activated(idx250);
    QTRY_VERIFY(pane->editingResultRows());
    QCOMPARE(pane->model->rowCount(), 108);
    QCOMPARE(pageProgress->text(), QStringLiteral("第 1 / 1 页"));

    // Multi-statement queries encapsulate per-result controls inside each result tab
    // and allow independent inline editing on every eligible result set.
    run("SELECT * FROM main.inline_rows; SELECT 1 AS alpha, 2 AS beta;");
    QTRY_COMPARE(queried.size(), 5);
    QVERIFY(pane->resultTabs->count() >= 3);
    auto* tab0 = pane->resultTabs->widget(0);
    auto* tab1 = pane->resultTabs->widget(1);
    QVERIFY(tab0 && tab1 && tab0 != tab1);
    pane->resultTabs->setCurrentWidget(tab1);
    auto* tab1Footer = tab1->findChild<QWidget*>("queryResultFooter");
    auto* tab1Header = tab1->findChild<QWidget*>("resultHeader");
    auto* tab1Export = tab1->findChild<QToolButton*>("exportResultFooter");
    auto* tab1Rows = tab1->findChild<QLabel*>("queryResultRowCount");
    QVERIFY(tab1Header && tab1Footer && tab1Export && tab1Rows);
    QVERIFY(tab1Header->isVisible() && tab1Footer->isVisible() && tab1Export->isEnabled());
    QCOMPARE(tab1Rows->text(), QStringLiteral("1 行"));
    QVERIFY(!tab1->findChild<CachedQueryRowsEditor*>("queryResultEditor"));

    // Non-result tabs (消息) do not show result headers/footers/status strips.
    pane->resultTabs->setCurrentWidget(pane->messages);
    QVERIFY(!tab0->findChild<QWidget*>("resultHeader")->isVisible());
    QVERIFY(!tab1Header->isVisible());
    QVERIFY(!tab1Footer->isVisible());

    // Same-table multi-statement query: both tabs are independently editable and filtered.
    run("SELECT * FROM main.inline_rows; SELECT * FROM main.inline_rows;");
    QTRY_COMPARE(queried.size(), 6);
    QVERIFY(pane->resultTabs->count() >= 3);
    auto* page0 = pane->resultTabs->widget(0);
    auto* page1 = pane->resultTabs->widget(1);
    QVERIFY(page0 && page1 && page0 != page1);
    QTRY_VERIFY(page0->findChild<CachedQueryRowsEditor*>("queryResultEditor") != nullptr);

    // Filter page0 independently; verify page0 shrinks to 1 row before inspecting page1.
    auto* filterCol0 = page0->findChild<QComboBox*>("queryResultInlineFilterColumn");
    auto* filterOp0 = page0->findChild<QComboBox*>("queryResultInlineFilterOp");
    auto* filterVal0 = page0->findChild<QLineEdit*>("queryResultInlineFilterValue");
    auto* filterApply0 = page0->findChild<QToolButton*>("applyQueryResultInlineFilter");
    QVERIFY(filterCol0 && filterOp0 && filterVal0 && filterApply0);
    const int col0Idx = filterCol0->findData(0);
    const int eqOpIdx = filterOp0->findData(int(quesail::DataFilter::Equal));
    QVERIFY(col0Idx >= 0 && eqOpIdx >= 0);
    filterCol0->setCurrentIndex(col0Idx);
    filterOp0->setCurrentIndex(eqOpIdx);
    filterVal0->setText(QStringLiteral("1"));
    filterApply0->click();
    QTRY_COMPARE(pane->table->model()->rowCount(), 1);

    // Switching to page1 lazily initializes it with its own un-filtered grid AND active inline editor.
    pane->resultTabs->setCurrentWidget(page1);
    QTRY_VERIFY(page1->findChild<CachedQueryRowsEditor*>("queryResultEditor") != nullptr);
    auto* grid1 = pane->activeResultGrid();
    QVERIFY(grid1 && grid1 != pane->table);
    auto* editModel1 = qobject_cast<DataGridModel*>(grid1->model());
    QVERIFY(editModel1);
    QVERIFY(editModel1->rowCount() > 1);
    auto* filterBar1 = page1->findChild<QWidget*>("queryResultFilterBar");
    auto* filterVal1 = page1->findChild<QLineEdit*>("queryResultInlineFilterValue");
    QVERIFY(filterBar1 && filterBar1->isVisible());
    QVERIFY(filterVal1 && filterVal1->text().isEmpty());

    // Committing an edit in page1 persists to DB, keeps page1 editable in place for follow-up edits,
    // and invalidates sibling page0's snapshot.
    QVERIFY(editModel1->setData(editModel1->index(0, 1), QStringLiteral("multi-edited")));
    auto* edit1 = page1->findChild<CachedQueryRowsEditor*>("queryResultEditor");
    QVERIFY(edit1);
    edit1->findChild<QToolButton*>("commitCachedQueryRows")->click();
    QTRY_COMPARE(committed.size(), 5);
    QVERIFY(page1->findChild<CachedQueryRowsEditor*>("queryResultEditor") == edit1);
    QCOMPARE(editModel1->pendingCount(), 0);
    auto* page1EditStatus = page1->findChild<QLabel*>("queryResultEditStatus");
    QVERIFY(page1EditStatus && page1EditStatus->text().contains(QStringLiteral("可继续编辑")));
    const auto multiSaved = database->execute("SELECT label FROM inline_rows ORDER BY id LIMIT 1", {}, cancel);
    QCOMPARE(multiSaved.rows.front().front().toString(), QStringLiteral("multi-edited"));

    QVERIFY(editModel1->setData(editModel1->index(0, 1), QStringLiteral("multi-edited-2")));
    edit1->findChild<QToolButton*>("commitCachedQueryRows")->click();
    QTRY_COMPARE(committed.size(), 6);
    QCOMPARE(editModel1->pendingCount(), 0);
    const auto multiSaved2 = database->execute("SELECT label FROM inline_rows ORDER BY id LIMIT 1", {}, cancel);
    QCOMPARE(multiSaved2.rows.front().front().toString(), QStringLiteral("multi-edited-2"));

    pane->resultTabs->setCurrentWidget(page0);
    QVERIFY(!page0->findChild<CachedQueryRowsEditor*>("queryResultEditor"));
    auto* page0EditStatus = page0->findChild<QLabel*>("queryResultEditStatus");
    QVERIFY(page0EditStatus && page0EditStatus->text().contains(QStringLiteral("过期")));
}

void UiTest::queryResultOpensFreshScopedTableDataWithItsFilter() {
    QTemporaryDir directory;
    quesail::ConnectionProfile fixture;
    fixture.database = quesail::test::sqliteFixture(directory.path());
    auto database = quesail::connectDatabase(fixture);
    const auto cancel = quesail::cancellation();
    QVERIFY(database->execute("CREATE TABLE orders_preview(id INTEGER)", {}, cancel).error.isEmpty());
    QVERIFY(database->execute("INSERT INTO orders_preview VALUES (1), (2)", {}, cancel).error.isEmpty());
    database.reset();
    MainWindow window(withSqliteFixture(directory.path()));
    window.resize(1100, 760);
    window.show();
    auto* tabs = window.findChild<QTabWidget*>("queryTabs");
    auto* service = window.findChild<quesail::QueryService*>();
    QVERIFY(tabs && service);
    auto* pane = qobject_cast<QueryPane*>(tabs->currentWidget());
    QVERIFY(pane);
    auto* source = pane->findChild<QToolButton*>("queryEditSourceTable");
    QVERIFY(source && source->isHidden());
    QSignalSpy finished(service, &quesail::QueryService::completed);
    const auto run = [&](const QString& sql) {
        pane->editor->setPlainText(sql);
        pane->run->click();
    };
    run("SELECT * FROM main.orders_preview WHERE id IN (1, 2) AND (id > 1);");
    QTRY_COMPARE(finished.size(), 1);
    QCOMPARE(pane->model->rowCount(), 1);
    QVERIFY(source->isVisible());
    QVERIFY(source->isEnabled());
    QCOMPARE(source->text(), QString("编辑源表"));
    QVERIFY(source->toolTip().contains("orders_preview"));

    // Editing the SQL text after the run does not change the displayed result's target.
    pane->editor->setPlainText("SELECT * FROM customers;");
    source->click();
    auto* data = qobject_cast<DataPane*>(tabs->currentWidget());
    QVERIFY(data);
    QCOMPARE(data->tableNode().object, QString("orders_preview"));
    QCOMPARE(data->tableNode().schema, QString("main"));
    QTRY_VERIFY(data->isLoaded());
    QCOMPARE(data->cachedRows().rows.size(), 1);
    QCOMPARE(data->cachedRows().rows.front().front().toInt(), 2);
    QCOMPARE(data->viewSettings()["filterExpression"].toString(), QString("id IN (1, 2) AND (id > 1)"));

    tabs->setCurrentWidget(pane);
    run("SELECT * FROM orders JOIN customers ON customers.id = orders.customer_id;");
    QTRY_COMPARE(finished.size(), 2);
    QVERIFY(source->isHidden());
    run("SELECT * FROM orders WHERE abs(id) = 1;");
    QTRY_COMPARE(finished.size(), 3);
    QVERIFY(source->isHidden());
    QTimer confirmTemporaryTable;
    connect(&confirmTemporaryTable, &QTimer::timeout, &window, [&] {
        auto* dialog = window.findChild<quesail::ui::MessageDialog*>("confirmQuerySafety");
        if (dialog && dialog->isVisible()) {
            confirmTemporaryTable.stop();
            dialog->findChild<QPushButton*>("executeRiskySql")->click();
        }
    });
    confirmTemporaryTable.start(10);
    run("CREATE TEMP TABLE orders(id INTEGER PRIMARY KEY);");
    QTRY_COMPARE(finished.size(), 4);
    run("SELECT * FROM orders;");
    QTRY_COMPARE(finished.size(), 5);
    QVERIFY(source->isHidden());
}

void UiTest::dataPaneObjectToolsStayScopedToItsTable() {
    QTemporaryDir directory;
    MainWindow window(withSqliteFixture(directory.path()));
    window.show();
    auto* tree = window.findChild<QTreeWidget*>("connectionTree");
    auto* connection = tree->topLevelItem(0);
    connection->setExpanded(true);
    QTRY_COMPARE(connection->childCount(), 1);
    auto* database = connection->child(0);
    database->setExpanded(true);
    QTRY_VERIFY(database->childCount() > 0);
    auto* tables = database->child(0);
    tables->setExpanded(true);
    QTRY_COMPARE(tables->childCount(), 2);
    auto* customers = tables->child(0);
    QCOMPARE(customers->text(0), QString("customers"));
    tree->itemDoubleClicked(customers, 0);
    tree->setCurrentItem(tables->child(1));
    auto* tabs = window.findChild<QTabWidget*>("queryTabs");
    auto* pane = qobject_cast<DataPane*>(tabs->currentWidget());
    QVERIFY(pane);
    QTRY_VERIFY(pane->isLoaded());

    auto* structure = pane->findChild<QToolButton*>("dataEditTableStructure");
    QVERIFY(structure);
    QVERIFY(structure->isEnabled());
    structure->click();
    auto* table = qobject_cast<TablePane*>(tabs->currentWidget());
    QVERIFY(table);
    QCOMPARE(table->tableNode().object, QString("customers"));
    QTRY_VERIFY(table->originalDefinition().detailsLoaded);
    tabs->setCurrentWidget(pane);
    const int tabCount = tabs->count();
    structure->click();
    QCOMPARE(tabs->currentWidget(), table);
    QCOMPARE(tabs->count(), tabCount);

    tabs->setCurrentWidget(pane);
    auto* properties = pane->findChild<QToolButton*>("dataShowTableProperties");
    QVERIFY(properties);
    properties->click();
    auto* details = window.findChild<QDialog*>("objectPropertiesDialog");
    QVERIFY(details);
    QVERIFY(details->windowTitle().startsWith("customers"));
    auto* grid = details->findChild<QTableView*>("objectPropertiesGrid");
    QTRY_VERIFY(grid->model()->rowCount() > 2);
    details->close();
    auto* service = window.findChild<quesail::QueryService*>();
    QTRY_VERIFY(!service->busy());

    auto* tools = pane->findChild<QToolButton*>("dataTableTools");
    QVERIFY(tools);
    QVERIFY(tools->menu());
    const auto actions = tools->menu()->actions();
    const auto import = std::find_if(actions.cbegin(), actions.cend(), [](const auto* action) {
        return action->text() == "导入向导";
    });
    QVERIFY(import != actions.cend());
    QVERIFY((*import)->isEnabled());
    (*import)->trigger();
    auto* task = window.findChild<QDialog*>("tableTaskDialog");
    QVERIFY(task);
    QCOMPARE(task->findChild<QComboBox*>("taskTable")->currentText(), QString("customers"));
    task->reject();

    auto* model = qobject_cast<DataGridModel*>(pane->findChild<QTableView*>("dataGrid")->model());
    QVERIFY(model);
    model->addRow();
    QVERIFY(pane->dirty());
    QVERIFY(!(*import)->isEnabled());
    model->discard();
    QVERIFY((*import)->isEnabled());
}

void UiTest::tableDataBulkDeleteAndAutomaticRefreshKeepDraftsSafe() {
    QTemporaryDir directory;
    quesail::ConnectionProfile profile;
    profile.id = "owned-grid";
    profile.database = quesail::test::sqliteFixture(directory.path());
    auto db = quesail::connectDatabase(profile);
    const auto token = quesail::cancellation();
    QVERIFY(db->execute("CREATE TABLE owned_grid(id INTEGER PRIMARY KEY, note TEXT)", {}, token).error.isEmpty());
    QVERIFY(db->execute("INSERT INTO owned_grid VALUES (1, 'a'), (2, 'b'), (3, 'c')", {}, token).error.isEmpty());
    quesail::CatalogNode object;
    object.kind = "table";
    object.name = object.object = "owned_grid";
    quesail::QueryService service;
    int credentialRequests = 0;
    DataPane pane(profile, object, service, [&] {
        ++credentialRequests;
        return std::optional{profile};
    });
    pane.show();
    QSignalSpy loaded(&service, &quesail::QueryService::dataPageCompleted);
    pane.requestRefresh();
    QTRY_VERIFY_WITH_TIMEOUT(pane.isLoaded(), 3000);
    auto* grid = pane.findChild<QTableView*>("dataGrid");
    auto* model = qobject_cast<DataGridModel*>(grid->model());
    QVERIFY(model && model->editable);
    auto* autoRefresh = pane.findChild<QToolButton*>("dataAutoRefresh");
    auto* timer = pane.findChild<QTimer*>("tableDataRefreshTimer");
    auto* remove = pane.findChild<QToolButton*>("deleteDataRow");
    auto* discard = pane.findChild<QToolButton*>("discardData");
    QVERIFY(autoRefresh && timer && remove && discard);
    for (auto* action : autoRefresh->menu()->actions())
        if (action->data().toInt() == 5)
            action->trigger();
    QVERIFY(timer->isActive());
    const int manualAuthCount = credentialRequests;

    model->addRow();
    grid->selectionModel()->clearSelection();
    grid->selectionModel()->select(model->index(0, 0), QItemSelectionModel::Select);
    grid->selectionModel()->select(model->index(2, 1), QItemSelectionModel::Select);
    grid->selectionModel()->select(model->index(3, 0), QItemSelectionModel::Select);
    remove->click();
    QCOMPARE(model->rowCount(), 3);
    QCOMPARE(model->rows[0].state, quesail::DataRowState::Deleted);
    QCOMPARE(model->rows[1].state, quesail::DataRowState::Clean);
    QCOMPARE(model->rows[2].state, quesail::DataRowState::Deleted);
    QCOMPARE(db->execute("SELECT count(*) FROM owned_grid", {}, token).rows[0][0].toInt(), 3);

    QVERIFY(db->execute("INSERT INTO owned_grid VALUES(4, 'new')", {}, token).error.isEmpty());
    timer->start(20);
    QTest::qWait(100);
    QCOMPARE(loaded.count(), 1);
    QVERIFY(pane.dirty());
    discard->click();
    QTRY_COMPARE_WITH_TIMEOUT(model->rowCount(), 4, 3000);
    QCOMPARE(credentialRequests, manualAuthCount);
    pane.stopAutomaticRefresh();
    QVERIFY(!timer->isActive());
}

void UiTest::initialDatabaseListUsesCurrentDraftAndLeavesItEditable() {
    using namespace quesail;
    bool configured = false;
    const auto port = qEnvironmentVariableIntValue("QUESAIL_TEST_OCEANBASE_MYSQL_PORT", &configured);
    if (!configured) QSKIP("Requires a disposable OceanBase CE fixture");
    ConnectionProfile profile;
    profile.driver = DatabaseKind::OceanBase;
    profile.name = "Owned OceanBase connection";
    profile.host = "127.0.0.1";
    profile.port = port;
    profile.user = "root@test";
    profile.database = "draft_database";
    profile.tls = false;
    profile.credentialSource = CredentialSource::Passwordless;
    QueryService service;
    ConnectionDialog dialog(profile, true, {}, service);
    dialog.show();
    auto* field = dialog.findChild<QLineEdit*>("initialDatabase");
    auto* refresh = dialog.findChild<QToolButton*>("loadInitialDatabases");
    QVERIFY(field && refresh && field->completer());
    QSignalSpy completed(&service, &QueryService::catalogCompleted);
    refresh->click();
    QTRY_COMPARE_WITH_TIMEOUT(completed.count(), 1, 8000);
    QVERIFY(!field->isReadOnly());
    QCOMPARE(field->text(), QString("draft_database"));
    const auto* names = field->completer()->model();
    const auto hasDatabase = [&](const QString& name) {
        for (int row = 0; row < names->rowCount(); ++row)
            if (names->index(row, 0).data().toString() == name) return true;
        return false;
    };
    QVERIFY(hasDatabase("test"));
    field->setText("manual_selection");
    QCOMPARE(dialog.profile().database, QString("manual_selection"));
    refresh->click();
    QTRY_COMPARE_WITH_TIMEOUT(completed.count(), 2, 8000);
    QCOMPARE(field->text(), QString("manual_selection"));
    QCOMPARE(service.sessionCount(), 0);
}

void UiTest::connectionDraftCanBeTestedWithoutOpeningOrSavingIt() {
    QTemporaryDir dir;quesail::ConnectionProfile profile;profile.id="test-only";profile.name="Test draft";profile.database=quesail::test::sqliteFixture(dir.path());
    quesail::QueryService service;
    bool injectLongError = false;
    const auto longError = QString("Connection refused\n") +
        QString("Driver diagnostic detail ").repeated(90) + "last diagnostic";
    connect(&service, &quesail::QueryService::connectionTestCompleted, &service,
            [&](const QString& id, quesail::QueryOutcome outcome) {
        if (!injectLongError) return;
        injectLongError = false;
        outcome.result.error = longError;
        emit service.connectionTestCompleted(id, outcome);
    });
    ConnectionDialog dialog(profile, false, {}, service);
    dialog.show();
    QCoreApplication::processEvents();
    auto* test = dialog.findChild<QPushButton*>("testConnection");
    auto* status = dialog.findChild<QLabel*>("connectionTestResult");
    auto* tabs = dialog.findChild<QTabWidget*>("connectionSettingsTabs");
    auto* name = dialog.findChild<QLineEdit*>("connectionName");
    QVERIFY(test && status && tabs && name);
    const auto initialTabs = tabs->geometry();
    const auto initialButtons = test->geometry();
    const auto initialStatus = status->geometry();
    test->click();
    QVERIFY(!test->isEnabled());
    QVERIFY(tabs->isEnabled());
    QCOMPARE(tabs->geometry(), initialTabs);
    QCOMPARE(status->geometry(), initialStatus);
    QTRY_VERIFY_WITH_TIMEOUT(status->text().startsWith("连接成功"), 3000);

    injectLongError = true;
    test->click();
    QTRY_VERIFY_WITH_TIMEOUT(status->text().startsWith("连接失败：Connection refused "), 3000);
    QVERIFY(status->text().endsWith(QChar(0x2026)));
    QVERIFY(!status->text().contains('\n'));
    QVERIFY(status->toolTip().contains("last diagnostic"));
    QCOMPARE(tabs->geometry(), initialTabs);
    QCOMPARE(test->geometry(), initialButtons);
    QCOMPARE(status->geometry(), initialStatus);
    const auto preview = qEnvironmentVariable("QUESAIL_CONNECTION_FORM_PREVIEW_DIR");
    if (!preview.isEmpty())
        QVERIFY(dialog.grab().save(QDir(preview).filePath("connection-status.png")));

    test->click();
    name->setText("Changed during the test");
    QTRY_COMPARE_WITH_TIMEOUT(status->text(), QString("连接设置已修改，请重新测试。"), 3000);
    QCOMPARE(service.sessionCount(),0);QVERIFY(!service.isConnected(profile.id));
    auto* path=dialog.findChild<QLineEdit*>("databasePath");path->setText(dir.filePath("missing.db"));
    auto* save=dialog.findChild<QPushButton*>("saveConnection");QVERIFY(save);save->click();QVERIFY(dialog.isVisible());QVERIFY(!QFileInfo::exists(path->text()));
    dialog.findChild<QPushButton*>("connectionBack")->click();dialog.findChild<QToolButton*>("choose_mysql")->click();dialog.findChild<QPushButton*>("connectionNext")->click();dialog.findChild<QLineEdit*>("initialDatabase")->clear();
    QCOMPARE(dialog.findChild<QSpinBox*>("connectionPort")->value(),3306);
    save->click();QCOMPARE(dialog.result(),int(QDialog::Accepted));QVERIFY(dialog.profile().database.isEmpty());
}

void UiTest::connectionSettingsRoundTripAndTunnelExclusion(){
    using namespace quesail;ConnectionProfile p;p.driver=DatabaseKind::PostgreSQL;p.name="Owned PG";p.database="postgres";p.host="db.example";p.advanced.readTimeout=0;p.advanced.connectTimeout=12;p.notes="连接备注";p.ssl.serverName="tls.example";QueryService service;ConnectionDialog dialog(p,true,{},service);dialog.show();auto* tabs=dialog.findChild<QTabWidget*>("connectionSettingsTabs");QStringList labels;for(int i=0;i<tabs->count();++i)labels<<tabs->tabText(i);QCOMPARE(labels,QStringList({"常规","高级","SSL","SSH","HTTP","备注"}));auto actual=dialog.profile();QCOMPARE(actual.notes,p.notes);QCOMPARE(actual.advanced,p.advanced);QCOMPARE(actual.ssl,p.ssl);
    auto* ssh=dialog.findChild<QCheckBox*>("connection_useSsh");auto* http=dialog.findChild<QCheckBox*>("connection_useHttp");ssh->setChecked(true);QVERIFY(!http->isEnabled());ssh->setChecked(false);http->setChecked(true);QVERIFY(!ssh->isEnabled());QVERIFY(dialog.profile().http.enabled);QCOMPARE(service.sessionCount(),0);
    ConnectionProfile oracle;oracle.driver=DatabaseKind::Oracle;oracle.oracle.addressKind=OracleAddressKind::TNS;oracle.database="owned_tns";oracle.oracle.role=OracleRole::SysDBA;ConnectionDialog oracleDialog(oracle,true,{},service);QVERIFY(!oracleDialog.findChild<QLineEdit*>("connectionHost")->isEnabled());QCOMPARE(oracleDialog.profile().oracle.addressKind,OracleAddressKind::TNS);QCOMPARE(oracleDialog.profile().oracle.role,OracleRole::SysDBA);
}

void UiTest::oceanBaseTenantModeCanBeSelectedAndEdited() {
    using namespace quesail;
    using K=DatabaseKind;
    QueryService service;
    ConnectionProfile initial;
    ConnectionDialog dialog(initial,false,{},service,nullptr,true);
    dialog.show();
    auto* card=dialog.findChild<QToolButton*>("choose_oceanbase");
    auto* next=dialog.findChild<QPushButton*>("connectionNext");
    QVERIFY(card && next);
    card->click();next->click();
    auto* mode=dialog.findChild<QComboBox*>("oceanBaseTenantMode");
    QVERIFY(mode && mode->isVisible());
    const auto* hint = dialog.findChild<QLabel*>("oceanBaseTenantModeHelp");
    QVERIFY(hint && hint->isVisible());
    QVERIFY(hint->toolTip().contains("MySQL"));
    QVERIFY(hint->toolTip().contains("Oracle"));
    const auto* badge = dialog.findChild<QLabel*>("connectionBadge");
    QVERIFY(badge);
    const auto original = quesail::ui::databaseIcon(K::OceanBase).pixmap(QSize(31, 31)).toImage();
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    QCOMPARE(badge->pixmap().toImage(), original);
#else
    QCOMPARE(badge->pixmap(Qt::ReturnByValue).toImage(), original);
#endif
    const auto preview = qEnvironmentVariable("QUESAIL_CONNECTION_FORM_PREVIEW_DIR");
    if (!preview.isEmpty()) {
        QCoreApplication::processEvents();
        QVERIFY(dialog.grab().save(QDir(preview).filePath("connection-oceanbase.png")));
    }
    QCOMPARE(dialog.profile().driver,K::OceanBase);
    QCOMPARE(dialog.profile().port,2881);
    dialog.findChild<QLineEdit*>("connectionHost")->setText("test.example");
    dialog.findChild<QSpinBox*>("connectionPort")->setValue(3881);
    dialog.findChild<QLineEdit*>("connectionUser")->setText("mysql_user@test");
    dialog.findChild<QLineEdit*>("connectionPassword")->setText("fixture-draft");
    mode->setCurrentIndex(1);
    auto oracle=dialog.profile();
    QCOMPARE(oracle.driver,K::OceanBaseOracle);
    QCOMPARE(oracle.host,QString("test.example"));
    QCOMPARE(oracle.port,3881);
    QVERIFY(oracle.user.isEmpty());
    QVERIFY(oracle.password.isEmpty());
    QVERIFY(oracle.database.isEmpty());
    QVERIFY(!dialog.findChild<QLineEdit*>("databasePath")->isVisible());
    mode->setCurrentIndex(0);
    QCOMPARE(dialog.profile().user,QString("mysql_user@test"));
    QCOMPARE(dialog.profile().password,QString("fixture-draft"));
    mode->setCurrentIndex(1);
    dialog.findChild<QLineEdit*>("connectionUser")->setText("APP@tenant");
    oracle=dialog.profile();
    ConnectionDialog edit(oracle,true,{},service);
    edit.show();
    QVERIFY(!edit.findChild<QPushButton*>("connectionNext"));
    auto* savedMode=edit.findChild<QComboBox*>("oceanBaseTenantMode");
    QVERIFY(savedMode && savedMode->isVisible());
    QCOMPARE(savedMode->currentIndex(),1);
    QCOMPARE(edit.profile().driver,K::OceanBaseOracle);
    QCOMPARE(edit.profile().user,QString("APP@tenant"));
    QCOMPARE(service.sessionCount(),0);
}

void UiTest::damengConnectionKeepsSslAndSshOptions() {
    quesail::ConnectionProfile profile;
    profile.driver = quesail::DatabaseKind::Dameng;
    profile.tls = false;
    quesail::QueryService service;
    ConnectionDialog dialog(profile, true, {}, service);
    dialog.show();
    auto* tabs = dialog.findChild<QTabWidget*>("connectionSettingsTabs");
    QStringList labels;
    for (int i = 0; i < tabs->count(); ++i)
        labels << tabs->tabText(i);
    QCOMPARE(labels, QStringList({"常规","高级","SSL","SSH","代理","备注"}));
    tabs->setCurrentIndex(labels.indexOf("SSL"));
    auto* tls = dialog.findChild<QCheckBox*>("connectionTls");
    auto* store = dialog.findChild<QLineEdit*>("connection_damengKeystoreDirectory");
    auto* password = dialog.findChild<QLineEdit*>("connection_damengKeystorePassword");
    QVERIFY(store && store->isVisible());
    QVERIFY(!store->isEnabled());
    QVERIFY(password && password->echoMode() == QLineEdit::Password);
    QVERIFY(!dialog.findChild<QComboBox*>("connection_sslVerification")->isVisible());
    tls->setChecked(true);
    QVERIFY(store->isEnabled());
    store->setText("/fixtures/client");
    password->setText("fixture-secret");
    dialog.findChild<QCheckBox*>("connection_saveDamengKeystorePassword")->setChecked(true);
    if (auto* ssh = dialog.findChild<QCheckBox*>("connection_useSsh")) {
        ssh->setChecked(true);
        QVERIFY(dialog.profile().ssh.enabled);
    }
    const auto configured = dialog.profile();
    QVERIFY(configured.tls);
    QCOMPARE(configured.ssl.damengKeystoreDirectory, "/fixtures/client");
    QCOMPARE(configured.ssl.damengKeystorePassword, "fixture-secret");
    QVERIFY(configured.ssl.saveDamengKeystorePassword);
    tls->setChecked(false);
    QVERIFY(!dialog.profile().ssl.saveDamengKeystorePassword);
}

void UiTest::connectionWizardPreservesDraftsAndFiltersTypes() {
    class BackButtonWindowProbe : public QObject {
    public:
        bool opened = false;
        bool eventFilter(QObject* object, QEvent* event) override {
            if (event->type() == QEvent::Show && object->objectName() == "connectionBack") {
                auto* button = qobject_cast<QPushButton*>(object);
                opened |= button && button->isWindow();
            }
            return false;
        }
    } backButtonProbe;
    qApp->installEventFilter(&backButtonProbe);
    QTemporaryDir dir;quesail::ConnectionProfile p;p.database=quesail::test::sqliteFixture(dir.path());
    quesail::QueryService service;ConnectionDialog dialog(p,false,{},service,nullptr,true);dialog.show();
    QVERIFY(!dialog.findChild<QTabWidget*>("connectionSettingsTabs"));
    auto* cardScroll = dialog.findChild<QScrollArea*>("connectionCardScroll");
    QVERIFY(cardScroll);
    const auto drivers = quesail::driverRegistry();
    const auto cards = cardScroll->widget()->findChildren<QToolButton *>();
    // OceanBase's two driver modes share one card.
    QCOMPARE(cards.size(), drivers.size() - 1);
    for (const auto &driver : drivers) {
        if (driver.id == quesail::DatabaseKind::OceanBaseOracle)
            continue;
        const auto cardId = "choose_" + quesail::databaseKindKey(driver.id);
        QVERIFY2(cardScroll->widget()->findChild<QToolButton *>(cardId),
                 qPrintable(cardId));
    }
    auto* typeCount = dialog.findChild<QLabel *>("connectionTypeCount");
    QVERIFY(typeCount);
    const auto totalLabel = QString("%1 个连接类型").arg(cards.size());
    QCOMPARE(typeCount->text(), totalLabel);
    auto* categories = dialog.findChild<QListWidget *>("connectionCategories");
    QVERIFY(categories);
    QCOMPARE(categories->currentRow(), 0);
    QCOMPARE(categories->item(0)->text(), QString("全部"));
    QSet<QString> categorized;
    for (int row = 1; row < categories->count(); ++row) {
        categories->setCurrentRow(row);
        bool hasCards = false;
        for (auto* card : cards) {
            if (!card->isVisible())
                continue;
            hasCards = true;
            QVERIFY2(!categorized.contains(card->objectName()), qPrintable(card->objectName()));
            categorized.insert(card->objectName());
        }
        QVERIFY2(hasCards, qPrintable(categories->item(row)->text()));
    }
    QCOMPARE(categorized.size(), cards.size());
    categories->setCurrentRow(0);
    QCOMPARE(typeCount->text(), totalLabel);
    auto* scrollbar = cardScroll->verticalScrollBar();
    QVERIFY(scrollbar->isVisible());
    QVERIFY(scrollbar->isEnabled());
    QVERIFY(scrollbar->maximum() > 0);
    const auto viewportSize = cardScroll->viewport()->size();
    QVERIFY(cardScroll->widget()->minimumSizeHint().width() <= viewportSize.width());
    QVERIFY(!cardScroll->horizontalScrollBar()->isVisible());
    scrollbar->setValue(scrollbar->maximum());
    QCOMPARE(scrollbar->value(), scrollbar->maximum());
    scrollbar->setValue(scrollbar->minimum());
    auto* next=dialog.findChild<QPushButton*>("connectionNext");QVERIFY(!next->isEnabled());QTest::keyClick(&dialog,Qt::Key_Return);QVERIFY(dialog.isVisible());QCOMPARE(dialog.result(),0);
    auto* selectionIcon = dialog.findChild<QLabel*>("connectionTypeSelectionIcon");
    QVERIFY(selectionIcon && !selectionIcon->isVisible());
    QVERIFY(!next->icon().pixmap(next->iconSize(), QIcon::Disabled).isNull());
    if(!qEnvironmentVariableIsEmpty("QUESAIL_WIZARD_SCREENSHOT")){QApplication::processEvents();QVERIFY(dialog.grab().save(qEnvironmentVariable("QUESAIL_WIZARD_SCREENSHOT")));}
    auto* search=dialog.findChild<QLineEdit*>("connectionTypeSearch");
    const auto domestic = categories->findItems("国产数据库", Qt::MatchExactly);
    QCOMPARE(domestic.size(), 1);
    categories->setCurrentItem(domestic.front());
    auto* domesticChoice = dialog.findChild<QToolButton *>("choose_opentenbase");
    QVERIFY(domesticChoice && domesticChoice->isVisible());
    QVERIFY(!dialog.findChild<QToolButton *>("choose_mysql")->isVisible());
    domesticChoice->setChecked(true);
    QVERIFY(next->isEnabled());
    QVERIFY(selectionIcon->isVisible());
    search->setText("Snowflake");
    QCOMPARE(categories->currentRow(), 0);
    QVERIFY(!next->isEnabled());
    QVERIFY(!selectionIcon->isVisible());
    QVERIFY(dialog.findChild<QToolButton *>("choose_snowflake")->isVisible());
    QCOMPARE(typeCount->text(), QString("显示 1 / %1 个连接类型").arg(cards.size()));
    const auto longName = quesail::databaseKindName(quesail::DatabaseKind::SpannerPostgres);
    search->setText(longName);
    auto* spanner = dialog.findChild<QToolButton *>("choose_spanner-postgresql");
    QVERIFY(spanner->isVisible());
    QCOMPARE(spanner->text(), longName);
    QCOMPARE(spanner->toolTip(), longName);
    search->clear();
    QCOMPARE(typeCount->text(), totalLabel);
    search->setText("duckdb");
    QTRY_COMPARE(scrollbar->maximum(), 0);
    QVERIFY(!scrollbar->isEnabled());
    if (!scrollbar->style()->styleHint(QStyle::SH_ScrollBar_Transient, nullptr, scrollbar))
        QVERIFY(scrollbar->isVisible());
    QCOMPARE(cardScroll->viewport()->size(), viewportSize);
    search->setText("postgres");
    auto* pg=dialog.findChild<QToolButton*>("choose_postgres");QVERIFY(pg->isVisible());QVERIFY(!dialog.findChild<QToolButton*>("choose_mysql")->isVisible());
    QVERIFY(dialog.findChild<QToolButton*>("choose_kingbase")->isVisible());
    pg->setChecked(true);
    QVERIFY(next->isEnabled());
    QVERIFY(selectionIcon->isVisible());
    const auto preview = qEnvironmentVariable("QUESAIL_CONNECTION_FORM_PREVIEW_DIR");
    if (!preview.isEmpty()) {
        QApplication::processEvents();
        QVERIFY(dialog.grab().save(QDir(preview).filePath("connection-picker-selected.png")));
    }
    QVERIFY(!dialog.findChild<QTabWidget*>("connectionSettingsTabs"));
    QTest::keyClick(&dialog, Qt::Key_Return);
    QVERIFY(dialog.findChild<QTabWidget*>("connectionSettingsTabs"));
    QVERIFY(!backButtonProbe.opened);
    if(!qEnvironmentVariableIsEmpty("QUESAIL_PG_FORM_SCREENSHOT")){QApplication::processEvents();QVERIFY(dialog.grab().save(qEnvironmentVariable("QUESAIL_PG_FORM_SCREENSHOT")));}QCOMPARE(dialog.profile().driver,quesail::DatabaseKind::PostgreSQL);QCOMPARE(dialog.profile().port,5432);QCOMPARE(dialog.profile().database,QString("postgres"));
    auto* host=dialog.findChild<QLineEdit*>("connectionHost");host->setText("draft-host");
    dialog.findChild<QLineEdit*>("connectionPassword")->setText("draft-only");
    dialog.findChild<QPushButton*>("connectionBack")->click();search->clear();
    QTRY_VERIFY(scrollbar->isEnabled() && scrollbar->maximum() > 0);
    QCOMPARE(cardScroll->viewport()->size(), viewportSize);
    dialog.findChild<QToolButton*>("choose_mysql")->click();next->click();QCOMPARE(dialog.profile().port,3306);QVERIFY(dialog.profile().password.isEmpty());QCOMPARE(dialog.profile().user,QString("root"));
    dialog.findChild<QPushButton*>("connectionBack")->click();
    search->setText("TiDB");
    auto* tidb=dialog.findChild<QToolButton*>("choose_tidb");
    QVERIFY(tidb && tidb->isVisible());
    tidb->click();next->click();
    QCOMPARE(dialog.profile().driver,quesail::DatabaseKind::TiDB);
    QCOMPARE(dialog.profile().port,4000);
    QVERIFY(dialog.profile().password.isEmpty());
    search->clear();
    dialog.findChild<QPushButton*>("connectionBack")->click();pg->click();next->click();QCOMPARE(host->text(),QString("draft-host"));QCOMPARE(dialog.profile().password,QString("draft-only"));
    QCOMPARE(service.sessionCount(),0);dialog.reject();QVERIFY(!QFileInfo::exists(dir.filePath("quesail.sqlite")));
}

void UiTest::connectionPickerDoubleClickKeepsUnsupportedDatabasePageHidden() {
    using namespace quesail;
    QueryService service;
    ConnectionDialog dialog(ConnectionProfile{}, false, {}, service, nullptr, true);
    dialog.show();
    auto* search = dialog.findChild<QLineEdit*>("connectionTypeSearch");
    QVERIFY(search);
    search->setText("Neo4j");
    auto* neo4j = dialog.findChild<QToolButton*>("choose_neo4j");
    QVERIFY(neo4j && neo4j->isVisible());
    QTest::mouseDClick(neo4j, Qt::LeftButton, Qt::NoModifier, neo4j->rect().center());

    auto* tabs = dialog.findChild<QTabWidget*>("connectionSettingsTabs");
    auto* initialDatabase = dialog.findChild<QLineEdit*>("initialDatabase");
    QVERIFY(tabs && tabs->isVisible() && initialDatabase);
    QCOMPARE(dialog.profile().driver, DatabaseKind::Neo4j);
    for (int index = 0; index < tabs->count(); ++index) {
        QVERIFY(tabs->tabText(index) != QString("数据库"));
        tabs->setCurrentIndex(index);
        QVERIFY(!initialDatabase->isVisible());
    }
    QCOMPARE(service.sessionCount(), 0);
    const auto preview = qEnvironmentVariable("QUESAIL_WORKSPACE_POLISH_PREVIEW_DIR");
    if (!preview.isEmpty()) {
        tabs->setCurrentIndex(1);
        QCoreApplication::processEvents();
        QVERIFY(dialog.grab().save(QDir(preview).filePath("neo4j-advanced.png")));
    }
}

void UiTest::selectedConnectionLifecyclePreservesOtherConnectionsAndTabs() {
    QTemporaryDir dir;auto path=quesail::test::sqliteFixture(dir.path());quesail::ConnectionProfile a,b;a.id="owned-a";a.name="Owned A";a.database=path;b=a;b.id="owned-b";b.name="Owned B";
    quesail::ProfileStore store(dir.filePath("quesail.sqlite"));store.save({a,b});MainWindow window(withSqliteFixture(dir.path()));window.show();
    auto* tree=window.findChild<QTreeWidget*>("connectionTree");auto* itemA=tree->topLevelItem(1);auto* itemB=tree->topLevelItem(2);
    auto* open=window.findChild<QAction*>("menuOpenConnection");auto* close=window.findChild<QAction*>("menuCloseConnection");
    tree->setCurrentItem(itemA);QVERIFY(!open->isVisible());QVERIFY(!close->isEnabled());itemA->setExpanded(true);QTRY_VERIFY_WITH_TIMEOUT(itemA->data(0,Qt::UserRole+6).toBool(),3000);QTRY_COMPARE_WITH_TIMEOUT(itemA->childCount(),1,3000);
    tree->setCurrentItem(itemB);itemB->setExpanded(true);QTRY_VERIFY_WITH_TIMEOUT(itemB->data(0,Qt::UserRole+6).toBool(),3000);QTRY_COMPARE_WITH_TIMEOUT(itemB->childCount(),1,3000);auto* cachedB=itemB->child(0);
    tree->setCurrentItem(itemA);QVERIFY(!open->isVisible());QVERIFY(close->isEnabled());
    QTimer::singleShot(30,&window,[]{if(auto* box=qobject_cast<quesail::ui::MessageDialog*>(QApplication::activeModalWidget()))box->button(QMessageBox::Yes)->click();});close->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(!itemA->data(0,Qt::UserRole+6).toBool(),3000);QVERIFY(itemB->data(0,Qt::UserRole+6).toBool());QCOMPARE(itemB->child(0),cachedB);QVERIFY(!itemA->isExpanded());QCOMPARE(itemA->childCount(),1);
    QTimer::singleShot(30,&window,[]{if(auto* dlg=qobject_cast<QDialog*>(QApplication::activeModalWidget())){dlg->findChild<QLineEdit*>("renameConnectionInput")->setText("Owned A renamed");dlg->findChild<QPushButton*>("confirmRenameConnection")->click();}});
    window.findChild<QAction*>("menuRenameConnection")->trigger();QCOMPARE(itemA->text(0),QString("Owned A renamed"));QVERIFY(itemB->data(0,Qt::UserRole+6).toBool());QCOMPARE(itemB->child(0),cachedB);
    tree->setCurrentItem(itemB);QTimer::singleShot(30,&window,[]{if(auto* dialog=qobject_cast<QDialog*>(QApplication::activeModalWidget())){dialog->findChild<QLineEdit*>("connectionName")->setText("Owned B edited");dialog->findChild<QPushButton*>("saveConnection")->click();}});
    window.findChild<QAction*>("menuEditConnection")->trigger();QVERIFY(itemB->data(0,Qt::UserRole+6).toBool());QCOMPARE(itemB->child(0),cachedB);QCOMPARE(itemB->text(0),QString("Owned B edited"));
    tree->setCurrentItem(itemA);QTest::mouseClick(window.findChild<QToolButton*>("newQuery"),Qt::LeftButton);auto* tabs=window.findChild<QTabWidget*>("queryTabs");QCOMPARE(tabs->count(),2);
    QTimer::singleShot(30,&window,[]{if(auto* box=qobject_cast<quesail::ui::MessageDialog*>(QApplication::activeModalWidget()))box->button(QMessageBox::Yes)->click();});window.findChild<QAction*>("menuDeleteConnection")->trigger();
    QCOMPARE(tabs->count(),1);QCOMPARE(store.load().size(),2);QVERIFY(QFileInfo::exists(path));QVERIFY(itemB->data(0,Qt::UserRole+6).toBool());QCOMPARE(itemB->child(0),cachedB);
    tree->setCurrentItem(cachedB);QVERIFY(!open->isEnabled());QVERIFY(!close->isEnabled());QVERIFY(!window.findChild<QAction*>("menuEditConnection")->isEnabled());
    if(!qEnvironmentVariableIsEmpty("QUESAIL_CONNECTION_SCREENSHOT")){ConnectionDialog preview(b,true,{},*window.findChild<quesail::QueryService*>(),&window);preview.show();QApplication::processEvents();QVERIFY(preview.grab().save(qEnvironmentVariable("QUESAIL_CONNECTION_SCREENSHOT")));}
}

void UiTest::githubReleaseCheckUsesNumericVersionsAndIgnoresInvalidReleases_data() {
    QTest::addColumn<QByteArray>("response");
    QTest::addColumn<bool>("hasUpdate");
    QTest::addColumn<bool>("hasError");
    QTest::newRow("newer") << QByteArray(R"({"tag_name":"v0.53.100"})") << true << false;
    QTest::newRow("equal") << QByteArray(R"({"tag_name":"v0.53.93"})") << false << false;
    QTest::newRow("older") << QByteArray(R"({"tag_name":"v0.53.9"})") << false << false;
    QTest::newRow("preview") << QByteArray(R"({"tag_name":"v0.53.100","prerelease":true})") << false << true;
    QTest::newRow("invalid") << QByteArray(R"({"tag_name":"not-a-version"})") << false << true;
}

void UiTest::githubReleaseCheckUsesNumericVersionsAndIgnoresInvalidReleases() {
    QFETCH(QByteArray, response);
    QFETCH(bool, hasUpdate);
    QFETCH(bool, hasError);
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    int requests = 0;
    connect(&server, &QTcpServer::newConnection, &server, [&] {
        auto *socket = server.nextPendingConnection();
        connect(socket, &QTcpSocket::readyRead, socket, [&, socket] {
            if (!socket->readAll().startsWith("GET "))
                return;
            ++requests;
            socket->write("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: " +
                          QByteArray::number(response.size()) +
                          "\r\nConnection: close\r\n\r\n" + response);
            socket->disconnectFromHost();
        });
        connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
    });

    ReleaseChecker checker("0.53.93", QUrl(QString("http://127.0.0.1:%1/releases/latest").arg(server.serverPort())));
    std::optional<ReleaseCheckResult> result;
    connect(&checker, &ReleaseChecker::finished, this,
            [&](const ReleaseCheckResult &value) { result = value; });
    checker.check();
    checker.check();
    QVERIFY(!result.has_value());
    QTRY_VERIFY(result.has_value());
    QCOMPARE(requests, 1);
    QCOMPARE(!result->error.isEmpty(), hasError);
    QCOMPARE(!result->releasePage.isEmpty(), hasUpdate);
    if (hasUpdate)
        QCOMPARE(result->releasePage, QUrl("https://github.com/duhbbx/Quesail/releases/tag/v0.53.100"));
}

void UiTest::githubReleasePageUsesHeadAndIgnoresOldApiCooldown() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto store = quesail::localStorePath(directory.path());
    quesail::LocalStore(store).putDocument("github-update-retry-after",
        QByteArray::number(QDateTime::currentSecsSinceEpoch() + 3600));
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    QByteArray request;
    QByteArray location("https://github.com/duhbbx/Quesail/releases/tag/v0.59.10");
    connect(&server, &QTcpServer::newConnection, &server, [&] {
        auto *socket = server.nextPendingConnection();
        connect(socket, &QTcpSocket::readyRead, socket, [&, socket] {
            request += socket->readAll();
            if (!request.contains("\r\n\r\n")) return;
            socket->write("HTTP/1.1 302 Found\r\nLocation: " + location +
                          "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
            socket->disconnectFromHost();
        });
    });
    const QUrl endpoint(QString("http://127.0.0.1:%1/releases/latest").arg(server.serverPort()));
    ReleaseChecker checker("0.59.9", endpoint, store, ReleaseChecker::Source::PublicPage);
    std::optional<ReleaseCheckResult> result;
    connect(&checker, &ReleaseChecker::finished, this, [&](const auto &value) { result = value; });
    checker.check();
    QTRY_VERIFY(result.has_value());
    QVERIFY(request.startsWith("HEAD /releases/latest "));
    QVERIFY(result->error.isEmpty());
    QCOMPARE(result->latestVersion, QString("0.59.10"));
    QCOMPARE(result->releasePage, QUrl(QString::fromLatin1(location)));

    request.clear();
    result.reset();
    location = "https://github.com/another/repository/releases/tag/v0.99.0";
    checker.check();
    QTRY_VERIFY(result.has_value());
    QVERIFY(!result->error.isEmpty());
    QVERIFY(result->releasePage.isEmpty());
}

void UiTest::githubReleaseCheckHonorsCooldown_data() {
    QTest::addColumn<QByteArray>("status");
    QTest::addColumn<QByteArray>("headers");
    QTest::addColumn<QByteArray>("body");
    QTest::addColumn<int>("waitSeconds");
    QTest::newRow("primary") << QByteArray("403 Forbidden")
        << QByteArray("X-RateLimit-Remaining: 0\r\nX-RateLimit-Reset: %RESET%\r\n")
        << QByteArray("{}") << 300;
    QTest::newRow("retry-after") << QByteArray("429 Too Many Requests")
        << QByteArray("Retry-After: 120\r\n") << QByteArray("{}") << 120;
    QTest::newRow("secondary-without-headers") << QByteArray("403 Forbidden")
        << QByteArray() << QByteArray(R"({"message":"You have exceeded a secondary rate limit"})") << 60;
    QTest::newRow("unrelated-forbidden") << QByteArray("403 Forbidden")
        << QByteArray("X-RateLimit-Remaining: 34\r\n") << QByteArray(R"({"message":"Forbidden"})") << 0;
}

void UiTest::githubReleaseCheckHonorsCooldown() {
    QFETCH(QByteArray, status);
    QFETCH(QByteArray, headers);
    QFETCH(QByteArray, body);
    QFETCH(int, waitSeconds);
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto storePath = quesail::localStorePath(directory.path());
    const auto now = QDateTime::currentSecsSinceEpoch();
    headers.replace("%RESET%", QByteArray::number(now + 300));
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    const QUrl endpoint(QString("http://127.0.0.1:%1/releases/latest").arg(server.serverPort()));
    int requests = 0;
    connect(&server, &QTcpServer::newConnection, &server, [&] {
        auto* socket = server.nextPendingConnection();
        connect(socket, &QTcpSocket::readyRead, socket, [&, socket] {
            if (!socket->readAll().startsWith("GET "))
                return;
            ++requests;
            socket->write("HTTP/1.1 " + status + "\r\n" + headers + "Content-Length: " +
                          QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
            socket->disconnectFromHost();
        });
        connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
    });

    ReleaseChecker checker("0.54.99", endpoint, storePath);
    QString error;
    connect(&checker, &ReleaseChecker::finished, this,
            [&](const ReleaseCheckResult& result) { error = result.error; });
    checker.check();
    QTRY_VERIFY(!error.isEmpty());
    QCOMPARE(requests, 1);

    quesail::LocalStore store(storePath);
    const auto readCooldown = [&] { return store.document("github-update-retry-after"); };
    if (!waitSeconds) {
        QVERIFY(error.contains("HTTP 403"));
        QVERIFY(!readCooldown().has_value());
        return;
    }
    QVERIFY(error.contains("可在"));
    QTRY_VERIFY(readCooldown().has_value());
    const auto stored = readCooldown();
    const auto retryAt = stored->toLongLong();
    QVERIFY(retryAt >= now + waitSeconds);
    QVERIFY(retryAt <= QDateTime::currentSecsSinceEpoch() + waitSeconds);
    const auto limitMessage = error;
    error.clear();
    checker.check();
    QCOMPARE(error, limitMessage);
    QCOMPARE(requests, 1);

    ReleaseChecker restarted("0.54.99", endpoint, storePath);
    error.clear();
    connect(&restarted, &ReleaseChecker::finished, this,
            [&](const ReleaseCheckResult& result) { error = result.error; });
    restarted.check();
    QTRY_COMPARE(error, limitMessage);
    QCOMPARE(requests, 1);

    store.putDocument("github-update-retry-after", QByteArray::number(now - 1));
    ReleaseChecker expired("0.54.99", endpoint, storePath);
    connect(&expired, &ReleaseChecker::finished, this,
            [&](const ReleaseCheckResult& result) { error = result.error; });
    error.clear();
    expired.check();
    QTRY_VERIFY(!error.isEmpty());
    QCOMPARE(requests, 2);
}

void UiTest::aboutDialogAndHelpMenuCopyTheSameSystemInfo() {
    QTemporaryDir directory;
    MainWindow window(withSqliteFixture(directory.path()));
    window.show();
    auto *about = window.findChild<QAction *>("menuAboutQuesail");
    auto *copy = window.findChild<QAction *>("menuCopySystemInfo");
    QVERIFY(about && copy);
    auto *help = qobject_cast<QMenu *>(about->parent());
    QVERIFY(help);
    const auto actions = help->actions();
    QCOMPARE(actions.indexOf(copy), actions.indexOf(about) + 1);
    copy->trigger();
    const auto copied = QApplication::clipboard()->text();
    QVERIFY(copied.startsWith("Quesail Version: v"));
    QVERIFY(copied.contains("\nRuntime: Desktop\nOperating System: "));
    QVERIFY(copied.contains("\nArchitecture: "));

    QStringList visible;
    QString copiedFromDialog, feedback;
    bool savedScreenshot = true;
    QTimer::singleShot(0, &window, [&] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog) return;
        if (dialog->objectName() == "aboutQuesailDialog") {
            for (const auto *name : {"aboutVersion", "aboutRuntime", "aboutOperatingSystem", "aboutArchitecture"})
                if (auto *label = dialog->findChild<QLabel *>(name))
                    visible << label->text();
            if (const auto path = qEnvironmentVariable("QUESAIL_ABOUT_SCREENSHOT"); !path.isEmpty())
                savedScreenshot = dialog->grab().save(path);
            if (auto *button = dialog->findChild<QToolButton *>("copyAboutSystemInfo")) button->click();
            copiedFromDialog = QApplication::clipboard()->text();
            if (auto *status = dialog->findChild<QLabel *>("aboutCopyStatus")) feedback = status->text();
        }
        dialog->accept();
    });
    about->trigger();
    QCOMPARE(visible.size(), 4);
    for (const auto &value : visible) QVERIFY(!value.isEmpty());
    QCOMPARE(copied, QString("Quesail Version: %1\nRuntime: %2\nOperating System: %3\nArchitecture: %4")
        .arg(visible[0], visible[1], visible[2], visible[3]));
    QCOMPARE(copiedFromDialog, copied);
    QCOMPARE(feedback, QString("已复制"));
    QVERIFY(savedScreenshot);
}

void UiTest::startupLogOpensWithCurrentLaunchTimings() {
    QTemporaryDir directory;
    StartupTiming startup;
    startup.mark("launch_timing_regression");
    startup.mark("short_stage");
    MainWindow window(directory.path(), nullptr, &startup);
    window.show();
    window.findChild<QAction *>("menuStartupLog")->trigger();
    auto *log = window.findChild<QPlainTextEdit *>("startupLogText");
    QVERIFY(log && log->isVisible() && log->isReadOnly());
    QVERIFY(log->toPlainText().contains("launch_timing_regression"));
    QVERIFY(log->toPlainText().contains("elapsed_ms"));
    QVERIFY(log->toPlainText().contains("total_ms"));
    const QFontMetricsF metrics(log->document()->defaultFont());
    QCOMPARE(metrics.horizontalAdvance('i'), metrics.horizontalAdvance('W'));

    const auto columnPosition = [log](const QTextBlock &block, int offset) {
        QTextCursor cursor(block);
        cursor.movePosition(QTextCursor::NextCharacter, QTextCursor::MoveAnchor, offset);
        return log->cursorRect(cursor).x();
    };
    const auto header = log->document()->findBlockByNumber(1);
    const auto firstStage = header.next();
    const auto secondStage = firstStage.next();
    const QRegularExpression rowPattern(QStringLiteral(R"(^\S+ +(\S+) +(\S+)$)"));
    const auto headings = rowPattern.match(header.text());
    const auto first = rowPattern.match(firstStage.text());
    const auto second = rowPattern.match(secondStage.text());
    QVERIFY(headings.hasMatch() && first.hasMatch() && second.hasMatch());
    for (auto column : {1, 2}) {
        const auto expected = columnPosition(header, int(headings.capturedStart(column)));
        QCOMPARE(columnPosition(firstStage, int(first.capturedStart(column))), expected);
        QCOMPARE(columnPosition(secondStage, int(second.capturedStart(column))), expected);
    }
}

void UiTest::operationTimingsShowThreadTypeAndPersistOnShutdown() {
    QTemporaryDir directory;
    const auto previous =
        QByteArray("time_utc\tthread\toperation\telapsed_ms\n"
                   "2025-01-01T00:00:00.000Z\tworker\ter_export\t7841\n");
    const auto path = directory.filePath("operation-timing.log");
    {
        QFile logFile(path);
        QVERIFY(logFile.open(QIODevice::WriteOnly));
        QCOMPARE(logFile.write(previous), previous.size());
    }

    {
        OperationMonitor monitor(directory.path());
        monitor.start();
        MainWindow window(withSqliteFixture(directory.path()));
        window.show();
        quesail::recordOperationTiming(quesail::TimedOperation::UiEventLoopDelay, 281);
        std::unique_ptr<QThread> work(QThread::create([] {
            quesail::recordOperationTiming(quesail::TimedOperation::QueryExecute, 314);
        }));
        work->start();
        QVERIFY(work->wait(3000));
        QTRY_VERIFY(quesail::operationLogSnapshot().text.contains("er_export\t7841"));

        window.findChild<QAction *>("menuOperationLog")->trigger();
        auto *log = window.findChild<QPlainTextEdit *>("operationLogText");
        QVERIFY(log && log->isVisible() && log->isReadOnly());
        QVERIFY(log->toPlainText().contains(QRegularExpression("ui +ui_event_loop_delay +281")));
        QVERIFY(log->toPlainText().contains(QRegularExpression("worker +query_execute +314")));
        quesail::recordOperationTiming(quesail::TimedOperation::ApplyCatalog, 217);
        window.findChild<QPushButton *>("refreshOperationLog")->click();
        QVERIFY(log->toPlainText().contains(QRegularExpression("ui +apply_catalog +217")));
    }
    QFile logFile(path);
    QVERIFY(logFile.open(QIODevice::ReadOnly));
    const auto persisted = logFile.readAll();
    QVERIFY(persisted.startsWith(previous));
    QVERIFY(persisted.contains("\tworker\tquery_execute\t314\n"));
    QVERIFY(persisted.contains("\tui\tapply_catalog\t217\n"));
}

void UiTest::newConnectionEntriesWorkFromAnyNavigationSelection() {
    QTemporaryDir directory;
    MainWindow window(withSqliteFixture(directory.path()));
    window.show();
    auto *tree = window.findChild<QTreeWidget *>("connectionTree");
    auto *quickEntry = window.findChild<QToolButton *>("addConnection");
    auto *menuEntry = window.findChild<QAction *>("menuNewConnection");
    QVERIFY(quickEntry->isEnabled());

    auto *connection = tree->topLevelItem(0);
    connection->setExpanded(true);
    QTRY_COMPARE(connection->childCount(), 1);
    auto *database = connection->child(0);
    database->setExpanded(true);
    QTRY_VERIFY(database->childCount() > 0);
    auto *tables = database->child(0);
    tables->setExpanded(true);
    QTRY_VERIFY(tables->childCount() > 0);
    auto *table = tables->child(0);
    for (auto *item : {connection, database, tables, table}) {
        tree->setCurrentItem(item);
        QVERIFY(quickEntry->isEnabled());
        QVERIFY(menuEntry->isEnabled());
    }

    const auto opensConnectionWizard = [&](auto open) {
        bool dialogOpened = false;
        QTimer dismiss;
        dismiss.setSingleShot(true);
        connect(&dismiss, &QTimer::timeout, &window, [&] {
            if (auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget())) {
                dialogOpened = dialog->findChild<QPushButton *>("connectionNext") != nullptr;
                dialog->reject();
            }
        });
        dismiss.start(30);
        open();
        return dialogOpened;
    };
    QVERIFY(opensConnectionWizard([&] { QTest::mouseClick(quickEntry, Qt::LeftButton); }));
    QVERIFY(opensConnectionWizard([&] { menuEntry->trigger(); }));

    tree->clearSelection();
    QCOMPARE(tree->currentItem(), table);
    QVERIFY(tree->selectedItems().isEmpty());
    QVERIFY(quickEntry->isEnabled());
    QVERIFY(menuEntry->isEnabled());
    QVERIFY(opensConnectionWizard([&] { QTest::mouseClick(quickEntry, Qt::LeftButton); }));
}

void UiTest::saveConnectionThroughDialog() {
    QTemporaryDir directory; MainWindow window(withSqliteFixture(directory.path())); window.show();
    bool filled = false;
    QTimer::singleShot(50, &window, [&] {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (!dialog) return;
        auto* next=dialog->findChild<QPushButton*>("connectionNext");
        if(!next || next->isEnabled()){dialog->reject();return;}
        dialog->findChild<QToolButton*>("choose_mysql")->click();next->click();
        auto* versions=dialog->findChild<QComboBox*>("versionSelect");
        if(!versions || versions->count()!=5){dialog->reject();return;}
        dialog->findChild<QPushButton*>("connectionBack")->click();
        dialog->findChild<QToolButton*>("choose_sqlite")->click();next->click();
        if(versions->count()!=2){dialog->reject();return;}
        auto* name = dialog->findChild<QLineEdit*>("connectionName");
        auto* database = dialog->findChild<QLineEdit*>("databasePath");
        auto* save = dialog->findChild<QPushButton*>("saveConnection");
        if (!name || !database || !save) { dialog->reject(); return; }
        name->setText("Local test connection"); database->setText(directory.filePath("sqlite-fixture.db")); filled = true;
        QTest::mouseClick(save, Qt::LeftButton);
    });
    QTest::mouseClick(window.findChild<QToolButton*>("addConnection"), Qt::LeftButton);
    QVERIFY(filled);
    auto* tree = window.findChild<QTreeWidget*>("connectionTree"); QCOMPARE(tree->topLevelItemCount(), 2);
    quesail::ProfileStore store(directory.filePath("quesail.sqlite")); QCOMPARE(store.load().size(), 2);
}

void UiTest::connectionArchiveMenuExportsAndImportsEncryptedProfiles() {
    using namespace quesail;
    QTemporaryDir sourceDirectory, destinationDirectory;
    QVERIFY(sourceDirectory.isValid() && destinationDirectory.isValid());
    const auto file = sourceDirectory.filePath("transfer.ndconn");
    const auto passphrase = QUuid::createUuid().toString(QUuid::WithoutBraces);
    ConnectionProfile original;
    original.id = "transfer-source";
    original.name = "Transfer connection";
    original.groupId = "transfer-group";
    original.driver = DatabaseKind::MySQL;
    original.host = "db.example.invalid";
    original.user = "transfer-user";
    original.password = QUuid::createUuid().toString(QUuid::WithoutBraces);
    original.savePassword = original.secretsLoaded = true;
    original.credentialSource = CredentialSource::LocalEncrypted;
    const auto sourcePath = localStorePath(sourceDirectory.path());
    ProfileStore(sourcePath).saveWorkspace({{original}, {{original.groupId, "Transfer group"}}});
    MainWindow source(withSqliteFixture(sourceDirectory.path()));
    source.show();

    bool includeWasOptional = false;
    const auto driveTransfer = [&](MainWindow& window, const char* action) {
        auto* command = window.findChild<QAction*>(action);
        QVERIFY(command);
        QTimer reply;
        int attempts = 0;
        connect(&reply, &QTimer::timeout, &window, [&] {
            auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
            if (!dialog) return;
            if (++attempts >= 120) { dialog->reject(); return; }
            if (dialog->objectName() == "exportConnectionsDialog") {
                auto* include = dialog->findChild<QCheckBox*>("includeConnectionPasswords");
                includeWasOptional = include && !include->isChecked();
                include->setChecked(true);
                dialog->findChild<QLineEdit*>("connectionArchivePassword")->setText(passphrase);
                dialog->findChild<QLineEdit*>("confirmConnectionArchivePassword")->setText(passphrase);
                dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Save)->click();
            } else if (auto* picker = qobject_cast<QFileDialog*>(dialog)) {
                if (auto* name = picker->findChild<QLineEdit*>("fileNameEdit")) {
                    name->setText(file);
                    QMetaObject::invokeMethod(picker, "accept", Qt::DirectConnection);
                }
            } else if (auto* input = qobject_cast<QInputDialog*>(dialog)) {
                input->setTextValue(passphrase);
                input->accept();
            } else if (auto* error = qobject_cast<quesail::ui::MessageDialog*>(dialog)) {
                error->reject();
            }
        });
        reply.start(20);
        command->trigger();
    };
    driveTransfer(source, "menuExportConnections");
    QTRY_VERIFY_WITH_TIMEOUT(includeWasOptional, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(file), 5000);

    MainWindow destination(withSqliteFixture(destinationDirectory.path()));
    destination.show();
    driveTransfer(destination, "menuImportConnections");
    WorkspaceProfiles workspace;
    decltype(workspace.connections)::iterator restored = workspace.connections.end();
    QTRY_VERIFY_WITH_TIMEOUT(([&] {
        workspace = ProfileStore(localStorePath(destinationDirectory.path())).loadWorkspace();
        restored = std::find_if(workspace.connections.begin(), workspace.connections.end(),
            [&](const auto& profile) { return profile.name == original.name; });
        return restored != workspace.connections.end();
    }()), 5000);
    QVERIFY(restored->id != original.id);
    loadConnectionSecrets(*restored);
    QCOMPARE(restored->password, original.password);
    auto* tree = destination.findChild<QTreeWidget*>("connectionTree");
    const auto groups = tree->findItems("Transfer group", Qt::MatchExactly, 0);
    QCOMPARE(groups.size(), 1);
    QCOMPARE(groups.front()->childCount(), 1);
    QCOMPARE(groups.front()->child(0)->text(0), original.name);
}

void UiTest::connectionControllerDuplicatesWithoutReusingRuntimeCredentials() {
    using namespace quesail;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto path = localStorePath(directory.path());
    ProfileStore store(path);
    QueryService service;
    QWidget owner;
    ConnectionProfile original;
    original.id = "owned-original";
    original.name = "Owned MySQL";
    original.driver = DatabaseKind::MySQL;
    original.user = "owned_user";
    original.port = 3306;
    original.password = "runtime-fixture-only";
    ConnectionProfile existingCopy = original;
    existingCopy.id = "owned-copy";
    existingCopy.name += " 副本";
    QVector<ConnectionProfile> profiles{original, existingCopy};
    bool workspaceEditRequested = false;
    ConnectionController controller(service, store, profiles, path,
        {[] { return QVector<ConnectionGroup>{}; }, [] { return false; },
         [&](const QString &) { workspaceEditRequested = true; return false; }},
        &owner);
    QSignalSpy saved(&controller, &ConnectionController::connectionSaved);
    bool sanitized = false;
    QTimer::singleShot(30, &owner, [&] {
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (!dialog)
            return;
        auto *name = dialog->findChild<QLineEdit *>("connectionName");
        auto *password = dialog->findChild<QLineEdit *>("connectionPassword");
        auto *save = dialog->findChild<QPushButton *>("saveConnection");
        if (!name || !password || !save) { dialog->reject(); return; }
        sanitized = name->text() == "Owned MySQL 副本 2" && password->text().isEmpty();
        if (sanitized)
            save->click();
        QTimer::singleShot(0, dialog, &QDialog::reject);
    });
    controller.duplicate(original.id);
    QVERIFY(sanitized);
    QVERIFY(!workspaceEditRequested);
    QCOMPARE(saved.count(), 1);
    const auto persisted = store.load();
    QCOMPARE(persisted.size(), 3);
    QVERIFY(persisted.back().id != original.id);
    QCOMPARE(persisted.back().name, QString("Owned MySQL 副本 2"));
    QVERIFY(persisted.back().password.isEmpty());
    QCOMPARE(service.sessionCount(), 0);
}

void UiTest::existingConnectionsCanBeEditedWithoutSavingPassword() {
    QTemporaryDir dir;quesail::ConnectionProfile p;p.id="edit-owned";p.name="Before";p.database=quesail::test::sqliteFixture(dir.path());quesail::ProfileStore store(dir.filePath("quesail.sqlite"));store.save({p});MainWindow window(withSqliteFixture(dir.path()));window.show();auto* tree=window.findChild<QTreeWidget*>("connectionTree");tree->setCurrentItem(tree->topLevelItem(1));auto* edit=window.findChild<QAction*>("menuEditConnection");QVERIFY(edit->isEnabled());bool filled=false;
    QTimer::singleShot(30,&window,[&]{auto* dialog=qobject_cast<QDialog*>(QApplication::activeModalWidget());if(!dialog)return;auto* name=dialog->findChild<QLineEdit*>("connectionName");auto* password=dialog->findChild<QLineEdit*>("connectionPassword");if(!name || !password){dialog->reject();return;}QCOMPARE(name->text(),QString("Before"));name->setText("After");password->setText("never-save-test-password");filled=true;dialog->findChild<QPushButton*>("saveConnection")->click();});edit->trigger();QVERIFY(filled);auto saved=store.load();QCOMPARE(saved.size(),2);auto it=std::find_if(saved.begin(),saved.end(),[](auto x){return x.id=="edit-owned";});QVERIFY(it!=saved.end());QCOMPARE(it->name,QString("After"));QVERIFY(it->password.isEmpty());
}

void UiTest::objectRenameDialogShowsOriginalNameAndEditableTarget() {
    quesail::ConnectionProfile profile;
    profile.driver = quesail::DatabaseKind::MySQL;
    quesail::CatalogNode node;
    node.kind = "view";
    node.database = "owned";
    node.object = node.name = "old_view";
    bool inspected = false;
    QTimer::singleShot(0, qApp, [&] {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (!dialog) return;
        auto* original = dialog->findChild<QLineEdit*>("objectOriginalName");
        auto* input = dialog->findChild<QLineEdit*>("objectNewName");
        auto* execute = dialog->findChild<QPushButton*>("executeObjectRename");
        if (!original || !input || !execute) { dialog->reject(); return; }
        QCOMPARE(original->text(), QString("old_view"));
        QVERIFY(original->isReadOnly());
        QCOMPARE(input->text(), QString("old_view"));
        QVERIFY(!input->isReadOnly());
        input->setText("new_view");
        QVERIFY(execute->isEnabled());
        const auto shotDir = qEnvironmentVariable("QUESAIL_UI_SCREENSHOT_DIR");
        if (!shotDir.isEmpty()) {
            QDir().mkpath(shotDir);
            QApplication::processEvents();
            QVERIFY(dialog->grab().save(shotDir + "/dialog_object_rename.png"));
        }
        inspected = true;
        dialog->accept();
    });
    const auto chosen = quesail::ui::chooseObjectName(nullptr, profile, node);
    QVERIFY(inspected);
    QVERIFY(chosen.has_value());
    QCOMPARE(*chosen, QString("new_view"));
}

void UiTest::triggerCreationFocusesNameAndSplitPackagesValidateMatchingNames() {
    using namespace quesail;
    QTemporaryDir directory;
    const auto dataDir = withSqliteFixture(directory.path());
    {
        auto db = connectDatabase(ConnectionProfile{.database = test::sqliteFixture(directory.path())});
        QVERIFY(db->execute("CREATE TABLE folder_sql_demo(id INTEGER PRIMARY KEY, label TEXT)", {}, cancellation()).error.isEmpty());
    }
    ProfileStore store(localStorePath(dataDir));
    auto workspace = store.loadWorkspace();
    ConnectionProfile oracle;
    oracle.id = "oracle-pkg-split";
    oracle.name = "Oracle Pkg";
    oracle.driver = DatabaseKind::Oracle;
    oracle.host = "127.0.0.1";
    oracle.port = 1521;
    oracle.user = "APP";
    oracle.database = "FREEPDB1";
    workspace.connections.append(oracle);
    store.saveWorkspace(workspace);

    MainWindow window(dataDir);
    window.resize(1100, 760);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    window.activateWindow();

    CatalogNode triggerFolder;
    triggerFolder.kind = "triggers";
    triggerFolder.database = "main";
    triggerFolder.object = "folder_sql_demo";
    QTreeWidgetItem dummy;
    dummy.setData(0, Qt::UserRole, QString("sqlite-fixture"));
    dummy.setData(0, Qt::UserRole + 2, QVariant::fromValue(triggerFolder));
    window.openSource(&dummy, false);
    auto* tabs = window.findChild<QTabWidget*>("queryTabs");
    auto* triggerPane = qobject_cast<SourcePane*>(tabs->currentWidget());
    QVERIFY(triggerPane);
    QCOMPARE(triggerPane->node.kind, QString("trigger"));
    QVERIFY(triggerPane->name->hasFocus());

    CatalogNode packagesFolder;
    packagesFolder.kind = "packages";
    packagesFolder.schema = "APP";
    packagesFolder.database = "FREEPDB1";
    window.openNewPackageSplit(oracle.id, packagesFolder);
    auto* split = dynamic_cast<PackageSplitPane*>(tabs->currentWidget());
    QVERIFY(split);
    QVERIFY(!split->spec->name->isReadOnly());
    QVERIFY(!split->body->name->isReadOnly());
    split->spec->name->setText("PKG_ALPHA");
    split->body->name->setText("PKG_BETA");

    window.saveSource(split->spec);
    auto* error = window.findChild<QDialog*>("databaseErrorDialog");
    QVERIFY(error && error->isVisible());
    QVERIFY(error->findChild<QPlainTextEdit*>("databaseErrorDetails")->toPlainText().contains("包头名称与包体名称必须一致"));
    error->accept();

    auto* tree = window.findChild<QTreeWidget*>("connectionTree");
    auto* navigation = window.findChild<NavigationPane*>();
    auto* connItem = navigation->connectionItem("sqlite-fixture");
    QVERIFY(tree && connItem);
    connItem->setExpanded(true);
    QTRY_COMPARE(connItem->childCount(), 1);
    connItem->child(0)->setExpanded(true);
    const auto tablesFolder = [&] {
        return navigation->findCatalogItem("sqlite-fixture", [](const CatalogNode& node) {
            return node.kind == "tables";
        });
    };
    QTRY_VERIFY(tablesFolder());
    QStringList labels;
    QTimer::singleShot(30, &window, [&] {
        auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
        if (!menu) return;
        if (auto* genMenu = menu->findChild<QMenu*>("contextFolderGenerateBatchSql")) {
            for (auto* a : genMenu->actions()) {
                labels << a->text();
                if (a->text() == "SELECT") a->trigger();
            }
        }
        menu->close();
    });
    auto* folder = tablesFolder();
    tree->scrollToItem(folder);
    QMetaObject::invokeMethod(tree, "customContextMenuRequested", Qt::DirectConnection,
                              Q_ARG(QPoint, tree->visualItemRect(folder).center()));
    QVERIFY(labels.contains("CREATE"));
    QVERIFY(labels.contains("SELECT"));
    QVERIFY(labels.contains("INSERT"));
    QVERIFY(labels.contains("UPDATE"));
    QVERIFY(labels.contains("DELETE"));
    QTRY_VERIFY(qobject_cast<QueryPane*>(tabs->currentWidget()) &&
        qobject_cast<QueryPane*>(tabs->currentWidget())->editor->toPlainText().contains("folder_sql_demo"));
}

void UiTest::redisCliTableTabStaysClickableAndSearchPaneKeepsHeaders() {
    using namespace quesail;
    QTemporaryDir directory;
    const auto dataDir = withSqliteFixture(directory.path());
    MainWindow window(dataDir);
    window.resize(1100, 760);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto* service = window.findChild<QueryService*>();
    QVERIFY(service);

    ConnectionProfile redis;
    redis.id = "redis-tab-check";
    redis.name = "Redis Local";
    redis.driver = DatabaseKind::Redis;
    redis.host = "127.0.0.1";
    redis.port = 6379;
    redis.database = "0";
    RedisWorkspaceTools tools(nullptr, redis, *service, {}, {}, &window);
    auto* outputTabs = tools.findChild<QTabWidget*>("redisConsoleOutputTabs");
    auto* clearButton = tools.findChild<QToolButton*>("redisClearConsole");
    QVERIFY(outputTabs && clearButton);
    QCOMPARE(outputTabs->count(), 2);
    QVERIFY(outputTabs->isTabEnabled(1));
    outputTabs->setCurrentIndex(1);
    QCOMPARE(outputTabs->currentIndex(), 1);
    clearButton->click();
    QVERIFY(outputTabs->isTabEnabled(1));

    window.openDatabaseSearch("sqlite-fixture", CatalogNode{});
    auto* searchGrid = window.findChild<QTableView*>("databaseSearchResults");
    auto* searchTerm = window.findChild<QLineEdit*>("databaseSearchTerm");
    auto* runSearch = window.findChild<QToolButton*>("runDatabaseSearch");
    auto* stopSearch = window.findChild<QToolButton*>("stopDatabaseSearch");
    QVERIFY(searchGrid && searchTerm && runSearch && stopSearch && searchGrid->model());
    QCOMPARE(searchGrid->model()->columnCount(), 7);
    QCOMPARE(searchGrid->model()->headerData(0, Qt::Horizontal).toString(), QString("名称"));
    searchTerm->setText("fixture");
    runSearch->click();
    QTRY_VERIFY(!stopSearch->isEnabled() && runSearch->isEnabled());
    QCOMPARE(searchGrid->model()->columnCount(), 7);
    QCOMPARE(searchGrid->model()->headerData(0, Qt::Horizontal).toString(), QString("名称"));
    runSearch->click();
    QTRY_VERIFY(!stopSearch->isEnabled() && runSearch->isEnabled());
    QCOMPARE(searchGrid->model()->columnCount(), 7);
    QCOMPARE(searchGrid->model()->headerData(0, Qt::Horizontal).toString(), QString("名称"));
}

void UiTest::elasticsearchQueryModeAndConnectionReadOnlyView() {
    using namespace quesail;
    QTemporaryDir directory;
    const auto dataDir = withSqliteFixture(directory.path());
    ProfileStore store(localStorePath(dataDir));
    auto workspace = store.loadWorkspace();

    ConnectionProfile es;
    es.id = "es-ux-test";
    es.name = "ES Test";
    es.driver = DatabaseKind::Elasticsearch;
    es.host = "127.0.0.1";
    es.port = 9200;
    es.credentialSource = CredentialSource::Passwordless;
    workspace.connections.append(es);

    ConnectionProfile pg;
    pg.id = "pg-ro-ts-test";
    pg.name = "PG Test";
    pg.driver = DatabaseKind::PostgreSQL;
    pg.host = "pg.example.internal";
    pg.port = 5432;
    pg.user = "postgres";
    pg.database = "postgres";
    pg.tls = true;
    pg.credentialSource = CredentialSource::Passwordless;
    workspace.connections.append(pg);
    store.saveWorkspace(workspace);

    MainWindow window(dataDir);
    window.resize(1100, 760);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto* service = window.findChild<QueryService*>();
    auto* tabs = window.findChild<QTabWidget*>("queryTabs");
    QVERIFY(service && tabs);

    window.newQuery({}, es.id, {});
    auto* esPane = qobject_cast<QueryPane*>(tabs->currentWidget());
    QVERIFY(esPane);
    QVERIFY(esPane->editor->toPlainText().isEmpty());
    QVERIFY(!esPane->findChild<QWidget*>("queryTransactionToolbar")->isVisibleTo(esPane));
    QVERIFY(!esPane->parseAst->isVisibleTo(esPane));
    QVERIFY(!esPane->conversion->isVisibleTo(esPane));
    QVERIFY(!esPane->optimize->isVisibleTo(esPane));
    QVERIFY(!esPane->explain->isVisibleTo(esPane));
    QVERIFY(!esPane->runStatement->isVisibleTo(esPane));
    QCOMPARE(esPane->format->text(), QString("格式化 JSON"));
    QVERIFY(esPane->format->isEnabled());
    esPane->editor->setPlainText(R"({"operation":"search","index":"logs","size":10,"match":true})");
    esPane->format->click();
    QVERIFY(esPane->editor->toPlainText().contains("\n"));
    QVERIFY(esPane->editor->toPlainText().contains("\"index\": \"logs\""));

    ConnectionDialog viewDialog(pg, true, {}, *service, &window, false, true);
    QCOMPARE(viewDialog.windowTitle(), QString("查看连接"));
    auto* saveBtn = viewDialog.findChild<QPushButton*>("saveConnection");
    auto* testBtn = viewDialog.findChild<QPushButton*>("testConnection");
    auto* cancelBtn = viewDialog.findChild<QPushButton*>("cancelConnection");
    auto* hostEdit = viewDialog.findChild<QLineEdit*>("connectionHost");
    auto* tlsCheck = viewDialog.findChild<QCheckBox*>("connectionTls");
    auto* connTabs = viewDialog.findChild<QTabWidget*>("connectionSettingsTabs");
    QVERIFY(saveBtn && testBtn && cancelBtn && hostEdit && tlsCheck && connTabs);
    QVERIFY(!saveBtn->isVisibleTo(&viewDialog) && !saveBtn->isEnabled());
    QVERIFY(testBtn->isVisibleTo(&viewDialog) && testBtn->isEnabled());
    QCOMPARE(cancelBtn->text(), QString("关闭"));
    QVERIFY(hostEdit->isReadOnly());
    QCOMPARE(hostEdit->text(), QString("pg.example.internal"));
    QVERIFY(!tlsCheck->isEnabled());
    QVERIFY(connTabs->tabBar()->isEnabled());
    for (int i = 0; i < connTabs->count(); ++i)
        for (auto* combo : connTabs->widget(i)->findChildren<QComboBox*>())
            QVERIFY(!combo->isEnabled());

    bool pgOwnerEditable = false;
    QTimer::singleShot(0, &window, [&] {
        auto* dialog = window.findChild<QDialog*>("tablespaceDialog");
        if (!dialog) return;
        const auto close = qScopeGuard([&] { dialog->reject(); });
        auto* ownerCombo = dialog->findChild<QComboBox*>("tablespaceOwner");
        auto* name = dialog->findChild<QLineEdit*>("tablespaceName");
        auto* path = dialog->findChild<QLineEdit*>("tablespaceLocation");
        auto* sql = dialog->findChild<QPlainTextEdit*>("tablespaceSqlPreview");
        QVERIFY(ownerCombo && name && path && sql);
        QVERIFY(ownerCombo->isEditable() && ownerCombo->lineEdit() && !ownerCombo->lineEdit()->isReadOnly());
        name->setText("ts_with_owner");
        path->setText("/pg/ts_with_owner");
        ownerCombo->setEditText("custom_role");
        QVERIFY(sql->toPlainText().contains("OWNER \"custom_role\""));
        pgOwnerEditable = true;
    });
    CatalogNode tsFolder{"tablespaces", "表空间", {}, {}, {}, {}, {}, true};
    window.tablespaceDialog(pg.id, tsFolder, TablespaceAction::Create);
    QVERIFY(pgOwnerEditable);

    ConnectionDialog picker({}, false, {}, *service, &window, true);
    auto* typeSearch = picker.findChild<QLineEdit*>("connectionTypeSearch");
    auto* pbxCard = picker.findChild<QToolButton*>("choose_polardbx-standard");
    auto* mysqlCard = picker.findChild<QToolButton*>("choose_mysql");
    auto* nextBtn = picker.findChild<QPushButton*>("connectionNext");
    QVERIFY(typeSearch && pbxCard && mysqlCard && nextBtn);
    typeSearch->setText("PolarDB");
    QVERIFY(pbxCard->isVisibleTo(&picker));
    QVERIFY(!mysqlCard->isVisibleTo(&picker));
    pbxCard->click();
    QVERIFY(nextBtn->isEnabled());
    nextBtn->click();
    auto* extraOpts = picker.findChild<QPlainTextEdit*>("connection_extraOptions");
    QVERIFY(extraOpts);
    extraOpts->setPlainText("sql_mode=STRICT_TRANS_TABLES");
    QCOMPARE(picker.profile().advanced.extraOptions, QString("sql_mode=STRICT_TRANS_TABLES"));

    ConnectionDialog roWithOpts(picker.profile(), true, {}, *service, &window, false, true);
    auto* roExtraOpts = roWithOpts.findChild<QPlainTextEdit*>("connection_extraOptions");
    QVERIFY(roExtraOpts && roExtraOpts->isReadOnly());
}

void UiTest::objectStorageServerOpsAndCommToolsTabsOpenAndValidate() {
    using namespace quesail;
    QTemporaryDir directory;
    const auto dataDir = withSqliteFixture(directory.path());
    MainWindow window(dataDir);
    window.resize(1100, 760);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto* tabs = window.findChild<QTabWidget*>("queryTabs");
    QVERIFY(tabs);

    QVERIFY(!window.findChild<QAction*>("menuObjectStorage"));
    QVERIFY(!window.findChild<QAction*>("menuServerOps"));
    QVERIFY(!window.findChild<QAction*>("menuCommTools"));
    QVERIFY(!window.findChild<QAction*>("menuInfraBrowser"));

    quesail::ConnectionProfile ossProfile;
    ossProfile.id = QStringLiteral("ui-oss");
    ossProfile.name = QStringLiteral("OSS UI");
    ossProfile.driver = DatabaseKind::AliyunOss;
    ossProfile.host = QStringLiteral("127.0.0.1");
    ossProfile.port = 9000;
    ossProfile.tls = false;
    ObjectStoragePane storagePaneObj(ossProfile);
    QCOMPARE(storagePaneObj.objectName(), QString("objectStoragePane"));
    QCOMPARE(storagePaneObj.profileId, QString("ui-oss"));

    quesail::ConnectionProfile tcpProfile;
    tcpProfile.id = QStringLiteral("ui-tcp");
    tcpProfile.name = QStringLiteral("TCP UI");
    tcpProfile.driver = DatabaseKind::TcpSocket;
    tcpProfile.comm.mode = QStringLiteral("client");
    tcpProfile.host = QStringLiteral("127.0.0.1");
    tcpProfile.port = 8080;
    CommPane commPaneObj(tcpProfile);
    QCOMPARE(commPaneObj.objectName(), QString("commToolsPane"));
    QCOMPARE(commPaneObj.profileId, QString("ui-tcp"));

    quesail::ConnectionProfile sshProfile;
    sshProfile.id = QStringLiteral("ui-ssh");
    sshProfile.name = QStringLiteral("SSH UI");
    sshProfile.driver = DatabaseKind::Ssh;
    sshProfile.ssh.enabled = true;
    sshProfile.ssh.host = QStringLiteral("127.0.0.1");
    sshProfile.ssh.port = 22;
    sshProfile.ssh.user = QStringLiteral("ops");
    sshProfile.ssh.authentication = SshAuthentication::Agent;

    // Each ServerOpsPane section stays strictly isolated when opened for a host.
    ServerOpsPane nginxPane(sshProfile, {}, {}, ServerOpsPane::FocusSection::Nginx);
    QVERIFY(!nginxPane.findChild<QTabWidget*>("serverOpsTabs"));
    QVERIFY(!nginxPane.findChild<QPlainTextEdit*>("serverOpsFrpEditor"));
    QVERIFY(!nginxPane.findChild<QPlainTextEdit*>("serverOpsSystemdEditor"));
    QVERIFY(!nginxPane.findChild<QTableView*>("serverOpsDockerGrid"));
    QVERIFY(!nginxPane.findChild<QTableView*>("serverOpsProcGrid"));
    auto* nginxEd = nginxPane.findChild<QPlainTextEdit*>("serverOpsNginxEditor");
    auto* nginxValidate = nginxPane.findChild<QToolButton*>("serverOpsNginxValidate");
    auto* nginxDiag = nginxPane.findChild<QLabel*>("serverOpsNginxDiag");
    QVERIFY(nginxEd && nginxValidate && nginxDiag);
    nginxEd->setPlainText("server { listen 8088; server_name demo.local; }");
    nginxValidate->click();
    QVERIFY(nginxDiag->text().contains("demo.local"));

    ServerOpsPane systemdPane(sshProfile, {}, {}, ServerOpsPane::FocusSection::Systemd);
    QVERIFY(!systemdPane.findChild<QTabWidget*>("serverOpsTabs"));
    QVERIFY(!systemdPane.findChild<QTableView*>("serverOpsProcGrid"));
    QVERIFY(!systemdPane.findChild<QPlainTextEdit*>("serverOpsNginxEditor"));
    QVERIFY(!systemdPane.findChild<QPlainTextEdit*>("serverOpsFrpEditor"));
    auto* systemdEd = systemdPane.findChild<QPlainTextEdit*>("serverOpsSystemdEditor");
    auto* systemdValidate = systemdPane.findChild<QToolButton*>("serverOpsValidateSystemd");
    auto* systemdDiag = systemdPane.findChild<QLabel*>("serverOpsSystemdDiag");
    QVERIFY(systemdEd && systemdValidate && systemdDiag);
    systemdValidate->click();
    QVERIFY(systemdDiag->text().contains("Systemd 语法有效"));

    ServerOpsPane frpPane(sshProfile, {}, {}, ServerOpsPane::FocusSection::Frp);
    QVERIFY(!frpPane.findChild<QTabWidget*>("serverOpsTabs"));
    QVERIFY(!frpPane.findChild<QPlainTextEdit*>("serverOpsNginxEditor"));
    QVERIFY(!frpPane.findChild<QPlainTextEdit*>("serverOpsSystemdEditor"));
    auto* frpEd = frpPane.findChild<QPlainTextEdit*>("serverOpsFrpEditor");
    auto* frpValidate = frpPane.findChild<QToolButton*>("serverOpsFrpValidate");
    auto* frpDiag = frpPane.findChild<QLabel*>("serverOpsFrpDiag");
    QVERIFY(frpEd && frpValidate && frpDiag);
    frpValidate->click();
    QVERIFY(frpDiag->text().contains("7000"));

    ServerOpsPane dockerPane(sshProfile, {}, {}, ServerOpsPane::FocusSection::Docker);
    QVERIFY(!dockerPane.findChild<QTabWidget*>("serverOpsTabs"));
    QVERIFY(dockerPane.findChild<QTableView*>("serverOpsDockerGrid"));
    QVERIFY(!dockerPane.findChild<QPlainTextEdit*>("serverOpsNginxEditor"));
    QVERIFY(!dockerPane.findChild<QPlainTextEdit*>("serverOpsFrpEditor"));

    ServerOpsPane processesPane(sshProfile, {}, {}, ServerOpsPane::FocusSection::Processes);
    QVERIFY(!processesPane.findChild<QTabWidget*>("serverOpsTabs"));
    QVERIFY(processesPane.findChild<QTableView*>("serverOpsProcGrid"));
    QVERIFY(!processesPane.findChild<QPlainTextEdit*>("serverOpsSystemdEditor"));
    QVERIFY(!processesPane.findChild<QPlainTextEdit*>("serverOpsNginxEditor"));
    QVERIFY(!processesPane.findChild<QPlainTextEdit*>("serverOpsFrpEditor"));
    QVERIFY(!processesPane.findChild<QTableView*>("serverOpsDockerGrid"));
    QVERIFY(!processesPane.findChild<QPlainTextEdit*>("serverOpsDnsView"));
    QVERIFY(!processesPane.findChild<QPlainTextEdit*>("serverOpsFirewallView"));
    QVERIFY(!processesPane.findChild<QPlainTextEdit*>("serverOpsPythonView"));
    QVERIFY(!processesPane.findChild<QPlainTextEdit*>("serverOpsUpdatesView"));
    QVERIFY(!processesPane.findChild<QListWidget*>("serverOpsSearchResults"));

    ServerOpsPane dnsPane(sshProfile, {}, {}, ServerOpsPane::FocusSection::Dns);
    QVERIFY(!dnsPane.findChild<QTabWidget*>("serverOpsTabs"));
    QVERIFY(dnsPane.findChild<QTableView*>("serverOpsDnsGrid"));
    QVERIFY(dnsPane.findChild<QLineEdit*>("serverOpsDnsFilter"));
    QVERIFY(dnsPane.findChild<QPlainTextEdit*>("serverOpsDnsView"));
    QVERIFY(dnsPane.findChild<QLineEdit*>("serverOpsDnsDomain"));
    QVERIFY(!dnsPane.findChild<QTableView*>("serverOpsProcGrid"));
    QVERIFY(!dnsPane.findChild<QPlainTextEdit*>("serverOpsFirewallView"));
    QVERIFY(!dnsPane.findChild<QPlainTextEdit*>("serverOpsPythonView"));
    QVERIFY(!dnsPane.findChild<QPlainTextEdit*>("serverOpsUpdatesView"));
    QVERIFY(!dnsPane.findChild<QListWidget*>("serverOpsSearchResults"));

    ServerOpsPane firewallPane(sshProfile, {}, {}, ServerOpsPane::FocusSection::Firewall);
    QVERIFY(!firewallPane.findChild<QTabWidget*>("serverOpsTabs"));
    QVERIFY(firewallPane.findChild<QTableView*>("serverOpsFirewallGrid"));
    QVERIFY(firewallPane.findChild<QLineEdit*>("serverOpsFirewallFilter"));
    QVERIFY(firewallPane.findChild<QLabel*>("serverOpsFirewallPrivilegeHint"));
    QVERIFY(firewallPane.findChild<QPlainTextEdit*>("serverOpsFirewallView"));
    QVERIFY(!firewallPane.findChild<QPlainTextEdit*>("serverOpsDnsView"));
    QVERIFY(!firewallPane.findChild<QPlainTextEdit*>("serverOpsPythonView"));
    QVERIFY(!firewallPane.findChild<QPlainTextEdit*>("serverOpsUpdatesView"));

    ServerOpsPane pythonPane(sshProfile, {}, {}, ServerOpsPane::FocusSection::Python);
    QVERIFY(!pythonPane.findChild<QTabWidget*>("serverOpsTabs"));
    QVERIFY(pythonPane.findChild<QTableView*>("serverOpsPythonEnvGrid"));
    QVERIFY(pythonPane.findChild<QTableView*>("serverOpsPythonPkgGrid"));
    QVERIFY(pythonPane.findChild<QLineEdit*>("serverOpsPythonFilter"));
    QVERIFY(pythonPane.findChild<QPlainTextEdit*>("serverOpsPythonView"));
    QVERIFY(!pythonPane.findChild<QPlainTextEdit*>("serverOpsDnsView"));
    QVERIFY(!pythonPane.findChild<QPlainTextEdit*>("serverOpsFirewallView"));
    QVERIFY(!pythonPane.findChild<QPlainTextEdit*>("serverOpsUpdatesView"));

    ServerOpsPane updatesPane(sshProfile, {}, {}, ServerOpsPane::FocusSection::Updates);
    QVERIFY(!updatesPane.findChild<QTabWidget*>("serverOpsTabs"));
    QVERIFY(updatesPane.findChild<QTableView*>("serverOpsUpdatesGrid"));
    QVERIFY(updatesPane.findChild<QLineEdit*>("serverOpsUpdatesFilter"));
    QVERIFY(updatesPane.findChild<QLabel*>("serverOpsUpdatesPrivilegeHint"));
    QVERIFY(updatesPane.findChild<QPlainTextEdit*>("serverOpsUpdatesView"));
    QVERIFY(!updatesPane.findChild<QPlainTextEdit*>("serverOpsDnsView"));
    QVERIFY(!updatesPane.findChild<QPlainTextEdit*>("serverOpsFirewallView"));
    QVERIFY(!updatesPane.findChild<QPlainTextEdit*>("serverOpsPythonView"));

    ServerOpsPane fileSearchPane(sshProfile, {}, {}, ServerOpsPane::FocusSection::FileSearch);
    QVERIFY(!fileSearchPane.findChild<QTabWidget*>("serverOpsTabs"));
    QVERIFY(fileSearchPane.findChild<QLineEdit*>("serverOpsSearchResultFilter"));
    QVERIFY(fileSearchPane.findChild<QToolButton*>("serverOpsSearchCopyPath"));
    QVERIFY(fileSearchPane.findChild<QListWidget*>("serverOpsSearchResults"));
    QVERIFY(fileSearchPane.findChild<QPlainTextEdit*>("serverOpsSearchPreview"));
    QVERIFY(!fileSearchPane.findChild<QTableView*>("serverOpsProcGrid"));
    QVERIFY(!fileSearchPane.findChild<QPlainTextEdit*>("serverOpsDnsView"));

    // SshPane TerminalOnly vs SftpOnly keep their tabs hidden and strictly separated.
    SshPane terminalPane(sshProfile, 1, {}, [] {}, {}, false, nullptr, false, {}, SshViewMode::TerminalOnly);
    auto* termTabs = terminalPane.findChild<QTabWidget*>("sshWorkspaceTabs");
    QVERIFY(termTabs && termTabs->tabBar()->isHidden());
    QCOMPARE(termTabs->currentIndex(), 0);
    QVERIFY(!termTabs->isTabVisible(1) && !termTabs->isTabVisible(2));

    SshPane sftpPane(sshProfile, 1, {}, [] {}, {}, false, nullptr, false, {}, SshViewMode::SftpOnly);
    auto* sftpTabs = sftpPane.findChild<QTabWidget*>("sshWorkspaceTabs");
    QVERIFY(sftpTabs && sftpTabs->tabBar()->isHidden());
    QCOMPARE(sftpTabs->currentIndex(), 1);
    QVERIFY(!sftpTabs->isTabVisible(0) && !sftpTabs->isTabVisible(2));
    QVERIFY(sftpPane.findChild<QCheckBox*>("sftpFollowTerminal")->isHidden());
    QVERIFY(!sftpPane.findChild<QToolButton*>("sshSplit"));
    QVERIFY(sftpPane.tabTitle(sshProfile.name).contains(QStringLiteral("SFTP")));

    // MainWindow opens each SSH feature in its own workspace tab instead of reusing one mixed pane.
    QTemporaryDir sshDir;
    ProfileStore(QDir(sshDir.path()).filePath(QStringLiteral("connections.json"))).save({sshProfile});
    MainWindow sshWin(sshDir.path());
    auto* nav = sshWin.findChild<NavigationPane*>();
    auto* sshTabs = sshWin.findChild<QTabWidget*>("queryTabs");
    QVERIFY(nav && sshTabs);
    const int baseTabs = sshTabs->count();
    auto openNode = [&](const QString& kind, const QString& label) {
        CatalogNode node;
        node.kind = kind;
        node.name = label;
        emit nav->infraNodeRequested(sshProfile.id, node);
    };
    openNode(QStringLiteral("ssh_nginx"), QStringLiteral("Nginx 配置"));
    openNode(QStringLiteral("ssh_frp"), QStringLiteral("FRP 内网穿透"));
    openNode(QStringLiteral("ssh_systemd"), QStringLiteral("Systemd 服务"));
    openNode(QStringLiteral("ssh_docker"), QStringLiteral("Docker 容器"));
    openNode(QStringLiteral("ssh_processes"), QStringLiteral("进程监控"));
    openNode(QStringLiteral("ssh_dns"), QStringLiteral("DNS 配置"));
    openNode(QStringLiteral("ssh_firewall"), QStringLiteral("防火墙管理"));
    openNode(QStringLiteral("ssh_python"), QStringLiteral("Python 环境"));
    openNode(QStringLiteral("ssh_updates"), QStringLiteral("系统更新"));
    openNode(QStringLiteral("ssh_file_search"), QStringLiteral("文件搜索"));
    openNode(QStringLiteral("ssh_forwards"), QStringLiteral("端口转发"));
    QCOMPARE(sshTabs->count(), baseTabs + 11);
    openNode(QStringLiteral("ssh_nginx"), QStringLiteral("Nginx 配置"));
    QCOMPARE(sshTabs->count(), baseTabs + 11);
}

void UiTest::memoryMonitorActionOpensDialogAndShowsBreakdown() {
    QTemporaryDir directory;
    const auto dataDir = withSqliteFixture(directory.path());
    MainWindow window(dataDir);
    window.resize(1100, 760);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));

    auto* newInstanceAction = window.findChild<QAction*>("menuNewInstance");
    auto* memoryAction = window.findChild<QAction*>("menuMemoryMonitor");
    QVERIFY(newInstanceAction);
    QVERIFY(memoryAction);
    QVERIFY(!newInstanceAction->text().contains(QStringLiteral("…")) &&
            !newInstanceAction->text().contains("..."));
    QVERIFY(!memoryAction->text().contains(QStringLiteral("…")) &&
            !memoryAction->text().contains("..."));

    memoryAction->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(window.findChild<MemoryMonitorDialog*>("memoryMonitorDialog") != nullptr, 3000);
    auto* dialog = window.findChild<MemoryMonitorDialog*>("memoryMonitorDialog");
    QVERIFY(dialog && dialog->isVisible());

    auto* processLabel = dialog->findChild<QLabel*>("quesailProcessMemoryLabel");
    auto* table = dialog->findChild<QTableWidget*>("memoryBreakdownTable");
    auto* tabs = dialog->findChild<QTabWidget*>("memoryMonitorTabs");
    QVERIFY(processLabel && table && tabs);
    QTRY_VERIFY_WITH_TIMEOUT(processLabel->text().contains("PID"), 3000);
    QVERIFY(table->rowCount() >= 5);
    QCOMPARE(tabs->count(), 5);
    tabs->setCurrentIndex(1);
    QVERIFY(dialog->findChild<QWidget*>("flameGraphWidget") != nullptr);
    tabs->setCurrentIndex(2);
    QVERIFY(dialog->findChild<QPlainTextEdit*>("diagnosticsGuideText") != nullptr);

    for (auto* button : dialog->findChildren<QAbstractButton*>()) {
        QVERIFY2(!button->text().contains(QStringLiteral("…")) && !button->text().contains("..."),
                 qPrintable(button->text()));
    }
    for (auto* action : dialog->findChildren<QAction*>()) {
        QVERIFY2(!action->text().contains(QStringLiteral("…")) && !action->text().contains("..."),
                 qPrintable(action->text()));
    }
    dialog->close();
}

void UiTest::p0P1P2ExtendedObjectMenusAndIcons() {
    using namespace quesail;
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    ProfileStore store(localStorePath(directory.path()));
    WorkspaceProfiles workspace;
    ConnectionProfile pg;
    pg.id = "pg-ext";
    pg.name = "PG Extended";
    pg.driver = DatabaseKind::PostgreSQL;
    pg.host = "127.0.0.1";
    pg.port = 1;
    pg.database = "app";
    pg.user = "postgres";
    pg.credentialSource = CredentialSource::Passwordless;
    ConnectionProfile mssql;
    mssql.id = "mssql-ext";
    mssql.name = "SQL Server Extended";
    mssql.driver = DatabaseKind::SQLServer;
    mssql.host = "127.0.0.1";
    mssql.port = 1;
    mssql.database = "app";
    mssql.user = "sa";
    mssql.credentialSource = CredentialSource::Passwordless;
    workspace.connections = {pg, mssql};
    store.saveWorkspace(workspace);

    MainWindow window(directory.path());
    window.show();
    auto* navigation = window.findChild<NavigationPane*>();
    auto* tree = window.findChild<QTreeWidget*>("connectionTree");
    auto* tabs = window.findChild<QTabWidget*>("queryTabs");
    QVERIFY(navigation && tree && tabs);

    const auto checkMenu = [&](const QString& profileId, const CatalogNode& node, const QString& expectedNewLabel) {
        auto* item = new QTreeWidgetItem(QStringList{node.name});
        item->setData(0, Qt::UserRole, profileId);
        item->setData(0, Qt::UserRole + 2, QVariant::fromValue(node));
        tree->topLevelItem(0)->addChild(item);
        QMenu menu;
        emit navigation->populateContextMenu(&menu, item);
        bool sawExpected = false;
        QAction* newAction = nullptr;
        for (auto* action : menu.actions()) {
            QVERIFY2(!action->text().contains(QStringLiteral("…")) && !action->text().contains("..."),
                     qPrintable(action->text()));
            if (action->text() == expectedNewLabel) {
                sawExpected = true;
                newAction = action;
            }
        }
        QVERIFY2(sawExpected, qPrintable(expectedNewLabel + " missing for " + node.kind));
        if (newAction) {
            const int beforeTabs = tabs->count();
            newAction->trigger();
            if (tabs->count() > beforeTabs) {
                if (auto* pane = qobject_cast<QueryPane*>(tabs->currentWidget()))
                    QVERIFY(!pane->editor->toPlainText().trimmed().isEmpty());
            }
        }
    };

    checkMenu(pg.id, {"scheduledJobs", "计划任务", "app", {}, {}}, "计划任务");
    window.service_.cancel();
    QTRY_VERIFY(!window.service_.busy());
    checkMenu(pg.id, {"types", "类型", "app", "public", {}}, "新建类型");
    checkMenu(pg.id, {"extensions", "扩展", "app", {}, {}}, "新建扩展");
    checkMenu(pg.id, {"foreignTables", "外部表", "app", "public", {}}, "新建外部表");
    checkMenu(pg.id, {"domains", "域", "app", "public", {}}, "新建域");
    checkMenu(mssql.id, {"filegroups", "文件组", "app", {}, {}}, "新建文件组");
    checkMenu(mssql.id, {"ddlTriggers", "DDL 触发器", "app", {}, {}}, "新建DDL 触发器");
    checkMenu(mssql.id, {"synonyms", "同义词", "app", "dbo", {}}, "新建同义词");
}

void UiTest::objectTreeAndGridIgnoreOutOfBoundsContextRelease() {
    quesail::ui::ObjectTree tree;
    tree.setContextMenuPolicy(Qt::CustomContextMenu);
    tree.resize(240, 180);
    tree.addTopLevelItem(new QTreeWidgetItem(QStringList{"node_a"}));
    tree.show();
    QSignalSpy treeMenu(&tree, &QWidget::customContextMenuRequested);
    QTest::mouseClick(tree.viewport(), Qt::RightButton, Qt::NoModifier, QPoint(40, 20));
    QTRY_COMPARE(treeMenu.count(), 1);
    QTest::mousePress(tree.viewport(), Qt::RightButton, Qt::NoModifier, QPoint(40, 20));
    QTest::mouseRelease(tree.viewport(), Qt::RightButton, Qt::NoModifier, QPoint(-50, -50));
    QApplication::processEvents();
    QCOMPARE(treeMenu.count(), 1);

    quesail::ui::ObjectGrid grid;
    QStandardItemModel model(2, 2);
    grid.setModel(&model);
    grid.setContextMenuPolicy(Qt::CustomContextMenu);
    grid.resize(240, 180);
    grid.show();
    QSignalSpy gridMenu(&grid, &QWidget::customContextMenuRequested);
    QTest::mouseClick(grid.viewport(), Qt::RightButton, Qt::NoModifier, QPoint(40, 20));
    QTRY_COMPARE(gridMenu.count(), 1);
    QTest::mousePress(grid.viewport(), Qt::RightButton, Qt::NoModifier, QPoint(40, 20));
    QTest::mouseRelease(grid.viewport(), Qt::RightButton, Qt::NoModifier, QPoint(-50, -50));
    QApplication::processEvents();
    QCOMPARE(gridMenu.count(), 1);
}

void UiTest::nativeContextMenuMouseSyncClearsStaleButtons() {
#ifdef Q_OS_MACOS
    quesail::ui::syncNativeMouseButtons(nullptr);
    if (QGuiApplication::platformName() == QLatin1String("cocoa")) {
        QWidget window;
        auto *layout = new QVBoxLayout(&window);
        auto *table = new QTableView(&window);
        auto *button = new QPushButton("Action", &window);
        layout->addWidget(table, 1);
        layout->addWidget(button);
        window.resize(320, 240);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        QSignalSpy clickedSpy(button, &QPushButton::clicked);

        quesail::ui::injectNativeRightMouseDownForTest(table, QPoint(20, 20));
        QTRY_VERIFY(QGuiApplication::mouseButtons().testFlag(Qt::RightButton));
        quesail::ui::syncNativeMouseButtons(table);
        QCOMPARE(QGuiApplication::mouseButtons(), Qt::NoButton);
        QTest::mouseClick(button, Qt::LeftButton);
        QCOMPARE(clickedSpy.count(), 1);

        quesail::ui::injectNativeRightMouseDownForTest(table, QPoint(20, 20));
        QTRY_VERIFY(QGuiApplication::mouseButtons().testFlag(Qt::RightButton));
        quesail::ui::installNativeMouseSyncFilter(QCoreApplication::instance());
        QWheelEvent wheel(QPointF(20, 20), table->viewport()->mapToGlobal(QPointF(20, 20)),
                          {}, QPoint(0, -120), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(table->viewport(), &wheel);
        QTRY_COMPARE(QGuiApplication::mouseButtons(), Qt::NoButton);
        QTest::mouseClick(button, Qt::LeftButton);
        QCOMPARE(clickedSpy.count(), 2);
    }
#endif
}

void UiTest::contextMenuUsesCrossPlatformQtMenu() {
    quesail::ui::MenuPopupStyle menuPopupStyle;
    qApp->installEventFilter(&menuPopupStyle);
    const auto previousMode = quesail::ui::currentThemeMode();
    const auto restoreState = qScopeGuard([&] {
        qApp->removeEventFilter(&menuPopupStyle);
        quesail::ui::setCurrentThemeMode(previousMode);
        QWidget reset;
        quesail::ui::applyTheme(&reset, previousMode);
    });

    QWidget window;
    window.resize(360, 260);
    quesail::ui::setCurrentThemeMode(quesail::ui::ThemeMode::Light);
    quesail::ui::applyTheme(&window, quesail::ui::ThemeMode::Light);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));

    auto buildMenu = [&](QAction *&primaryAction, bool &triggered) {
        auto menu = std::make_unique<quesail::ui::ContextMenu>(&window);
        primaryAction = quesail::ui::addIconAction(*menu, quesail::ui::QuickActionIcon::Tables, "打开表", &window,
                                                   [&] { triggered = true; });
        auto *checkedAction = quesail::ui::addIconAction(*menu, quesail::ui::QuickActionIcon::Refresh, "自动刷新");
        checkedAction->setCheckable(true);
        checkedAction->setChecked(true);
        auto *disabledAction = quesail::ui::addIconAction(*menu, quesail::ui::QuickActionIcon::Remove, "删除表");
        disabledAction->setEnabled(false);
        menu->addSeparator();
        auto *submenu = quesail::ui::addIconMenu(*menu, quesail::ui::QuickActionIcon::Document, "生成 SQL");
        quesail::ui::addIconAction(*submenu, quesail::ui::QuickActionIcon::Document, "SELECT");
        return menu;
    };

    bool lightTriggered = false;
    QAction *lightPrimary = nullptr;
    auto lightMenu = buildMenu(lightPrimary, lightTriggered);
    QVERIFY(lightPrimary && lightPrimary->isIconVisibleInMenu() && !lightPrimary->icon().pixmap(16, 16).isNull());
    QWidget *lightPopup = nullptr;
    QRect lightPopupGeometry;
    bool lightWithinScreen = false;
    bool lightScreenshotOk = true;
    QTimer::singleShot(30, &window, [&] {
        auto *active = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        lightPopup = active;
        if (!active)
            return;
        lightPopupGeometry = active->frameGeometry();
        if (const auto *screen = window.screen() ? window.screen() : QGuiApplication::primaryScreen())
            lightWithinScreen = screen->availableGeometry().contains(lightPopupGeometry);
        const auto shotPath = qEnvironmentVariable("QUESAIL_QT_MENU_LIGHT_SHOT");
        if (!shotPath.isEmpty())
            lightScreenshotOk = active->grab().save(shotPath);
        lightPrimary->trigger();
        active->close();
    });
    lightMenu->execAt(QPoint(100000, 100000), &window, false);
    QCOMPARE(lightPopup, static_cast<QWidget *>(lightMenu.get()));
    QVERIFY(lightTriggered);
    QVERIFY(lightWithinScreen);
    QVERIFY(lightScreenshotOk);

    quesail::ui::setCurrentThemeMode(quesail::ui::ThemeMode::Dark);
    quesail::ui::applyTheme(&window, quesail::ui::ThemeMode::Dark);
    const auto darkColors = quesail::themeSpecById(QStringLiteral("dark")).colors; QVERIFY(qApp->styleSheet().contains(darkColors.menuPopupBg)); QVERIFY(qApp->styleSheet().contains(darkColors.border));

    bool darkTriggered = false;
    QAction *darkPrimary = nullptr;
    auto darkMenu = buildMenu(darkPrimary, darkTriggered);
    QWidget *darkPopup = nullptr;
    bool darkScreenshotOk = true;
    QTimer::singleShot(30, &window, [&] {
        auto *active = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        darkPopup = active;
        if (!active)
            return;
        const auto shotPath = qEnvironmentVariable("QUESAIL_QT_MENU_DARK_SHOT");
        if (!shotPath.isEmpty())
            darkScreenshotOk = active->grab().save(shotPath);
        darkPrimary->trigger();
        active->close();
    });
    darkMenu->execAt(window.mapToGlobal(QPoint(40, 40)), &window, false);
    QCOMPARE(darkPopup, static_cast<QWidget *>(darkMenu.get()));
    QVERIFY(darkTriggered);
    QVERIFY(darkScreenshotOk);
}

void UiTest::unifiedNavigationSearchBarAndThinSplitters() {
    using namespace quesail;
    {
        NavigationPane::SearchOptions opt;
        QVERIFY(NavigationPane::matchObjectName("orders", "order", opt).matched);
        QVERIFY(!NavigationPane::matchObjectName("tesat", "tst", opt).matched);

        opt.matchMode = NavigationPane::SearchMatchMode::Fuzzy;
        const auto fuzzyHit = NavigationPane::matchObjectName("tesat", "tst", opt);
        QVERIFY(fuzzyHit.matched);
        QCOMPARE(fuzzyHit.ranges, (QVector<QPoint>{QPoint(0, 1), QPoint(2, 1), QPoint(4, 1)}));
        opt.caseSensitive = true;
        QVERIFY(!NavigationPane::matchObjectName("tesat", "TST", opt).matched);
        QVERIFY(NavigationPane::matchObjectName("tesat", "tst", opt).matched);

        opt = {};
        opt.matchMode = NavigationPane::SearchMatchMode::Exact;
        QVERIFY(NavigationPane::matchObjectName("tesat", "TESAT", opt).matched);
        QVERIFY(!NavigationPane::matchObjectName("tesat_2", "tesat", opt).matched);
        opt.caseSensitive = true;
        QVERIFY(!NavigationPane::matchObjectName("tesat", "TESAT", opt).matched);

        opt = {};
        opt.matchMode = NavigationPane::SearchMatchMode::Regex;
        QVERIFY(NavigationPane::matchObjectName("tesat", "^te.*t$", opt).matched);
        QVERIFY(!NavigationPane::matchObjectName("orders", "^te.*t$", opt).matched);
        QString regexErr;
        QVERIFY(!NavigationPane::matchObjectName("tesat", "[abc", opt, &regexErr).matched);
        QVERIFY(!regexErr.isEmpty());

        opt = {};
        opt.matchMode = NavigationPane::SearchMatchMode::Wildcard;
        QVERIFY(NavigationPane::matchObjectName("tesat", "tes*, !*_bak", opt).matched);
        QVERIFY(!NavigationPane::matchObjectName("tesat_bak", "tes*, !*_bak", opt).matched);
    }

    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const auto path = localStorePath(directory.path());
    ConnectionProfile connA;
    connA.id = "search-conn-a";
    connA.name = "AppDB";
    connA.driver = DatabaseKind::PostgreSQL;
    connA.database = "app";
    ConnectionProfile connB;
    connB.id = "search-conn-b";
    connB.name = "OtherDB";
    connB.driver = DatabaseKind::PostgreSQL;
    connB.database = "other";
    ProfileStore(path).save({connA, connB});

    {
        MetadataStore cache(path);
        MetadataSnapshot snapA;
        snapA.profileId = connA.id;
        snapA.identity = metadataIdentity(connA);
        snapA.database = connA.database;
        snapA.schema = "public";
        snapA.driver = connA.driver;
        snapA.key = metadataKey(connA, snapA.database, snapA.schema);
        snapA.refreshedMs = QDateTime::currentMSecsSinceEpoch();
        for (const QString &tbl : {"tesat", "tesat_bak", "demo_tbl"}) {
            MetadataObject obj;
            obj.key = obj.name = tbl;
            obj.kind = "table";
            obj.database = snapA.database;
            obj.schema = snapA.schema;
            snapA.objects.push_back(obj);
        }
        for (const auto &extra : {QPair<QString, QString>{"view", "demo_view"},
                                  QPair<QString, QString>{"function", "demo_fn"},
                                  QPair<QString, QString>{"trigger", "demo_trg"}}) {
            MetadataObject obj;
            obj.kind = extra.first;
            obj.key = obj.name = extra.second;
            obj.database = snapA.database;
            obj.schema = snapA.schema;
            snapA.objects.push_back(obj);
        }
        cache.replace(snapA);

        const QString qDirPath = quesail::queryLibraryDirectory(
            directory.path(), connA.id, connA.database, "public");
        QVERIFY(QDir().mkpath(qDirPath));
        QFile qFile(QDir(qDirPath).filePath("demo_query.sql"));
        QVERIFY(qFile.open(QIODevice::WriteOnly | QIODevice::Truncate));
        qFile.write("SELECT 1;\n");
        qFile.close();

        MetadataSnapshot snapB;
        snapB.profileId = connB.id;
        snapB.identity = metadataIdentity(connB);
        snapB.database = connB.database;
        snapB.schema = "public";
        snapB.driver = connB.driver;
        snapB.key = metadataKey(connB, snapB.database, snapB.schema);
        snapB.refreshedMs = QDateTime::currentMSecsSinceEpoch();
        MetadataObject otherObj;
        otherObj.key = otherObj.name = "tesat";
        otherObj.kind = "table";
        otherObj.database = snapB.database;
        otherObj.schema = snapB.schema;
        snapB.objects.push_back(otherObj);
        cache.replace(snapB);
    }

    const auto prevTheme = quesail::ui::currentThemeId();
    const auto prevLang = quesail::currentUiLanguage();
    const auto restoreTheme = qScopeGuard([&] {
        quesail::setCurrentUiLanguage(prevLang);
        quesail::ui::setCurrentThemeId(prevTheme);
        QWidget dummy;
        quesail::ui::applyTheme(&dummy, quesail::activeThemeSpec());
    });

    MainWindow window(directory.path());
    quesail::ui::setCurrentThemeId(QStringLiteral("dark"));
    quesail::ui::applyTheme(&window, quesail::activeThemeSpec());
    window.resize(1120, 720);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));

    if (auto *wsSplit = window.findChild<QSplitter *>("workspaceSplitter"))
        QCOMPARE(wsSplit->handleWidth(), 1);
    if (auto *aiSplit = window.findChild<QSplitter *>("aiWorkspaceSplitter"))
        QCOMPARE(aiSplit->handleWidth(), 1);
    if (auto *qrSplit = window.findChild<QSplitter *>("queryResultSplitter"))
        QCOMPARE(qrSplit->handleWidth(), 1);

    auto *nav = window.findChild<NavigationPane *>();
    auto *tree = window.findChild<QTreeWidget *>("connectionTree");
    auto *search = window.findChild<QLineEdit *>("connectionSearch");
    auto *searchBar = window.findChild<QFrame *>("navigationSearchBar");
    auto *optionsBtn = window.findChild<QToolButton *>("navSearchOptions");
    auto *results = window.findChild<QTreeWidget *>("cachedNavigationResults");
    auto *title = window.findChild<QLabel *>("cachedNavigationResultsTitle");
    QVERIFY(nav && tree && search && searchBar && optionsBtn && results && title);
    QCOMPARE(window.findChild<QToolButton *>("locateNavigationItem"), nullptr);
    QVERIFY(searchBar->isAncestorOf(search) && searchBar->isAncestorOf(optionsBtn));

    auto *actExact = optionsBtn->findChild<QAction *>("navSearchModeExact");
    auto *actFuzzy = optionsBtn->findChild<QAction *>("navSearchModeFuzzy");
    auto *actRegex = optionsBtn->findChild<QAction *>("navSearchModeRegex");
    auto *actWildcard = optionsBtn->findChild<QAction *>("navSearchModeWildcard");
    auto *actScope = optionsBtn->findChild<QAction *>("navSearchCurrentScope");
    auto *actCase = optionsBtn->findChild<QAction *>("navSearchCaseSensitive");
    auto *actTypeConn = optionsBtn->findChild<QAction *>("navSearchTypeConnection");
    auto *actTypeDbSchema = optionsBtn->findChild<QAction *>("navSearchTypeDatabaseSchema");
    auto *actTypeTable = optionsBtn->findChild<QAction *>("navSearchTypeTable");
    auto *actTypeView = optionsBtn->findChild<QAction *>("navSearchTypeView");
    auto *actTypeRoutine = optionsBtn->findChild<QAction *>("navSearchTypeRoutine");
    auto *actTypeTrigger = optionsBtn->findChild<QAction *>("navSearchTypeTrigger");
    auto *actTypeQuery = optionsBtn->findChild<QAction *>("navSearchTypeQuery");
    auto *actClear = optionsBtn->findChild<QAction *>("navSearchClearOptions");
    QVERIFY(actExact && actFuzzy && actRegex && actWildcard && actScope && actCase &&
            actTypeConn && actTypeDbSchema && actTypeTable && actTypeView &&
            actTypeRoutine && actTypeTrigger && actTypeQuery && actClear);
    QVERIFY(!actClear->isEnabled());
    QCOMPARE(optionsBtn->toolButtonStyle(), Qt::ToolButtonIconOnly);

    // Dark theme HoverDetails card uses theme colors instead of light hardcoded colors
    {
        auto *connAItem = nav->connectionItem(connA.id);
        QVERIFY(connAItem);
        const QPoint pt = tree->visualItemRect(connAItem).center();
        QHelpEvent tipEvent(QEvent::ToolTip, pt, tree->viewport()->mapToGlobal(pt));
        QApplication::sendEvent(tree->viewport(), &tipEvent);
        auto *hoverCard = tree->findChild<QFrame *>("hoverDetailsCard");
        QVERIFY(hoverCard && hoverCard->isVisible());
        const auto &darkColors = quesail::activeThemeSpec().colors;
        QVERIFY(!hoverCard->styleSheet().contains(QStringLiteral("#eef5fc"), Qt::CaseInsensitive));
        QVERIFY(!hoverCard->styleSheet().contains(QStringLiteral("#20384f"), Qt::CaseInsensitive));
        QVERIFY(hoverCard->styleSheet().contains(darkColors.bgSubtle));
        QVERIFY(hoverCard->styleSheet().contains(darkColors.textPrimary));
        auto *header = hoverCard->findChild<QWidget *>("hoverDetailsHeader");
        QVERIFY(header);
        const QImage headerImg = header->grab().toImage();
        QCOMPARE(headerImg.pixelColor(headerImg.width() / 2, headerImg.height() / 2),
                 QColor(darkColors.bgSubtle));
        QEvent leave(QEvent::Leave);
        QApplication::sendEvent(tree->viewport(), &leave);
        QVERIFY(!hoverCard->isVisible());
    }

    // Menu structure: CaseSensitive in match-rule group; Scope separate; 7 type filters before Clear; compact width & font
    {
        auto *optMenu = optionsBtn->findChild<QMenu *>("navSearchOptionsMenu");
        QVERIFY(optMenu);
        QVERIFY(optMenu->minimumWidth() <= 140);
        QVERIFY(optMenu->font().pixelSize() <= qMax(10, quesail::ui::currentUiFontSizePx() - 1));
        const QList<QAction *> actions = optMenu->actions();
        QList<int> seps;
        for (int i = 0; i < actions.size(); ++i) {
            if (actions[i]->isSeparator())
                seps << i;
        }
        QCOMPARE(seps.size(), 3);
        const int idxCase = actions.indexOf(actCase);
        const int idxScope = actions.indexOf(actScope);
        QVERIFY(idxCase >= 0 && idxCase < seps[0]);
        QVERIFY(idxScope > seps[0] && idxScope < seps[1]);
        for (QAction *typeAct : {actTypeConn, actTypeDbSchema, actTypeTable, actTypeView,
                                 actTypeRoutine, actTypeTrigger, actTypeQuery}) {
            const int idxType = actions.indexOf(typeAct);
            QVERIFY(idxType > seps[1] && idxType < seps[2]);
        }
        QVERIFY(actions.indexOf(actClear) > seps[2]);
    }

    // Mutually exclusive mode switching and clearing
    actExact->trigger();
    QVERIFY(actExact->isChecked());
    QCOMPARE(optionsBtn->text(), QString("1"));
    QVERIFY(optionsBtn->toolTip().contains(QString("精确匹配")));
    QVERIFY(actClear->isEnabled());

    actFuzzy->trigger();
    QVERIFY(actFuzzy->isChecked());
    QVERIFY(!actExact->isChecked());
    QCOMPARE(optionsBtn->text(), QString("1"));
    QVERIFY(optionsBtn->toolTip().contains(QString("模糊匹配（子序列）")));

    // Non-mutually-exclusive options combine freely
    actScope->trigger();
    actCase->trigger();
    QVERIFY(actFuzzy->isChecked() && actScope->isChecked() && actCase->isChecked());
    QCOMPARE(optionsBtn->text(), QString("3"));
    QVERIFY(optionsBtn->toolTip().contains(QString("模糊匹配（子序列）")));
    QVERIFY(optionsBtn->toolTip().contains(QString("仅当前库")));
    QVERIFY(optionsBtn->toolTip().contains(QString("区分大小写")));

    // Clicking an active mutually-exclusive mode clears only that mode
    actFuzzy->trigger();
    QVERIFY(!actFuzzy->isChecked() && actScope->isChecked() && actCase->isChecked());
    QCOMPARE(optionsBtn->text(), QString("2"));
    QVERIFY(optionsBtn->toolTip().contains(QString("仅当前库")));
    QVERIFY(optionsBtn->toolTip().contains(QString("区分大小写")));

    // Clear all options
    actClear->trigger();
    QVERIFY(!actExact->isChecked() && !actFuzzy->isChecked() && !actRegex->isChecked() &&
            !actWildcard->isChecked() && !actScope->isChecked() && !actCase->isChecked());
    QVERIFY(!actClear->isEnabled());
    QCOMPARE(optionsBtn->toolButtonStyle(), Qt::ToolButtonIconOnly);

    // Default Contains: tst does NOT match tesat
    search->setText("tst");
    QTRY_COMPARE(title->text(), QString("缓存中没有匹配的对象"));
    QCOMPARE(results->topLevelItemCount(), 0);

    // Switch to Fuzzy: tst matches tesat in both connections
    actFuzzy->trigger();
    QTRY_COMPARE(results->topLevelItemCount(), 2);

    // Combine with Current Database Only (select connA)
    tree->setCurrentItem(nav->connectionItem(connA.id));
    actScope->trigger();
    QTRY_COMPARE(results->topLevelItemCount(), 1);
    QVERIFY(search->width() >= 60);
    QVERIFY(optionsBtn->width() <= 48);

    // Optional real-Cocoa visual inspection screenshots
    const auto barShot = qEnvironmentVariable("QUESAIL_NAV_SEARCH_SHOT");
    if (!barShot.isEmpty())
        QVERIFY(nav->grab().save(barShot));
    const auto menuShot = qEnvironmentVariable("QUESAIL_NAV_SEARCH_MENU_SHOT");
    if (auto *optMenu = optionsBtn->findChild<QMenu *>("navSearchOptionsMenu");
        !menuShot.isEmpty() && optMenu) {
        bool menuCaptured = false;
        QTimer::singleShot(40, &window, [&] {
            if (auto *popup = qobject_cast<QMenu *>(QApplication::activePopupWidget())) {
                menuCaptured = popup->grab().save(menuShot);
                popup->close();
            }
        });
        optMenu->exec(optionsBtn->mapToGlobal(QPoint(0, -180)));
        QVERIFY(menuCaptured);
    }

    // Invalid regex displays diagnostic error without clearing results loop
    actClear->trigger();
    actRegex->trigger();
    search->setText("[abc");
    QTRY_VERIFY(title->text().startsWith(QString("正则表达式无效：")));

    search->setText("^tes.*t$");
    QTRY_COMPARE(results->topLevelItemCount(), 2);

    actWildcard->trigger();
    QVERIFY(!actRegex->isChecked() && actWildcard->isChecked());
    search->setText("tes*, !*_bak");
    QTRY_COMPARE(results->topLevelItemCount(), 2);

    // Object type filtering in navigation search
    auto collectResultLeaves = [&](const QString &kind) {
        QStringList names;
        std::function<void(QTreeWidgetItem *)> walk = [&](QTreeWidgetItem *item) {
            if (!item) return;
            const auto node = item->data(0, Qt::UserRole + 2).value<CatalogNode>();
            if (item->childCount() == 0 && node.kind == kind)
                names << item->text(0);
            for (int i = 0; i < item->childCount(); ++i)
                walk(item->child(i));
        };
        for (int i = 0; i < results->topLevelItemCount(); ++i)
            walk(results->topLevelItem(i));
        return names;
    };

    actClear->trigger();
    search->setText("demo");
    QTRY_VERIFY(!collectResultLeaves("table").isEmpty() &&
                !collectResultLeaves("view").isEmpty() &&
                !collectResultLeaves("function").isEmpty() &&
                !collectResultLeaves("trigger").isEmpty() &&
                !collectResultLeaves("queryLibraryFile").isEmpty());

    actTypeTable->trigger();
    QTRY_COMPARE(collectResultLeaves("table"), QStringList({"demo_tbl"}));
    QVERIFY(collectResultLeaves("view").isEmpty());
    QVERIFY(collectResultLeaves("function").isEmpty());
    QVERIFY(collectResultLeaves("trigger").isEmpty());
    QVERIFY(collectResultLeaves("queryLibraryFile").isEmpty());

    actTypeTable->trigger();
    actTypeView->trigger();
    QTRY_COMPARE(collectResultLeaves("view"), QStringList({"demo_view"}));
    QVERIFY(collectResultLeaves("table").isEmpty());

    actTypeView->trigger();
    actTypeRoutine->trigger();
    QTRY_COMPARE(collectResultLeaves("function"), QStringList({"demo_fn"}));
    QVERIFY(collectResultLeaves("view").isEmpty());

    actTypeRoutine->trigger();
    actTypeTrigger->trigger();
    QTRY_COMPARE(collectResultLeaves("trigger"), QStringList({"demo_trg"}));
    QVERIFY(collectResultLeaves("function").isEmpty());

    actTypeTrigger->trigger();
    actTypeQuery->trigger();
    QTRY_COMPARE(collectResultLeaves("queryLibraryFile"), QStringList({"demo_query"}));
    {
        QSignalSpy queryOpenSpy(nav, &NavigationPane::queryLibraryFileRequested);
        QTreeWidgetItem *queryLeaf = nullptr;
        std::function<void(QTreeWidgetItem *)> findQuery = [&](QTreeWidgetItem *it) {
            if (!it || queryLeaf) return;
            const auto node = it->data(0, Qt::UserRole + 2).value<CatalogNode>();
            if (node.kind == "queryLibraryFile") { queryLeaf = it; return; }
            for (int i = 0; i < it->childCount(); ++i) findQuery(it->child(i));
        };
        for (int i = 0; i < results->topLevelItemCount(); ++i) findQuery(results->topLevelItem(i));
        QVERIFY(queryLeaf);
        results->scrollToItem(queryLeaf);
        const QPoint pt = results->visualItemRect(queryLeaf).center();
        QTest::mouseClick(results->viewport(), Qt::LeftButton, Qt::NoModifier, pt);
        QTest::mouseDClick(results->viewport(), Qt::LeftButton, Qt::NoModifier, pt);
        QTest::mouseRelease(results->viewport(), Qt::LeftButton, Qt::NoModifier, pt);
        QTRY_COMPARE(queryOpenSpy.count(), 1);
    }

    // Multi-select type filter: Table + Trigger
    actTypeQuery->trigger();
    actTypeTable->trigger();
    actTypeTrigger->trigger();
    QTRY_VERIFY(collectResultLeaves("table") == QStringList({"demo_tbl"}) &&
                collectResultLeaves("trigger") == QStringList({"demo_trg"}) &&
                collectResultLeaves("view").isEmpty());

    // Connection type filter
    actClear->trigger();
    actTypeConn->trigger();
    search->setText("AppDB");
    QTRY_COMPARE(results->topLevelItemCount(), 1);
    QCOMPARE(results->topLevelItem(0)->text(0), QString("AppDB"));
    QCOMPARE(results->topLevelItem(0)->childCount(), 0);

    // Database/Schema type filter (matches schema "public" across both AppDB and OtherDB)
    actTypeConn->trigger();
    actTypeDbSchema->trigger();
    search->setText("public");
    QTRY_COMPARE(collectResultLeaves("schema"), QStringList({"public", "public"}));

    // Clear resets all type filters too
    actClear->trigger();
    QVERIFY(!actTypeConn->isChecked() && !actTypeDbSchema->isChecked() &&
            !actTypeTable->isChecked() && !actTypeView->isChecked() &&
            !actTypeRoutine->isChecked() && !actTypeTrigger->isChecked() &&
            !actTypeQuery->isChecked());
    QVERIFY(!actClear->isEnabled());
    QCOMPARE(optionsBtn->toolButtonStyle(), Qt::ToolButtonIconOnly);
}

void UiTest::submenuHoverSwitchingIsResponsiveAndPreservesDiagonalEntry() {
    const QString prevStyleName = QApplication::style() ? QApplication::style()->objectName() : QString();
    QApplication::setStyle(new quesail::ui::ChromeStyle);
    const auto restoreStyle = qScopeGuard([prevStyleName] {
        if (!prevStyleName.isEmpty()) {
            if (auto *s = QStyleFactory::create(prevStyleName))
                QApplication::setStyle(s);
        }
    });

    QWidget host;
    host.resize(240, 180);
    host.show();
    QVERIFY(QTest::qWaitForWindowExposed(&host));

    quesail::ui::ContextMenu menu(&host);
    menu.setStyleSheet(quesail::ui::menuStyleSheet(quesail::activeThemeSpec()));

    QCOMPARE(menu.style()->styleHint(QStyle::SH_Menu_SloppySubMenus, nullptr, &menu), 1);
    QCOMPARE(menu.style()->styleHint(QStyle::SH_Menu_SubMenuPopupDelay, nullptr, &menu), 60);
    QCOMPARE(menu.style()->styleHint(QStyle::SH_Menu_SubMenuSloppyCloseTimeout, nullptr, &menu), 160);
    QCOMPARE(menu.style()->styleHint(QStyle::SH_Menu_SubMenuSloppySelectOtherActions, nullptr, &menu), 1);
    QCOMPARE(menu.style()->styleHint(QStyle::SH_Menu_SubMenuUniDirection, nullptr, &menu), 1);
    QCOMPARE(menu.style()->styleHint(QStyle::SH_Menu_SubMenuUniDirectionFailCount, nullptr, &menu), 0);

    menu.addAction(QStringLiteral("打开表"));
    auto *sub = menu.addMenu(QStringLiteral("新建对象"));
    for (int i = 0; i < 6; ++i)
        sub->addAction(QStringLiteral("子项 %1").arg(i));
    auto *refreshAct = menu.addAction(QStringLiteral("刷新"));
    menu.addAction(QStringLiteral("删除"));

    menu.popup(host.mapToGlobal(QPoint(40, 40)));
    QTRY_VERIFY(menu.isVisible());
    QCoreApplication::processEvents();
    const auto guard = qScopeGuard([&] { menu.hide(); });

    auto sendMove = [&](const QPoint &local) {
        QMouseEvent ev(QEvent::MouseMove, QPointF(local), QPointF(menu.mapToGlobal(local)),
                       Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QCoreApplication::sendEvent(&menu, &ev);
    };

    const QPoint subCenter = menu.actionGeometry(sub->menuAction()).center();
    const QPoint refreshCenter = menu.actionGeometry(refreshAct).center();

    sendMove(subCenter);
    QTRY_VERIFY_WITH_TIMEOUT(sub->isVisible(), 250);
    QCOMPARE(menu.activeAction(), sub->menuAction());

    // Moving vertically to a non-submenu item must update activeAction immediately (0 ms lag).
    sendMove(QPoint(subCenter.x(), refreshCenter.y()));
    QCoreApplication::processEvents();
    QCOMPARE(menu.activeAction(), refreshAct);

    // Next vertical move inside the non-submenu item immediately closes the old submenu.
    sendMove(QPoint(subCenter.x(), refreshCenter.y() + 2));
    QCoreApplication::processEvents();
    QVERIFY(!sub->isVisible());
    QCOMPARE(menu.activeAction(), refreshAct);

    // Diagonal glide toward the open submenu keeps it open without prematurely closing.
    sendMove(subCenter);
    QTRY_VERIFY_WITH_TIMEOUT(sub->isVisible(), 250);
    const int dir = (sub->x() >= menu.x()) ? 1 : -1;
    sendMove(QPoint(subCenter.x() + 20 * dir, refreshCenter.y() - 4));
    sendMove(QPoint(subCenter.x() + 45 * dir, refreshCenter.y()));
    QCoreApplication::processEvents();
    QVERIFY(sub->isVisible());
}

void UiTest::compactCheckboxesZeroNavMarginAndThinScrollbars() {
    QTemporaryDir workspace;
    QVERIFY(workspace.isValid());
    MainWindow window(withSqliteFixture(workspace.path()));
    quesail::ui::applyTheme(&window);

    auto *navigation = window.findChild<NavigationPane *>("navigationPane");
    QVERIFY(navigation && navigation->layout());
    QCOMPARE(navigation->layout()->contentsMargins(), QMargins(0, 0, 0, 0));

    const QString css = qApp->styleSheet();
    QVERIFY(css.contains(QStringLiteral("QCheckBox::indicator { width:12px; height:12px;")));
    QVERIFY(css.contains(QStringLiteral("QScrollBar:vertical { width:6px;")));
    QVERIFY(css.contains(QStringLiteral("QScrollBar:horizontal { height:6px;")));
}

void UiTest::connectionTypeSearchSupportsChinesePinyinOnlyInChineseUi() {
    using namespace quesail;
    const auto restoreLang = qScopeGuard([] { setCurrentUiLanguage(UiLanguage::ZhCn); });
    setCurrentUiLanguage(UiLanguage::ZhCn);

    const auto match = [](const QString &name, const QString &q, UiLanguage lang = UiLanguage::ZhCn) {
        return ui::matchesConnectionTypeQuery(name, QString(), QString(), q, lang);
    };
    QVERIFY(match(QStringLiteral("瀚高 HighGo"), QStringLiteral("hangao")));
    QVERIFY(match(QStringLiteral("瀚高 HighGo"), QStringLiteral("hano")));
    QVERIFY(match(QStringLiteral("瀚高 HighGo"), QStringLiteral("hg")));
    QVERIFY(match(QStringLiteral("瀚高 HighGo"), QStringLiteral("han")));
    QVERIFY(match(QStringLiteral("瀚高 HighGo"), QStringLiteral("gao")));
    QVERIFY(match(QStringLiteral("达梦 DM8"), QStringLiteral("dameng")));
    QVERIFY(match(QStringLiteral("达梦 DM8"), QStringLiteral("dme")));
    QVERIFY(match(QStringLiteral("达梦 DM8"), QStringLiteral("dm8")));
    QVERIFY(match(QStringLiteral("金仓 KingbaseES"), QStringLiteral("jincang")));
    QVERIFY(match(QStringLiteral("金仓 KingbaseES"), QStringLiteral("jc")));
    QVERIFY(match(QStringLiteral("阿里云 OSS"), QStringLiteral("aliyun")));
    QVERIFY(match(QStringLiteral("阿里云 OSS"), QStringLiteral("aly")));
    QVERIFY(match(QStringLiteral("阿里云 OSS"), QStringLiteral("alyoss")));
    QVERIFY(match(QStringLiteral("阿里云 OSS"), QStringLiteral("aliyun oss")));
    QVERIFY(match(QStringLiteral("腾讯云 TDSQL MySQL"), QStringLiteral("txy")));
    QVERIFY(match(QStringLiteral("腾讯云 TDSQL MySQL"), QStringLiteral("tengxun mysql")));
    QVERIFY(match(QStringLiteral("串口通信"), QStringLiteral("chuankou")));
    QVERIFY(match(QStringLiteral("串口通信"), QStringLiteral("cktx")));
    QVERIFY(!match(QStringLiteral("串口通信"), QStringLiteral("hano")));
    QVERIFY(!match(QStringLiteral("星环 ArgoDB"), QStringLiteral("hano")));

    QVERIFY(!match(QStringLiteral("瀚高 HighGo"), QStringLiteral("hangao"), UiLanguage::EnUs));
    QVERIFY(!match(QStringLiteral("瀚高 HighGo"), QStringLiteral("hano"), UiLanguage::EnUs));
    QVERIFY(match(QStringLiteral("瀚高 HighGo"), QStringLiteral("HighGo"), UiLanguage::EnUs));

    QueryService service;
    ConnectionProfile profile;
    ConnectionDialog picker(profile, false, {}, service, nullptr, true, false);
    picker.show();
    QCoreApplication::processEvents();

    auto *search = picker.findChild<QLineEdit *>(QStringLiteral("connectionTypeSearch"));
    auto *highgo = picker.findChild<QToolButton *>(QStringLiteral("choose_highgo"));
    auto *dameng = picker.findChild<QToolButton *>(QStringLiteral("choose_dameng"));
    auto *serial = picker.findChild<QToolButton *>(QStringLiteral("choose_serial_port"));
    QVERIFY(search && highgo && dameng && serial);

    search->setText(QStringLiteral("hangao"));
    QVERIFY(highgo->isVisible());
    QVERIFY(!dameng->isVisible());

    search->setText(QStringLiteral("hano"));
    QVERIFY(highgo->isVisible());
    QVERIFY(!dameng->isVisible());
    QVERIFY(!serial->isVisible());

    setCurrentUiLanguage(UiLanguage::EnUs);
    search->setText(QStringLiteral("hangao"));
    QVERIFY(!highgo->isVisible());
    search->setText(QStringLiteral("hano"));
    QVERIFY(!highgo->isVisible());
}

void UiTest::searchNoSqlWorkspaceTabsQuickCommandsAndAutoRefresh() {
    using namespace quesail;
    constexpr int kProfileRole = Qt::UserRole;
    constexpr int kCatalogRole = Qt::UserRole + 2;
    constexpr int kLoadedRole = Qt::UserRole + 3;
    constexpr int kNavigationCountRole = Qt::UserRole + 11;

    QStringList indices{QStringLiteral("orders-2026")};
    QList<QPair<QString, QString>> aliases{
        {QStringLiteral("orders-live"), QStringLiteral("orders-2026")}};

    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost, 0));
    QObject::connect(&server, &QTcpServer::newConnection, &server, [&] {
        while (server.hasPendingConnections()) {
            QTcpSocket *socket = server.nextPendingConnection();
            QObject::connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            auto reqBuf = std::make_shared<QByteArray>();
            QObject::connect(socket, &QTcpSocket::readyRead, socket, [socket, reqBuf, &indices, &aliases] {
                *reqBuf += socket->readAll();
                const int sep = reqBuf->indexOf("\r\n\r\n");
                if (sep < 0)
                    return;
                const QByteArray headerBlock = reqBuf->left(sep);
                const QList<QByteArray> lines = headerBlock.split('\n');
                const QByteArray firstLine = lines.isEmpty() ? QByteArray{} : lines.first().trimmed();
                int contentLength = 0;
                for (const QByteArray &ln : lines) {
                    if (ln.toLower().startsWith("content-length:"))
                        contentLength = ln.mid(ln.indexOf(':') + 1).trimmed().toInt();
                }
                if (reqBuf->size() < sep + 4 + contentLength)
                    return;
                const QByteArray reqBody = reqBuf->mid(sep + 4, contentLength);

                const auto sendHttp = [socket](int code, const QByteArray &statusText, const QByteArray &jsonBody) {
                    const QByteArray resp =
                        "HTTP/1.1 " + QByteArray::number(code) + " " + statusText + "\r\n"
                        "Content-Type: application/json\r\n"
                        "X-Elastic-Product: Elasticsearch\r\n"
                        "Connection: close\r\n"
                        "Content-Length: " + QByteArray::number(jsonBody.size()) + "\r\n\r\n" +
                        jsonBody;
                    socket->write(resp);
                    socket->disconnectFromHost();
                };

                const QList<QByteArray> parts = firstLine.split(' ');
                const QByteArray method = parts.value(0);
                const QByteArray target = parts.value(1);
                const QByteArray path = target.split('?').value(0);

                if (method == "GET" && path == "/") {
                    sendHttp(200, "OK",
                             R"({"name":"node-1","tagline":"You Know, for Search","version":{"number":"8.11.3"}})");
                    return;
                }
                if (method == "GET" && path == "/_cat/indices") {
                    QJsonArray arr;
                    for (const QString &idx : indices) {
                        arr.append(QJsonObject{
                            {QStringLiteral("index"), idx},
                            {QStringLiteral("uuid"), QStringLiteral("uuid-") + idx},
                            {QStringLiteral("health"), QStringLiteral("green")},
                            {QStringLiteral("status"), QStringLiteral("open")},
                            {QStringLiteral("docs.count"), QStringLiteral("10")},
                        });
                    }
                    sendHttp(200, "OK", QJsonDocument(arr).toJson(QJsonDocument::Compact));
                    return;
                }
                if (method == "GET" && path == "/_cat/aliases") {
                    QJsonArray arr;
                    for (const auto &pair : aliases) {
                        arr.append(QJsonObject{
                            {QStringLiteral("alias"), pair.first},
                            {QStringLiteral("index"), pair.second},
                        });
                    }
                    sendHttp(200, "OK", QJsonDocument(arr).toJson(QJsonDocument::Compact));
                    return;
                }
                if (method == "GET" && path.endsWith("/_settings/index.uuid")) {
                    const QString idx = QUrl::fromPercentEncoding(
                        path.mid(1, path.size() - 1 - QByteArray("/_settings/index.uuid").size()));
                    const QJsonObject payload{{idx, QJsonObject{
                        {QStringLiteral("settings"), QJsonObject{{QStringLiteral("index.uuid"), QStringLiteral("uuid-") + idx}}}
                    }}};
                    sendHttp(200, "OK", QJsonDocument(payload).toJson(QJsonDocument::Compact));
                    return;
                }
                if (method == "PUT" && !path.startsWith("/_")) {
                    const QString idx = QUrl::fromPercentEncoding(path.mid(1));
                    if (!indices.contains(idx))
                        indices.append(idx);
                    const QJsonObject bodyObj = QJsonDocument::fromJson(reqBody).object();
                    const QJsonObject aliasObj = bodyObj.value(QStringLiteral("aliases")).toObject();
                    for (auto it = aliasObj.constBegin(); it != aliasObj.constEnd(); ++it) {
                        const QPair<QString, QString> pair{it.key(), idx};
                        if (!aliases.contains(pair))
                            aliases.append(pair);
                    }
                    sendHttp(200, "OK", R"({"acknowledged":true})");
                    return;
                }
                if (method == "DELETE" && !path.startsWith("/_")) {
                    const QString idx = QUrl::fromPercentEncoding(path.mid(1));
                    indices.removeAll(idx);
                    for (int i = aliases.size() - 1; i >= 0; --i) {
                        if (aliases.at(i).second == idx)
                            aliases.removeAt(i);
                    }
                    sendHttp(200, "OK", R"({"acknowledged":true})");
                    return;
                }
                sendHttp(404, "Not Found", R"({"error":"unhandled"})");
            });
        }
    });

    QTemporaryDir directory;
    const auto dataDir = withSqliteFixture(directory.path());
    ProfileStore store(localStorePath(dataDir));
    auto workspace = store.loadWorkspace();
    QVERIFY(!workspace.connections.isEmpty());
    const QString sqliteId = workspace.connections.first().id;

    ConnectionProfile es;
    es.id = QStringLiteral("es-workspace-test");
    es.name = QStringLiteral("ES Workspace");
    es.driver = DatabaseKind::Elasticsearch;
    es.host = QStringLiteral("127.0.0.1");
    es.port = server.serverPort();
    es.tls = false;
    es.credentialSource = CredentialSource::Passwordless;
    es.advanced.connectTimeout = 3;
    workspace.connections.append(es);
    store.saveWorkspace(workspace);

    MainWindow window(dataDir);
    window.resize(1180, 780);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));

    auto *tabs = window.findChild<QTabWidget *>(QStringLiteral("queryTabs"));
    auto *nav = window.findChild<NavigationPane *>(QStringLiteral("navigationPane"));
    auto *tree = window.findChild<QTreeWidget *>(QStringLiteral("connectionTree"));
    QVERIFY(tabs && nav && tree);

    // 1. SQL-only result tabs hidden in Search NoSQL mode and restored for SQL mode.
    window.newQuery({}, es.id, {});
    auto *pane = qobject_cast<QueryPane *>(tabs->currentWidget());
    QVERIFY(pane && pane->resultTabs);

    const int primaryIdx = pane->resultTabs->indexOf(pane->primaryResultPage());
    const int messagesIdx = pane->resultTabs->indexOf(pane->messages);
    const int analysisIdx = pane->resultTabs->indexOf(pane->analysis);
    const int astIdx = pane->resultTabs->indexOf(pane->astView);
    const int genSqlIdx = pane->resultTabs->indexOf(pane->generatedSql->parentWidget());
    const int planIdx = pane->resultTabs->indexOf(pane->planView);
    QVERIFY(primaryIdx >= 0 && messagesIdx >= 0 && analysisIdx >= 0 && astIdx >= 0 && genSqlIdx >= 0 && planIdx >= 0);

    QVERIFY(pane->resultTabs->isTabVisible(primaryIdx));
    QVERIFY(pane->resultTabs->isTabVisible(messagesIdx));
    QVERIFY(!pane->resultTabs->isTabVisible(analysisIdx));
    QVERIFY(!pane->resultTabs->isTabVisible(astIdx));
    QVERIFY(!pane->resultTabs->isTabVisible(genSqlIdx));
    QVERIFY(!pane->resultTabs->isTabVisible(planIdx));

    auto *quickCmdBtn = pane->findChild<QToolButton *>(QStringLiteral("searchQuickCommands"));
    QVERIFY(quickCmdBtn && quickCmdBtn == pane->searchCommands_);
    QVERIFY(quickCmdBtn->isVisibleTo(pane));
    QVERIFY(quickCmdBtn->isEnabled());

    const int sqlConnIdx = pane->connection->findData(sqliteId);
    const int esConnIdx = pane->connection->findData(es.id);
    QVERIFY(sqlConnIdx >= 0 && esConnIdx >= 0);

    pane->connection->setCurrentIndex(sqlConnIdx);
    const int problemsIdx = pane->resultTabs->indexOf(pane->problemsPane);
    QVERIFY(problemsIdx >= 0 && pane->resultTabs->isTabVisible(problemsIdx) && pane->resultTabs->isTabVisible(planIdx));
    QVERIFY(!pane->resultTabs->isTabVisible(analysisIdx) && !pane->resultTabs->isTabVisible(astIdx) && !pane->resultTabs->isTabVisible(genSqlIdx));
    QVERIFY(!quickCmdBtn->isVisibleTo(pane));

    pane->resultTabs->setCurrentWidget(pane->planView);
    QCOMPARE(pane->resultTabs->currentWidget(), pane->planView);

    pane->connection->setCurrentIndex(esConnIdx);
    QVERIFY(!pane->resultTabs->isTabVisible(problemsIdx) && !pane->resultTabs->isTabVisible(planIdx));
    QVERIFY(!pane->resultTabs->isTabVisible(analysisIdx) && !pane->resultTabs->isTabVisible(astIdx) && !pane->resultTabs->isTabVisible(genSqlIdx));
    QVERIFY(pane->resultTabs->currentWidget() == pane->primaryResultPage() ||
            pane->resultTabs->currentWidget() == pane->messages);
    QVERIFY(quickCmdBtn->isVisibleTo(pane));

    // 2. Quick-command menu populates valid ES JSON templates and preserves undoability.
    QMenu *cmdMenu = quickCmdBtn->menu();
    QVERIFY(cmdMenu);
    emit cmdMenu->aboutToShow();
    const auto findMenuAction = [&](const QString &zhLabel) -> QAction * {
        const QString translated = quesail::trText(zhLabel);
        for (QAction *act : cmdMenu->actions()) {
            if (act->property("i18nKey").toString() == zhLabel || act->text() == translated)
                return act;
        }
        return nullptr;
    };
    QAction *searchAct = findMenuAction(QStringLiteral("搜索文档"));
    QAction *createIdxAct = findMenuAction(QStringLiteral("新建索引"));
    QAction *aliasesAct = findMenuAction(QStringLiteral("列出别名"));
    QAction *deleteIdxAct = findMenuAction(QStringLiteral("删除索引"));
    QVERIFY(searchAct && createIdxAct && aliasesAct && deleteIdxAct);

    pane->editor->setPlainText(QStringLiteral("old-es-draft"));
    searchAct->trigger();
    const QJsonDocument searchDoc = QJsonDocument::fromJson(pane->editor->toPlainText().toUtf8());
    QVERIFY(searchDoc.isObject());
    QCOMPARE(searchDoc.object().value(QStringLiteral("operation")).toString(), QStringLiteral("search"));
    QCOMPARE(searchDoc.object().value(QStringLiteral("index")).toString(), QStringLiteral("my_index"));
    QVERIFY(searchDoc.object().value(QStringLiteral("body")).isObject());
    QVERIFY(pane->editor->document()->isUndoAvailable());
    pane->editor->undo();
    QCOMPARE(pane->editor->toPlainText(), QStringLiteral("old-es-draft"));

    createIdxAct->trigger();
    const QJsonDocument createDoc = QJsonDocument::fromJson(pane->editor->toPlainText().toUtf8());
    QVERIFY(createDoc.isObject());
    QCOMPARE(createDoc.object().value(QStringLiteral("operation")).toString(), QStringLiteral("createIndex"));

    // 3. Auto-refresh searchIndexes & searchAliases and badge counts after index-mutation queries.
    QTreeWidgetItem *esConnItem = nullptr;
    for (int i = 0; i < tree->topLevelItemCount(); ++i) {
        auto *top = tree->topLevelItem(i);
        if (top->data(0, kProfileRole).toString() == es.id) {
            esConnItem = top;
            break;
        }
    }
    QVERIFY(esConnItem);
    esConnItem->setExpanded(true);

    const auto findChildFolder = [&](const QString &kind) -> QTreeWidgetItem * {
        for (int i = 0; i < esConnItem->childCount(); ++i) {
            auto *child = esConnItem->child(i);
            const auto node = child->data(0, kCatalogRole).value<CatalogNode>();
            if (node.kind == kind)
                return child;
        }
        return nullptr;
    };

    QTreeWidgetItem *indexesFolder = nullptr;
    QTreeWidgetItem *aliasesFolder = nullptr;
    QTRY_VERIFY_WITH_TIMEOUT((indexesFolder = findChildFolder(QStringLiteral("searchIndexes"))) != nullptr &&
                                 (aliasesFolder = findChildFolder(QStringLiteral("searchAliases"))) != nullptr,
                             5000);

    // Keep searchAliases collapsed (prefetched badge count) and expand searchIndexes (loaded children + badge count).
    indexesFolder->setExpanded(true);
    QTRY_VERIFY_WITH_TIMEOUT(indexesFolder->data(0, kLoadedRole).toBool() &&
                                 indexesFolder->childCount() == 1 &&
                                 indexesFolder->data(0, kNavigationCountRole).toString() == QStringLiteral("1") &&
                                 aliasesFolder->data(0, kNavigationCountRole).toString() == QStringLiteral("1"),
                             5000);

    QSignalSpy finished(&window, &MainWindow::queryFinished);
    pane->editor->setPlainText(QStringLiteral(
        R"({"operation":"createIndex","index":"logs-2026","body":{"settings":{"number_of_shards":1},"mappings":{"properties":{"msg":{"type":"text"}}},"aliases":{"logs-live":{}}}})"));
    pane->run->click();
    QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 5000);

    QTRY_VERIFY_WITH_TIMEOUT(indexesFolder->childCount() == 2 &&
                                 indexesFolder->data(0, kNavigationCountRole).toString() == QStringLiteral("2") &&
                                 aliasesFolder->data(0, kNavigationCountRole).toString() == QStringLiteral("2"),
                             5000);

    aliasesFolder->setExpanded(true);
    QTRY_VERIFY_WITH_TIMEOUT(aliasesFolder->data(0, kLoadedRole).toBool() && aliasesFolder->childCount() == 2, 5000);

    pane->editor->setPlainText(QStringLiteral(
        R"({"operation":"deleteIndex","index":"logs-2026","uuid":"uuid-logs-2026","confirm":"logs-2026"})"));
    pane->run->click();
    QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 2, 5000);

    QTRY_VERIFY_WITH_TIMEOUT(indexesFolder->childCount() == 1 &&
                                 indexesFolder->data(0, kNavigationCountRole).toString() == QStringLiteral("1") &&
                                 aliasesFolder->childCount() == 1 &&
                                 aliasesFolder->data(0, kNavigationCountRole).toString() == QStringLiteral("1"),
                             5000);
}

void UiTest::elasticsearchWorkbenchEndToEnd() {
    using namespace quesail;
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost, 0));

    QStringList indices{QStringLiteral("orders-2026")};
    QList<QPair<QString, QString>> aliases{{QStringLiteral("orders-current"), QStringLiteral("orders-2026")}};
    QStringList templates{QStringLiteral("logs_tmpl")};
    bool docUpdated = false;
    bool aliasAdded = false;

    connect(&server, &QTcpServer::newConnection, &server, [&] {
        while (server.hasPendingConnections()) {
            QTcpSocket *socket = server.nextPendingConnection();
            connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            auto reqBuf = std::make_shared<QByteArray>();
            connect(socket, &QTcpSocket::readyRead, socket, [socket, reqBuf, &indices, &aliases, &templates, &docUpdated, &aliasAdded] {
                *reqBuf += socket->readAll();
                const int sep = reqBuf->indexOf("\r\n\r\n");
                if (sep < 0) return;
                const QByteArray head = reqBuf->left(sep);
                const QList<QByteArray> headLines = head.split('\n');
                const QByteArray firstLine = headLines.value(0).trimmed();
                int contentLength = 0;
                for (const QByteArray &line : headLines) {
                    if (line.toLower().startsWith("content-length:"))
                        contentLength = line.mid(line.indexOf(':') + 1).trimmed().toInt();
                }
                if (reqBuf->size() < sep + 4 + contentLength) return;
                const QByteArray reqBody = reqBuf->mid(sep + 4, contentLength);

                const auto sendHttp = [socket](int code, const QByteArray &statusText, const QByteArray &jsonBody) {
                    const QByteArray resp =
                        "HTTP/1.1 " + QByteArray::number(code) + " " + statusText + "\r\n"
                        "Content-Type: application/json\r\n"
                        "X-Elastic-Product: Elasticsearch\r\n"
                        "Connection: close\r\n"
                        "Content-Length: " + QByteArray::number(jsonBody.size()) + "\r\n\r\n" +
                        jsonBody;
                    socket->write(resp);
                    socket->disconnectFromHost();
                };

                const QList<QByteArray> parts = firstLine.split(' ');
                const QByteArray method = parts.value(0);
                const QByteArray path = parts.value(1).split('?').value(0);

                if (method == "GET" && path == "/") {
                    sendHttp(200, "OK", R"({"name":"es-ui-node","tagline":"You Know, for Search","version":{"number":"8.11.3"}})");
                    return;
                }
                if (method == "GET" && path == "/_cluster/health") {
                    sendHttp(200, "OK", R"({"cluster_name":"ui-cluster","status":"green","number_of_nodes":2,"active_shards":4,"unassigned_shards":0,"active_shards_percent_as_number":100.0})");
                    return;
                }
                if (method == "GET" && path == "/_cat/nodes") {
                    sendHttp(200, "OK", R"([{"name":"node-a","ip":"127.0.0.1","node.role":"cdfhilmrstw","master":"*","heap.percent":"42","ram.percent":"55","cpu":"7","load_1m":"0.15","disk.used_percent":"30.0","uptime":"2h","version":"8.11.3"}])");
                    return;
                }
                if (method == "GET" && path.startsWith("/_cat/shards")) {
                    sendHttp(200, "OK", R"([{"index":"orders-2026","shard":"0","prirep":"p","state":"STARTED","docs":"2","store":"8kb","ip":"127.0.0.1","node":"node-a"}])");
                    return;
                }
                if (method == "GET" && path == "/_cat/indices") {
                    QJsonArray arr;
                    for (const QString &idx : indices) {
                        arr.append(QJsonObject{
                            {QStringLiteral("index"), idx},
                            {QStringLiteral("uuid"), QStringLiteral("uuid-") + idx},
                            {QStringLiteral("health"), QStringLiteral("green")},
                            {QStringLiteral("status"), QStringLiteral("open")},
                            {QStringLiteral("pri"), QStringLiteral("1")},
                            {QStringLiteral("rep"), QStringLiteral("0")},
                            {QStringLiteral("docs.count"), QStringLiteral("2")},
                            {QStringLiteral("docs.deleted"), QStringLiteral("0")},
                            {QStringLiteral("store.size"), QStringLiteral("8kb")},
                            {QStringLiteral("pri.store.size"), QStringLiteral("8kb")}
                        });
                    }
                    sendHttp(200, "OK", QJsonDocument(arr).toJson(QJsonDocument::Compact));
                    return;
                }
                if (method == "GET" && path == "/_cat/aliases") {
                    QJsonArray arr;
                    for (const auto &pair : aliases) {
                        arr.append(QJsonObject{
                            {QStringLiteral("alias"), pair.first},
                            {QStringLiteral("index"), pair.second}
                        });
                    }
                    sendHttp(200, "OK", QJsonDocument(arr).toJson(QJsonDocument::Compact));
                    return;
                }
                if (method == "GET" && path == "/_index_template") {
                    QJsonArray arr;
                    for (const QString &name : templates) {
                        arr.append(QJsonObject{
                            {QStringLiteral("name"), name},
                            {QStringLiteral("index_template"), QJsonObject{
                                {QStringLiteral("index_patterns"), QJsonArray{QStringLiteral("logs-*")}},
                                {QStringLiteral("priority"), 200}
                            }}
                        });
                    }
                    sendHttp(200, "OK", QJsonDocument(QJsonObject{{QStringLiteral("index_templates"), arr}}).toJson(QJsonDocument::Compact));
                    return;
                }
                if (method == "GET" && path.endsWith("/_mapping")) {
                    const QString idx = QUrl::fromPercentEncoding(path.mid(1, path.size() - 1 - QByteArray("/_mapping").size()));
                    const QJsonObject payload{{idx, QJsonObject{{QStringLiteral("mappings"), QJsonObject{
                        {QStringLiteral("properties"), QJsonObject{
                            {QStringLiteral("title"), QJsonObject{{QStringLiteral("type"), QStringLiteral("text")}}},
                            {QStringLiteral("status"), QJsonObject{{QStringLiteral("type"), QStringLiteral("keyword")}}}
                        }}
                    }}}}};
                    sendHttp(200, "OK", QJsonDocument(payload).toJson(QJsonDocument::Compact));
                    return;
                }
                if (method == "GET" && path.endsWith("/_settings")) {
                    const QString idx = QUrl::fromPercentEncoding(path.mid(1, path.size() - 1 - QByteArray("/_settings").size()));
                    const QJsonObject payload{{idx, QJsonObject{{QStringLiteral("settings"), QJsonObject{{QStringLiteral("index.number_of_shards"), QStringLiteral("1")}}}}}};
                    sendHttp(200, "OK", QJsonDocument(payload).toJson(QJsonDocument::Compact));
                    return;
                }
                if (method == "GET" && path.endsWith("/_stats")) {
                    sendHttp(200, "OK", R"({"_shards":{"total":1,"successful":1},"indices":{"orders-2026":{"total":{"docs":{"count":2}}}}})");
                    return;
                }
                if (method == "POST" && path.endsWith("/_search")) {
                    const QJsonArray hits{
                        QJsonObject{{QStringLiteral("_index"), QStringLiteral("orders-2026")},
                                    {QStringLiteral("_id"), QStringLiteral("doc-1")},
                                    {QStringLiteral("_score"), 1.0},
                                    {QStringLiteral("_source"), QJsonObject{{QStringLiteral("title"), docUpdated ? QStringLiteral("Updated Title") : QStringLiteral("First Order")},
                                                                           {QStringLiteral("status"), QStringLiteral("active")}}}}
                    };
                    const QJsonObject payload{
                        {QStringLiteral("hits"), QJsonObject{{QStringLiteral("hits"), hits}}},
                        {QStringLiteral("aggregations"), QJsonObject{{QStringLiteral("by_status"), QJsonObject{{QStringLiteral("buckets"), QJsonArray{}}}}}}
                    };
                    sendHttp(200, "OK", QJsonDocument(payload).toJson(QJsonDocument::Compact));
                    return;
                }
                if ((method == "PUT" || method == "POST") && path.contains("/_doc/")) {
                    docUpdated = true;
                    sendHttp(200, "OK", R"({"_index":"orders-2026","_id":"doc-1","_version":2,"result":"updated"})");
                    return;
                }
                if (method == "POST" && path == "/_aliases") {
                    aliasAdded = true;
                    const QPair<QString, QString> p{QStringLiteral("orders-blue"), QStringLiteral("orders-2026")};
                    if (!aliases.contains(p)) aliases.append(p);
                    sendHttp(200, "OK", R"({"acknowledged":true})");
                    return;
                }
                if (method == "POST" && path.endsWith("/_refresh")) {
                    Q_UNUSED(reqBody);
                    sendHttp(200, "OK", R"({"_shards":{"total":1,"successful":1}})");
                    return;
                }
                sendHttp(404, "Not Found", R"({"error":{"reason":"unhandled mock route"}})");
            });
        }
    });

    QTemporaryDir directory;
    const auto dataDir = withSqliteFixture(directory.path());
    ProfileStore store(localStorePath(dataDir));
    auto workspace = store.loadWorkspace();
    ConnectionProfile es;
    es.id = QStringLiteral("es-wb-test");
    es.name = QStringLiteral("ES Workbench");
    es.driver = DatabaseKind::Elasticsearch;
    es.host = QStringLiteral("127.0.0.1");
    es.port = server.serverPort();
    es.tls = false;
    es.credentialSource = CredentialSource::Passwordless;
    es.advanced.connectTimeout = 3;
    workspace.connections.append(es);
    store.saveWorkspace(workspace);

    MainWindow window(dataDir);
    window.resize(1220, 800);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));

    auto *tabs = window.findChild<QTabWidget *>(QStringLiteral("queryTabs"));
    auto *tree = window.findChild<QTreeWidget *>(QStringLiteral("connectionTree"));
    QVERIFY(tabs && tree);

    // 1. QueryPane shows Search Workbench button & opens SearchWorkbenchPane.
    window.newQuery({}, es.id, {});
    auto *qPane = qobject_cast<QueryPane *>(tabs->currentWidget());
    QVERIFY(qPane);
    auto *wbBtn = qPane->findChild<QToolButton *>(QStringLiteral("openSearchWorkbench"));
    QVERIFY(wbBtn && wbBtn->isVisibleTo(qPane) && wbBtn->isEnabled());
    wbBtn->click();

    auto *wb = qobject_cast<SearchWorkbenchPane *>(tabs->currentWidget());
    QVERIFY(wb);
    auto *wbTabs = wb->findChild<QTabWidget *>(QStringLiteral("searchWorkbenchTabs"));
    QVERIFY(wbTabs && wbTabs->count() == 6);

    // Wait for cluster overview telemetry to populate
    auto *nodesTable = wb->findChild<QTableWidget *>(QStringLiteral("esNodesTable"));
    auto *shardsTable = wb->findChild<QTableWidget *>(QStringLiteral("esShardsTable"));
    auto *clusterBadge = wb->findChild<QLabel *>(QStringLiteral("esClusterBadge"));
    QVERIFY(nodesTable && shardsTable && clusterBadge);
    QTRY_VERIFY_WITH_TIMEOUT(clusterBadge->text().contains(QStringLiteral("green")) &&
                                 nodesTable->rowCount() == 1 &&
                                 shardsTable->rowCount() == 1,
                             5000);

    // 2. Indices tab: load indices, select row, inspect mapping/settings/stats, trigger Refresh lifecycle
    wbTabs->setCurrentIndex(1);
    auto *indicesTable = wb->findChild<QTableWidget *>(QStringLiteral("esIndicesTable"));
    auto *mappingView = wb->findChild<SqlEditor *>(QStringLiteral("esIndexMappingView"));
    auto *settingsView = wb->findChild<SqlEditor *>(QStringLiteral("esIndexSettingsView"));
    auto *statsView = wb->findChild<SqlEditor *>(QStringLiteral("esIndexStatsView"));
    QVERIFY(indicesTable && mappingView && settingsView && statsView);
    QTRY_COMPARE_WITH_TIMEOUT(indicesTable->rowCount(), 1, 5000);
    indicesTable->selectRow(0);
    QTRY_VERIFY_WITH_TIMEOUT(mappingView->toPlainText().contains(QStringLiteral("status")) &&
                                 settingsView->toPlainText().contains(QStringLiteral("number_of_shards")) &&
                                 statsView->toPlainText().contains(QStringLiteral("orders-2026")),
                             5000);

    // 3. Documents tab: switch via "浏览文档" button, inspect hits + aggs + inline save
    auto *browseDocsBtn = wb->findChild<QToolButton *>(QStringLiteral("esBrowseIndexDocs"));
    QVERIFY(browseDocsBtn && browseDocsBtn->isEnabled());
    browseDocsBtn->click();
    QCOMPARE(wbTabs->currentIndex(), 2);
    auto *docsTable = wb->findChild<QTableWidget *>(QStringLiteral("esDocsTable"));
    auto *docEditor = wb->findChild<SqlEditor *>(QStringLiteral("esDocJsonEditor"));
    auto *aggsBox = wb->findChild<QWidget *>(QStringLiteral("esDocsAggsEditor"));
    auto *saveDocBtn = wb->findChild<QToolButton *>(QStringLiteral("esDocSaveOverwrite"));
    QVERIFY(docsTable && docEditor && aggsBox && saveDocBtn);
    QTRY_VERIFY_WITH_TIMEOUT(docsTable->rowCount() == 1 &&
                                 docEditor->toPlainText().contains(QStringLiteral("First Order")) &&
                                 aggsBox->isVisibleTo(wb),
                             5000);
    docEditor->setPlainText(QStringLiteral(R"({"title":"Updated Title","status":"active"})"));
    saveDocBtn->click();
    QTRY_VERIFY_WITH_TIMEOUT(docUpdated && docEditor->toPlainText().contains(QStringLiteral("Updated Title")), 5000);

    // 4. Aliases & Templates tabs
    wbTabs->setCurrentIndex(3);
    auto *aliasesTable = wb->findChild<QTableWidget *>(QStringLiteral("esAliasesTable"));
    QVERIFY(aliasesTable);
    QTRY_COMPARE_WITH_TIMEOUT(aliasesTable->rowCount(), 1, 5000);

    wbTabs->setCurrentIndex(4);
    auto *templatesTable = wb->findChild<QTableWidget *>(QStringLiteral("esTemplatesTable"));
    auto *templateEditor = wb->findChild<SqlEditor *>(QStringLiteral("esTemplateDetailEditor"));
    QVERIFY(templatesTable && templateEditor);
    QTRY_VERIFY_WITH_TIMEOUT(templatesTable->rowCount() == 1 &&
                                 templateEditor->toPlainText().contains(QStringLiteral("logs-*")),
                             5000);

    // 5. REST Console tab
    wbTabs->setCurrentIndex(5);
    auto *restPath = wb->findChild<QLineEdit *>(QStringLiteral("esRestPath"));
    auto *restSend = wb->findChild<QToolButton *>(QStringLiteral("esRestSend"));
    auto *restBadge = wb->findChild<QLabel *>(QStringLiteral("esRestStatusBadge"));
    auto *restResp = wb->findChild<SqlEditor *>(QStringLiteral("esRestResponseEditor"));
    QVERIFY(restPath && restSend && restBadge && restResp);
    restPath->setText(QStringLiteral("/_cluster/health"));
    restSend->click();
    QTRY_VERIFY_WITH_TIMEOUT(restBadge->text().contains(QStringLiteral("200")) &&
                                 restResp->toPlainText().contains(QStringLiteral("ui-cluster")),
                             5000);

    // 6. Session state round-trip & navigation searchTemplates folder
    const QJsonObject saved = wb->sessionState();
    QCOMPARE(saved.value(QStringLiteral("kind")).toString(), QStringLiteral("searchWorkbench"));
    QCOMPARE(saved.value(QStringLiteral("activeTab")).toInt(), 5);
    wb->restoreView(QJsonObject{{QStringLiteral("kind"), QStringLiteral("searchWorkbench")},
                                {QStringLiteral("activeTab"), 0}});
    QCOMPARE(wbTabs->currentIndex(), 0);

    QTreeWidgetItem *esConnItem = nullptr;
    for (int i = 0; i < tree->topLevelItemCount(); ++i) {
        auto *top = tree->topLevelItem(i);
        if (top->data(0, Qt::UserRole).toString() == es.id) {
            esConnItem = top;
            break;
        }
    }
    QVERIFY(esConnItem);
    esConnItem->setExpanded(true);
    QTreeWidgetItem *infoItem = nullptr;
    QTRY_VERIFY_WITH_TIMEOUT([&] {
        bool hasTemplates = false;
        for (int i = 0; i < esConnItem->childCount(); ++i) {
            auto *child = esConnItem->child(i);
            const auto kind = child->data(0, Qt::UserRole + 2).value<CatalogNode>().kind;
            if (kind == QLatin1String("searchTemplates")) hasTemplates = true;
            if (kind == QLatin1String("httpServiceInfo")) infoItem = child;
        }
        return hasTemplates && infoItem != nullptr;
    }(), 5000);

    // 7. Double-clicking "服务信息" (httpServiceInfo) opens SearchWorkbenchPane on Overview tab
    tabs->setCurrentWidget(qPane);
    wbTabs->setCurrentIndex(4);
    emit tree->itemDoubleClicked(infoItem, 0);
    QTRY_VERIFY_WITH_TIMEOUT(tabs->currentWidget() == wb &&
                                 wbTabs->currentIndex() == 0 &&
                                 clusterBadge->text().contains(QStringLiteral("green")),
                             5000);
    Q_UNUSED(aliasAdded);
}

void UiTest::elasticsearchRestConsoleAndDslCompletion() {
    using namespace quesail;
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost, 0));

    connect(&server, &QTcpServer::newConnection, &server, [&] {
        while (server.hasPendingConnections()) {
            QTcpSocket *socket = server.nextPendingConnection();
            connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            auto reqBuf = std::make_shared<QByteArray>();
            connect(socket, &QTcpSocket::readyRead, socket, [socket, reqBuf] {
                *reqBuf += socket->readAll();
                const int sep = reqBuf->indexOf("\r\n\r\n");
                if (sep < 0) return;
                const QByteArray firstLine = reqBuf->left(sep).split('\n').value(0).trimmed();
                const auto sendHttp = [socket](int code, const QByteArray &statusText, const QByteArray &jsonBody) {
                    const QByteArray resp =
                        "HTTP/1.1 " + QByteArray::number(code) + " " + statusText + "\r\n"
                        "Content-Type: application/json\r\n"
                        "X-Elastic-Product: Elasticsearch\r\n"
                        "Connection: close\r\n"
                        "Content-Length: " + QByteArray::number(jsonBody.size()) + "\r\n\r\n" +
                        jsonBody;
                    socket->write(resp);
                    socket->disconnectFromHost();
                };
                const QByteArray path = firstLine.split(' ').value(1).split('?').value(0);
                if (path == "/")
                    sendHttp(200, "OK", R"({"name":"n1","tagline":"You Know, for Search","version":{"number":"8.11.3"}})");
                else if (path == "/_cluster/health")
                    sendHttp(200, "OK", R"({"cluster_name":"es","status":"green","number_of_nodes":1,"active_shards":1,"unassigned_shards":0})");
                else if (path == "/_cat/nodes")
                    sendHttp(200, "OK", R"([{"name":"n1","ip":"127.0.0.1","node.role":"cdfhilmrstw","master":"*","version":"8.11.3"}])");
                else if (path.startsWith("/_cat/shards"))
                    sendHttp(200, "OK", R"([])");
                else if (path == "/_cat/indices")
                    sendHttp(200, "OK", R"([{"index":"orders-2026","uuid":"uuid-1","health":"green","status":"open","docs.count":"1"}])");
                else if (path == "/_cat/aliases")
                    sendHttp(200, "OK", R"([])");
                else if (path.endsWith("/_mapping"))
                    sendHttp(200, "OK", R"({"orders-2026":{"mappings":{"properties":{"title":{"type":"text"},"status":{"type":"keyword"}}}}})");
                else if (path.endsWith("/_search"))
                    sendHttp(200, "OK", R"({"hits":{"hits":[]}})");
                else
                    sendHttp(404, "Not Found", R"({})");
            });
        }
    });

    QTemporaryDir directory;
    const auto dataDir = withSqliteFixture(directory.path());
    ProfileStore store(localStorePath(dataDir));
    auto workspace = store.loadWorkspace();
    ConnectionProfile es;
    es.id = QStringLiteral("es-comp-test");
    es.name = QStringLiteral("ES Comp");
    es.driver = DatabaseKind::Elasticsearch;
    es.host = QStringLiteral("127.0.0.1");
    es.port = server.serverPort();
    es.tls = false;
    es.credentialSource = CredentialSource::Passwordless;
    es.advanced.connectTimeout = 3;
    workspace.connections.append(es);
    store.saveWorkspace(workspace);

    MainWindow window(dataDir);
    window.resize(1200, 780);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));

    auto *wb = window.openSearchWorkbench(es.id, QStringLiteral("documents"), QStringLiteral("orders-2026"));
    QVERIFY(wb);
    auto *wbTabs = wb->findChild<QTabWidget *>(QStringLiteral("searchWorkbenchTabs"));
    auto *docsField = wb->findChild<QComboBox *>(QStringLiteral("esDocsFieldSelect"));
    auto *restPath = wb->findChild<QLineEdit *>(QStringLiteral("esRestPath"));
    auto *restEditor = wb->findChild<SqlEditor *>(QStringLiteral("esRestRequestEditor"));
    QVERIFY(wbTabs && docsField && restPath && restEditor);

    const auto hasOrderSearchPath = [&] {
        if (!restPath->completer() || !restPath->completer()->model()) return false;
        auto *pathModel = restPath->completer()->model();
        for (int r = 0; r < pathModel->rowCount(); ++r) {
            if (pathModel->index(r, 0).data().toString() == QLatin1String("/orders-2026/_search"))
                return true;
        }
        return false;
    };
    QTRY_VERIFY_WITH_TIMEOUT(docsField->findText(QStringLiteral("title")) >= 0 &&
                                 hasOrderSearchPath(),
                             5000);

    wbTabs->setCurrentIndex(5);
    auto *popup = restEditor->findChild<SqlCompletionPopup *>();
    auto *controller = restEditor->findChild<SqlCompletionController *>();
    QVERIFY(popup && controller);
    controller->setAutoTriggerDelayMs(0);

    const auto collectLabels = [&] {
        QStringList labels;
        const auto *m = popup->model();
        for (int r = 0; r < m->rowCount(); ++r)
            labels << m->index(r, 0).data(Qt::DisplayRole).toString();
        return labels;
    };

    // 1. REST Search body suggests ES DSL keys ("query", "aggs") and NEVER SQL keywords ("SELECT")
    restPath->setText(QStringLiteral("/orders-2026/_search"));
    window.activateWindow();
    restEditor->setFocus();
    QTRY_VERIFY_WITH_TIMEOUT(restEditor->hasFocus(), 5000);
    restEditor->setPlainText(QStringLiteral("{\"q"));
    restEditor->moveCursor(QTextCursor::End);
    restEditor->showCompletion();
    QTRY_VERIFY_WITH_TIMEOUT(popup->isVisible() && collectLabels().contains(QStringLiteral("query")), 5000);
    const QStringList rootLabels = collectLabels();
    QVERIFY(!rootLabels.contains(QStringLiteral("SELECT")));
    QVERIFY(!rootLabels.contains(QStringLiteral("CREATE")));
    QCOMPARE(restEditor->property("sqlCompletionStatus").toString(),
             quesail::trText(QStringLiteral("Elasticsearch JSON/DSL 补全")));

    // 2. Inside {"query": {"m... suggests match / match_all / multi_match
    restEditor->setPlainText(QStringLiteral("{\"query\": {\"m"));
    restEditor->moveCursor(QTextCursor::End);
    restEditor->showCompletion();
    QTRY_VERIFY_WITH_TIMEOUT(popup->isVisible() &&
                                 collectLabels().contains(QStringLiteral("match_all")) &&
                                 collectLabels().contains(QStringLiteral("match")),
                             5000);

    // 3. Inside {"query": {"term": {" suggests live field names ("title", "status")
    restEditor->setPlainText(QStringLiteral("{\"query\": {\"term\": {\""));
    restEditor->moveCursor(QTextCursor::End);
    restEditor->showCompletion();
    QTRY_VERIFY_WITH_TIMEOUT(popup->isVisible() &&
                                 collectLabels().contains(QStringLiteral("title")) &&
                                 collectLabels().contains(QStringLiteral("status")),
                             5000);

    // 4. REST path /_aliases suggests actions; /_analyze suggests analyzer/text
    restPath->setText(QStringLiteral("/_aliases"));
    restEditor->setPlainText(QStringLiteral("{\""));
    restEditor->moveCursor(QTextCursor::End);
    restEditor->showCompletion();
    QTRY_VERIFY_WITH_TIMEOUT(popup->isVisible() && collectLabels().contains(QStringLiteral("actions")), 5000);

    restPath->setText(QStringLiteral("/_analyze"));
    restEditor->setPlainText(QStringLiteral("{\""));
    restEditor->moveCursor(QTextCursor::End);
    restEditor->showCompletion();
    QTRY_VERIFY_WITH_TIMEOUT(popup->isVisible() &&
                                 collectLabels().contains(QStringLiteral("analyzer")) &&
                                 collectLabels().contains(QStringLiteral("text")),
                             5000);

    // 5. JSON diagnostics replace SQLite SQL diagnostics
    restEditor->setPlainText(QStringLiteral("{\"analyzer\":\"standard\",\"text\":\"ok\"}"));
    QTRY_VERIFY_WITH_TIMEOUT(restEditor->diagnostics().isEmpty() &&
                                 restEditor->diagnosticStatus() == quesail::trText(QStringLiteral("JSON 语法已检查")),
                             5000);
    restEditor->setPlainText(QStringLiteral("{\"analyzer\": "));
    QTRY_VERIFY_WITH_TIMEOUT(!restEditor->diagnostics().isEmpty() &&
                                 restEditor->diagnosticStatus() == quesail::trText(QStringLiteral("JSON 语法有错误")),
                             5000);
}

void UiTest::unifiedDataGeneratorAndSearchContextMenus() {
    using namespace quesail;
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost, 0));

    int bulkWrites = 0;
    QByteArray lastBulkBody;
    connect(&server, &QTcpServer::newConnection, &server, [&] {
        while (server.hasPendingConnections()) {
            QTcpSocket *socket = server.nextPendingConnection();
            connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            auto reqBuf = std::make_shared<QByteArray>();
            connect(socket, &QTcpSocket::readyRead, socket, [socket, reqBuf, &bulkWrites, &lastBulkBody] {
                *reqBuf += socket->readAll();
                const int sep = reqBuf->indexOf("\r\n\r\n");
                if (sep < 0) return;
                const QByteArray head = reqBuf->left(sep);
                int contentLength = 0;
                for (const auto &hdr : head.split('\n')) {
                    if (hdr.toLower().startsWith("content-length:"))
                        contentLength = hdr.mid(15).trimmed().toInt();
                }
                if (reqBuf->size() < sep + 4 + contentLength) return;
                const QByteArray body = reqBuf->mid(sep + 4, contentLength);
                const QByteArray firstLine = head.split('\n').value(0).trimmed();
                const QByteArray path = firstLine.split(' ').value(1).split('?').value(0);
                const auto sendHttp = [socket](int code, const QByteArray &statusText, const QByteArray &jsonBody) {
                    const QByteArray resp =
                        "HTTP/1.1 " + QByteArray::number(code) + " " + statusText + "\r\n"
                        "Content-Type: application/json\r\n"
                        "X-Elastic-Product: Elasticsearch\r\n"
                        "Connection: close\r\n"
                        "Content-Length: " + QByteArray::number(jsonBody.size()) + "\r\n\r\n" +
                        jsonBody;
                    socket->write(resp);
                    socket->disconnectFromHost();
                };
                if (path == "/")
                    sendHttp(200, "OK", R"({"name":"n1","tagline":"You Know, for Search","version":{"number":"8.11.3"}})");
                else if (path == "/_cluster/health")
                    sendHttp(200, "OK", R"({"cluster_name":"es","status":"green","number_of_nodes":1,"active_shards":1,"unassigned_shards":0})");
                else if (path == "/_cat/nodes")
                    sendHttp(200, "OK", R"([{"name":"n1","ip":"127.0.0.1","node.role":"cdfhilmrstw","master":"*","version":"8.11.3"}])");
                else if (path.startsWith("/_cat/shards"))
                    sendHttp(200, "OK", R"([])");
                else if (path == "/_cat/indices")
                    sendHttp(200, "OK", R"([{"index":"orders-gen","uuid":"uuid-gen-1","health":"green","status":"open","pri":"1","rep":"0","docs.count":"1","docs.deleted":"0","store.size":"4kb","pri.store.size":"4kb"}])");
                else if (path == "/_cat/aliases")
                    sendHttp(200, "OK", R"([])");
                else if (path.endsWith("/_mapping"))
                    sendHttp(200, "OK", R"({"orders-gen":{"mappings":{"properties":{"title":{"type":"text"},"amount":{"type":"double"},"status":{"type":"keyword"}}}}})");
                else if (path.endsWith("/_settings"))
                    sendHttp(200, "OK", R"({"orders-gen":{"settings":{"index":{"number_of_shards":"1"}}}})");
                else if (path.endsWith("/_stats"))
                    sendHttp(200, "OK", R"({"indices":{"orders-gen":{"total":{"docs":{"count":1}}}}})");
                else if (path.endsWith("/_search"))
                    sendHttp(200, "OK", R"({"hits":{"total":{"value":1},"hits":[{"_index":"orders-gen","_id":"doc-1","_score":1.0,"_source":{"title":"hello","amount":42.5,"status":"paid"}}]}})");
                else if (path.endsWith("/_bulk")) {
                    ++bulkWrites;
                    lastBulkBody = body;
                    const int ops = qMax(1, int(body.split('\n').size() - 1) / 2);
                    QByteArray items = "[";
                    for (int i = 0; i < ops; ++i) {
                        if (i > 0) items += ",";
                        items += R"({"index":{"_index":"orders-gen","_id":"g)" + QByteArray::number(i) + R"(","status":201}})";
                    }
                    items += "]";
                    sendHttp(200, "OK", R"({"took":4,"errors":false,"items":)" + items + "}");
                } else
                    sendHttp(404, "Not Found", R"({})");
            });
        }
    });

    QTemporaryDir directory;
    const auto dataDir = withSqliteFixture(directory.path());
    ProfileStore store(localStorePath(dataDir));
    auto workspace = store.loadWorkspace();
    const QString sqliteId = workspace.connections.first().id;
    {
        auto db = connectDatabase(workspace.connections.first());
        db->execute(QStringLiteral("CREATE TABLE gen_items(id INTEGER PRIMARY KEY, label TEXT)"), {}, cancellation());
    }

    ConnectionProfile es;
    es.id = QStringLiteral("es-gen-test");
    es.name = QStringLiteral("ES Gen");
    es.driver = DatabaseKind::Elasticsearch;
    es.host = QStringLiteral("127.0.0.1");
    es.port = server.serverPort();
    es.tls = false;
    es.credentialSource = CredentialSource::Passwordless;
    es.advanced.connectTimeout = 3;
    workspace.connections.append(es);

    ConnectionProfile mongo;
    mongo.id = QStringLiteral("mongo-gen-test");
    mongo.name = QStringLiteral("Mongo Gen");
    mongo.driver = DatabaseKind::MongoDb;
    mongo.host = QStringLiteral("127.0.0.1");
    mongo.port = 27017;
    mongo.database = QStringLiteral("app");
    mongo.credentialSource = CredentialSource::Passwordless;
    mongo.advanced.connectTimeout = 1;
    workspace.connections.append(mongo);
    store.saveWorkspace(workspace);

    MainWindow window(dataDir);
    window.resize(1260, 820);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));

    // 1. Click global toolbar "数据生成" with NO object selected in tree -> opens DataGeneratorPane
    auto *genToolbarBtn = window.findChild<QToolButton *>(QStringLiteral("openDataGenerator"));
    QVERIFY(genToolbarBtn);
    genToolbarBtn->click();

    auto *tabs = window.findChild<QTabWidget *>(QStringLiteral("queryTabs"));
    auto *pane = window.findChild<DataGeneratorPane *>(QStringLiteral("dataGeneratorPane"));
    QVERIFY(tabs && pane && tabs->currentWidget() == pane);

    auto *connSelect = pane->findChild<QComboBox *>(QStringLiteral("dgConnectionSelect"));
    auto *configStack = pane->findChild<QStackedWidget *>(QStringLiteral("dgConfigStack"));
    auto *objectSelect = pane->findChild<QComboBox *>(QStringLiteral("dgObjectSelect"));
    auto *previewEditor = pane->findChild<SqlEditor *>(QStringLiteral("dgPreviewEditor"));
    auto *previewBtn = pane->findChild<QToolButton *>(QStringLiteral("dgPreviewBtn"));
    auto *runBtn = pane->findChild<QToolButton *>(QStringLiteral("dgRunBtn"));
    QVERIFY(connSelect && configStack && objectSelect && previewEditor && previewBtn && runBtn);

    // Relational config + preview works even before selecting a table
    connSelect->setCurrentIndex(connSelect->findData(sqliteId));
    QCOMPARE(configStack->currentIndex(), 0);
    previewBtn->click();
    QTRY_VERIFY_WITH_TIMEOUT(previewEditor->toPlainText().contains(QStringLiteral("INSERT INTO")), 3000);

    // Switching to Elasticsearch & MongoDB adapts configuration stack & output format
    connSelect->setCurrentIndex(connSelect->findData(es.id));
    QCOMPARE(configStack->currentIndex(), 1);
    QTRY_VERIFY_WITH_TIMEOUT(previewEditor->toPlainText().contains(QStringLiteral("\"_index\"")), 3000);

    connSelect->setCurrentIndex(connSelect->findData(mongo.id));
    QCOMPARE(configStack->currentIndex(), 2);
    QTRY_VERIFY_WITH_TIMEOUT(previewEditor->toPlainText().contains(QStringLiteral("\"insert\"")), 3000);

    // Selecting a target table automatically loads its schema without requiring manual button click
    connSelect->setCurrentIndex(connSelect->findData(sqliteId));
    QTRY_VERIFY_WITH_TIMEOUT(objectSelect->findText(QStringLiteral("gen_items")) >= 0, 5000);
    objectSelect->setCurrentIndex(objectSelect->findText(QStringLiteral("gen_items")));
    auto *fieldsTable = pane->findChild<QTableWidget *>(QStringLiteral("dgFieldsTable"));
    QTRY_VERIFY_WITH_TIMEOUT(fieldsTable && fieldsTable->rowCount() == 2 &&
                                 fieldsTable->item(0, 0)->text() == QStringLiteral("id"),
                             5000);
    for (int r = 0; r < fieldsTable->rowCount(); ++r) {
        for (int c = 0; c < fieldsTable->columnCount(); ++c)
            QVERIFY(fieldsTable->cellWidget(r, c) == nullptr);
    }
    if (auto *ruleItem = fieldsTable->item(1, 2)) {
        ruleItem->setData(Qt::UserRole, QStringLiteral("series"));
        ruleItem->setText(trText(QStringLiteral("文本加序号")));
        QCOMPARE(ruleItem->data(Qt::UserRole).toString(), QStringLiteral("series"));
    }
    pane->findChild<QLineEdit *>(QStringLiteral("dgRelSizeInput"))->setText(QStringLiteral("3"));
    runBtn->click();
    {
        auto db = connectDatabase(workspace.connections.first());
        QTRY_VERIFY_WITH_TIMEOUT(
            db->execute(QStringLiteral("SELECT count(*) FROM gen_items"), {}, cancellation()).rows[0][0].toInt() == 3,
            5000);
    }

    // 2. Open SearchWorkbenchPane -> verify right-click menus on Indices & Documents tables and launch DataGenerator
    auto *wb = window.openSearchWorkbench(es.id, QStringLiteral("indices"));
    QVERIFY(wb);
    auto *wbTabs = wb->findChild<QTabWidget *>(QStringLiteral("searchWorkbenchTabs"));
    auto *indicesTable = wb->findChild<QTableWidget *>(QStringLiteral("esIndicesTable"));
    auto *docsTable = wb->findChild<QTableWidget *>(QStringLiteral("esDocsTable"));
    QVERIFY(wbTabs && indicesTable && docsTable);
    QTRY_VERIFY_WITH_TIMEOUT(indicesTable->rowCount() == 1, 5000);

    QStringList indexMenuActions;
    bool triggeredIndexGen = false;
    QTimer::singleShot(30, wb, [&] {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        if (!menu || menu->objectName() != QLatin1String("esIndicesContextMenu")) return;
        for (QAction *act : menu->actions()) {
            if (!act->text().isEmpty()) indexMenuActions << act->text();
            if (act->text() == trText(QStringLiteral("数据生成"))) {
                triggeredIndexGen = true;
                act->trigger();
            }
        }
        menu->close();
    });
    const QRect idxRect = indicesTable->visualItemRect(indicesTable->item(0, 1));
    emit indicesTable->customContextMenuRequested(idxRect.center());
    QTRY_VERIFY_WITH_TIMEOUT(triggeredIndexGen && qobject_cast<DataGeneratorPane *>(tabs->currentWidget()) != nullptr && tabs->currentWidget() != pane, 5000);
    auto *esPane = qobject_cast<DataGeneratorPane *>(tabs->currentWidget());
    QVERIFY(esPane && indexMenuActions.contains(trText(QStringLiteral("浏览文档"))) && indexMenuActions.contains(trText(QStringLiteral("删除索引"))));

    // Verify DataGeneratorPane received ES index + inferred mapping fields and executes real Bulk write
    connSelect = esPane->findChild<QComboBox *>(QStringLiteral("dgConnectionSelect")); objectSelect = esPane->findChild<QComboBox *>(QStringLiteral("dgObjectSelect"));
    fieldsTable = esPane->findChild<QTableWidget *>(QStringLiteral("dgFieldsTable")); runBtn = esPane->findChild<QToolButton *>(QStringLiteral("dgRunBtn"));
    QVERIFY(connSelect && objectSelect && fieldsTable && runBtn); QCOMPARE(connSelect->currentData().toString(), es.id);
    QCOMPARE(objectSelect->currentText().trimmed(), QStringLiteral("orders-gen")); QTRY_VERIFY_WITH_TIMEOUT(fieldsTable->rowCount() == 3, 5000);
    for (int r = 0; r < fieldsTable->rowCount(); ++r) for (int c = 0; c < fieldsTable->columnCount(); ++c) QVERIFY(!fieldsTable->cellWidget(r, c));
    esPane->findChild<QLineEdit *>(QStringLiteral("dgEsCount"))->setText(QStringLiteral("4"));
    runBtn->click();
    QTRY_VERIFY_WITH_TIMEOUT(bulkWrites == 1 && !lastBulkBody.isEmpty(), 5000);
    QVERIFY(lastBulkBody.contains("\"orders-gen\""));

    // Verify Documents table right-click context menu on SearchWorkbenchPane
    window.openSearchWorkbench(es.id, QStringLiteral("documents"), QStringLiteral("orders-gen"));
    QTRY_VERIFY_WITH_TIMEOUT(docsTable->rowCount() == 1, 5000);
    QStringList docMenuActions;
    bool sawDocMenu = false;
    QTimer::singleShot(30, wb, [&] {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        if (!menu || menu->objectName() != QLatin1String("esDocsContextMenu")) return;
        sawDocMenu = true;
        for (QAction *act : menu->actions()) {
            if (!act->text().isEmpty()) docMenuActions << act->text();
        }
        menu->close();
    });
    const QRect docRect = docsTable->visualItemRect(docsTable->item(0, 0));
    emit docsTable->customContextMenuRequested(docRect.center());
    QTRY_VERIFY_WITH_TIMEOUT(sawDocMenu, 5000);
    QVERIFY(docMenuActions.contains(trText(QStringLiteral("弹窗编辑"))));
    QVERIFY(docMenuActions.contains(trText(QStringLiteral("数据生成"))));
    QVERIFY(docMenuActions.contains(trText(QStringLiteral("复制文档 JSON"))));
    QVERIFY(docMenuActions.contains(trText(QStringLiteral("删除文档"))));
}

void UiTest::invalidObjectBadgesAndBatchCompileTool() {
    using namespace quesail;

    // 1. Verify badge overlay produces distinct non-null icons on both light and dark themes
    const QIcon baseIcon = quesail::ui::objectIcon(QStringLiteral("procedure"));
    QVERIFY(!baseIcon.isNull());
    for (const QString &themeId : {QStringLiteral("light"), QStringLiteral("dark")}) {
        const auto spec = quesail::themeSpecById(themeId);
        const QIcon normalIcon = quesail::ui::decorateIconWithHealthBadge(baseIcon, CatalogObjectHealth::Normal, spec);
        const QIcon invalidIcon = quesail::ui::decorateIconWithHealthBadge(baseIcon, CatalogObjectHealth::Invalid, spec);
        const QIcon warningIcon = quesail::ui::decorateIconWithHealthBadge(baseIcon, CatalogObjectHealth::Warning, spec);
        QVERIFY(!normalIcon.isNull());
        QVERIFY(!invalidIcon.isNull());
        QVERIFY(!warningIcon.isNull());
        const QImage imgNormal = normalIcon.pixmap(32, 32).toImage();
        const QImage imgInvalid = invalidIcon.pixmap(32, 32).toImage();
        const QImage imgWarning = warningIcon.pixmap(32, 32).toImage();
        QVERIFY(imgNormal != imgInvalid);
        QVERIFY(imgNormal != imgWarning);
        QVERIFY(imgInvalid != imgWarning);
    }

    // 2. Verify BatchCompilePane filters, auto-checked invalid rows, selection buttons, & context menu hooks
    ConnectionProfile oracle;
    oracle.id = QStringLiteral("oracle-compile");
    oracle.name = QStringLiteral("Oracle Dev");
    oracle.driver = DatabaseKind::Oracle;
    oracle.user = QStringLiteral("APP");

    ConnectionProfile dameng;
    dameng.id = QStringLiteral("dameng-compile");
    dameng.name = QStringLiteral("Dameng Dev");
    dameng.driver = DatabaseKind::Dameng;
    dameng.user = QStringLiteral("SYSDBA");

    ConnectionProfile postgres;
    postgres.id = QStringLiteral("pg-compile");
    postgres.name = QStringLiteral("PostgreSQL Dev");
    postgres.driver = DatabaseKind::PostgreSQL;
    postgres.database = QStringLiteral("app_db");
    postgres.user = QStringLiteral("postgres");

    ConnectionProfile oceanbase;
    oceanbase.id = QStringLiteral("ob-compile");
    oceanbase.name = QStringLiteral("OceanBase MySQL");
    oceanbase.driver = DatabaseKind::OceanBase;
    oceanbase.database = QStringLiteral("tenant_db");

    ConnectionProfile firebird;
    firebird.id = QStringLiteral("fb-compile");
    firebird.name = QStringLiteral("Firebird Dev");
    firebird.driver = DatabaseKind::Firebird;

    ConnectionProfile sqlite;
    sqlite.id = QStringLiteral("sqlite-skip");
    sqlite.name = QStringLiteral("SQLite Local");
    sqlite.driver = DatabaseKind::SQLite;

    QVector<ConnectionProfile> profiles{oracle, dameng, postgres, oceanbase, firebird, sqlite};
    QVector<CatalogNode> contextMenuNodes;
    QString contextMenuProfile;

    BatchCompilePane pane(
        &profiles,
        [](const QString &) { return std::nullopt; },
        [&](const QString &pid, const QVector<CatalogNode> &nodes, const QPoint &, const std::function<void()> &) {
            contextMenuProfile = pid;
            contextMenuNodes = nodes;
        },
        {},
        {},
        {},
        [&](const QString &pid) {
            QVector<CatalogNode> ns;
            if (pid == oracle.id) {
                CatalogNode sch;
                sch.kind = QStringLiteral("schema");
                sch.name = sch.schema = QStringLiteral("APP");
                ns.push_back(sch);
            }
            return ns;
        });

    auto *connSelect = pane.findChild<QComboBox *>(QStringLiteral("batchCompileConnection"));
    auto *dbSelect = pane.findChild<QComboBox *>(QStringLiteral("batchCompileDatabase"));
    auto *schemaSelect = pane.findChild<QComboBox *>(QStringLiteral("batchCompileSchema"));
    auto *table = pane.findChild<QTableView *>(QStringLiteral("batchCompileTable"));
    auto *statusFilter = pane.findChild<QComboBox *>(QStringLiteral("batchCompileStatusFilter"));
    auto *typeFilter = pane.findChild<QComboBox *>(QStringLiteral("batchCompileTypeFilter"));
    auto *searchInput = pane.findChild<QLineEdit *>(QStringLiteral("batchCompileSearch"));
    auto *selectVisibleBtn = pane.findChild<QToolButton *>(QStringLiteral("batchCompileSelectVisible"));
    auto *selectInvalidBtn = pane.findChild<QToolButton *>(QStringLiteral("batchCompileSelectInvalid"));
    auto *clearBtn = pane.findChild<QToolButton *>(QStringLiteral("batchCompileClearSelection"));
    auto *compileCheckedBtn = pane.findChild<QPushButton *>(QStringLiteral("batchCompileRunChecked"));
    auto *compileInvalidBtn = pane.findChild<QToolButton *>(QStringLiteral("batchCompileRunInvalid"));
    QVERIFY(connSelect && dbSelect && schemaSelect && table && statusFilter && typeFilter && searchInput &&
            selectVisibleBtn && selectInvalidBtn && clearBtn && compileCheckedBtn && compileInvalidBtn);

    QCOMPARE(connSelect->count(), 5);
    QCOMPARE(connSelect->itemData(0).toString(), oracle.id);
    QCOMPARE(connSelect->itemData(1).toString(), dameng.id);
    QVERIFY(!table->horizontalHeader()->highlightSections());
    QCOMPARE(table->model()->columnCount(), 7);

    // Verify connection-type-driven Database / Schema column & scope visibility
    QVERIFY(dbSelect->isHidden());
    QVERIFY(!schemaSelect->isHidden());
    QVERIFY(table->isColumnHidden(2));
    QVERIFY(!table->isColumnHidden(3));

    connSelect->setCurrentIndex(connSelect->findData(postgres.id));
    QVERIFY(!dbSelect->isHidden());
    QVERIFY(!schemaSelect->isHidden());
    QVERIFY(!table->isColumnHidden(2));
    QVERIFY(!table->isColumnHidden(3));

    connSelect->setCurrentIndex(connSelect->findData(oceanbase.id));
    QVERIFY(!dbSelect->isHidden());
    QVERIFY(schemaSelect->isHidden());
    QVERIFY(!table->isColumnHidden(2));
    QVERIFY(table->isColumnHidden(3));

    connSelect->setCurrentIndex(connSelect->findData(firebird.id));
    QVERIFY(dbSelect->isHidden());
    QVERIFY(schemaSelect->isHidden());
    QVERIFY(table->isColumnHidden(2));
    QVERIFY(table->isColumnHidden(3));

    connSelect->setCurrentIndex(connSelect->findData(oracle.id));
    QVERIFY(table->isColumnHidden(2));
    QVERIFY(!table->isColumnHidden(3));

    auto makeEntry = [](const QString &kind, const QString &name, const QString &status, const QString &detail = {}) {
        CatalogNode n;
        n.kind = kind;
        n.name = n.object = name;
        n.schema = QStringLiteral("APP");
        n.detail = detail.isEmpty() ? formatOracleObjectStatusDetail(kind.toUpper(), status) : detail;
        n.tableProperties[QStringLiteral("objectStatus")] = status;
        return CompilableObjectEntry{n, status, kind.toUpper()};
    };

    const QVector<CompilableObjectEntry> entries{
        makeEntry(QStringLiteral("view"), QStringLiteral("V_ACTIVE"), QStringLiteral("VALID")),
        makeEntry(QStringLiteral("procedure"), QStringLiteral("P_BROKEN"), QStringLiteral("INVALID")),
        makeEntry(QStringLiteral("package"), QStringLiteral("PKG_BILL"), QStringLiteral("BODY_INVALID"), QStringLiteral("INVALID BODY")),
        makeEntry(QStringLiteral("trigger"), QStringLiteral("TRG_AUDIT"), QStringLiteral("INVALID")),
    };
    pane.setLoadedObjects(oracle.id, entries);

    QCOMPARE(table->model()->rowCount(), 4);
    QVERIFY(!table->model()->data(table->model()->index(0, 0), Qt::DecorationRole).value<QIcon>().isNull());
    QCOMPARE(table->model()->data(table->model()->index(0, 0), Qt::CheckStateRole).toInt(), int(Qt::Unchecked));
    QCOMPARE(table->model()->data(table->model()->index(1, 0), Qt::CheckStateRole).toInt(), int(Qt::Checked));
    QCOMPARE(table->model()->data(table->model()->index(2, 0), Qt::CheckStateRole).toInt(), int(Qt::Checked));
    QCOMPARE(table->model()->data(table->model()->index(3, 0), Qt::CheckStateRole).toInt(), int(Qt::Checked));
    QVERIFY(compileCheckedBtn->isEnabled());
    QVERIFY(compileInvalidBtn->isEnabled());

    // Filter to Invalid or Warning -> 3 rows
    statusFilter->setCurrentIndex(statusFilter->findData(int(BatchCompilePane::StatusFilter::InvalidOrWarning)));
    QCOMPARE(table->model()->rowCount(), 3);

    // Filter by type "procedure" -> 1 row
    typeFilter->setCurrentIndex(typeFilter->findData(QStringLiteral("procedure")));
    QCOMPARE(table->model()->rowCount(), 1);
    QCOMPARE(table->model()->data(table->model()->index(0, 0), Qt::DisplayRole).toString(), QStringLiteral("P_BROKEN"));

    // Reset filters and test search
    statusFilter->setCurrentIndex(0);
    typeFilter->setCurrentIndex(0);
    QCOMPARE(table->model()->rowCount(), 4);
    searchInput->setText(QStringLiteral("trg"));
    QCOMPARE(table->model()->rowCount(), 1);
    searchInput->clear();
    QCOMPARE(table->model()->rowCount(), 4);

    // Selection buttons
    clearBtn->click();
    QVERIFY(!compileCheckedBtn->isEnabled());
    selectInvalidBtn->click();
    QVERIFY(compileCheckedBtn->isEnabled());
    QCOMPARE(table->model()->data(table->model()->index(0, 0), Qt::CheckStateRole).toInt(), int(Qt::Unchecked));
    selectVisibleBtn->click();
    QCOMPARE(table->model()->data(table->model()->index(0, 0), Qt::CheckStateRole).toInt(), int(Qt::Checked));

    // Context menu single & multi selection
    table->selectionModel()->select(table->model()->index(1, 0),
                                   QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
    emit table->customContextMenuRequested(QPoint(10, 10));
    QCOMPARE(contextMenuProfile, oracle.id);
    QCOMPARE(contextMenuNodes.size(), 1);
    QCOMPARE(contextMenuNodes.front().name, QStringLiteral("P_BROKEN"));

    table->selectionModel()->select(table->model()->index(3, 0),
                                   QItemSelectionModel::Select | QItemSelectionModel::Rows);
    emit table->customContextMenuRequested(QPoint(10, 10));
    QCOMPARE(contextMenuNodes.size(), 2);

    // 3. Verify MainWindow menuBatchCompile opens BatchCompilePane tab
    QTemporaryDir directory;
    const auto dataDir = withSqliteFixture(directory.path());
    MainWindow window(dataDir);
    auto *menuAct = window.findChild<QAction *>(QStringLiteral("menuBatchCompile"));
    QVERIFY(menuAct != nullptr);
    menuAct->trigger();
    QTRY_VERIFY_WITH_TIMEOUT(window.findChild<BatchCompilePane *>() != nullptr, 3000);
}

void UiTest::unifiedJsonCodeViewFeatures() {
    using namespace quesail::ui;

    const auto previousTheme = quesail::activeThemeSpec().id;
    auto restoreTheme = qScopeGuard([&] {
        quesail::setCurrentThemeId(previousTheme);
    });

    // 1. JSON detection & string-aware fold range calculation
    QJsonDocument parsed;
    QVERIFY(looksLikeJsonText(QStringLiteral(R"({"name":"quesail","items":[1,2]})"), &parsed));
    QVERIFY(parsed.isObject());
    QVERIFY(!looksLikeJsonText(QStringLiteral("plain text")));
    QVERIFY(!looksLikeJsonText(QStringLiteral("42")));

    const QString nestedJson = QStringLiteral(
        "{\n"
        "  \"service\": {\n"
        "    \"name\": \"quesail\",\n"
        "    \"braceLiteral\": \"} should { not fold }\",\n"
        "    \"tags\": [\n"
        "      \"alpha\",\n"
        "      \"beta\"\n"
        "    ]\n"
        "  },\n"
        "  \"enabled\": true\n"
        "}");
    const QMap<int, int> folds = computeJsonFoldRanges(nestedJson);
    QCOMPARE(folds.value(0, -1), 10);
    QCOMPARE(folds.value(1, -1), 8);
    QCOMPARE(folds.value(4, -1), 7);
    QVERIFY(!folds.contains(3));

    // 2. JsonCodeEdit: highlighting, bracket/brace folding, formatting, minifying & theme refresh
    JsonCodeEdit edit;
    edit.resize(640, 400);
    edit.show();
    edit.setPlainText(nestedJson);
    QTRY_VERIFY_WITH_TIMEOUT(edit.foldableBlockCount() == 3, 2000);

    // Check syntax formats applied to nested blocks
    const QTextBlock serviceBlock = edit.document()->findBlockByNumber(1);
    QVERIFY(serviceBlock.isValid());
    QVERIFY(!serviceBlock.layout()->formats().isEmpty());

    edit.foldAll();
    QVERIFY(edit.collapsedBlockCount() > 0);
    QVERIFY(!edit.document()->findBlockByNumber(1).isVisible());
    QVERIFY(!edit.document()->findBlockByNumber(5).isVisible());

    edit.unfoldAll();
    QCOMPARE(edit.collapsedBlockCount(), 0);
    QVERIFY(edit.document()->findBlockByNumber(1).isVisible());
    QVERIFY(edit.document()->findBlockByNumber(5).isVisible());

    QVERIFY(edit.toggleFoldAtLine(4));
    QCOMPARE(edit.collapsedBlockCount(), 1);
    QVERIFY(!edit.document()->findBlockByNumber(5).isVisible());
    QVERIFY(!edit.document()->findBlockByNumber(6).isVisible());
    QVERIFY(edit.document()->findBlockByNumber(4).isVisible());
    QVERIFY(edit.document()->findBlockByNumber(8).isVisible());

    // Read-only format & minify should still format/compact for inspection
    edit.setReadOnly(true);
    QString err;
    QVERIFY(edit.minifyJson(&err));
    QVERIFY(err.isEmpty());
    QVERIFY(!edit.toPlainText().contains(QLatin1Char('\n')));
    QCOMPARE(edit.foldableBlockCount(), 0);

    QVERIFY(edit.formatJson(&err));
    QVERIFY(err.isEmpty());
    QVERIFY(edit.toPlainText().contains(QLatin1Char('\n')));
    QTRY_VERIFY_WITH_TIMEOUT(edit.foldableBlockCount() == 3, 2000);

    // Theme switching updates editor palette without crashing or stale colors
    for (const auto &themeId : {QStringLiteral("dark"), QStringLiteral("light"),
                                QStringLiteral("light-yellow"), QStringLiteral("light-green")}) {
        quesail::setCurrentThemeId(themeId);
        edit.refreshTheme();
        const auto spec = quesail::activeThemeSpec();
        QCOMPARE(edit.palette().color(QPalette::Base), QColor(spec.editor.background));
        QCOMPARE(edit.palette().color(QPalette::Text), QColor(spec.editor.foreground));
    }

    // Invalid JSON returns structured parse error without mutating text
    edit.setReadOnly(false);
    edit.setPlainText(QStringLiteral("{bad json"));
    err.clear();
    QVERIFY(!edit.formatJson(&err));
    QVERIFY(!err.isEmpty());
    QCOMPARE(edit.toPlainText(), QStringLiteral("{bad json"));

    // 3. JsonViewerWidget toolbar + find bar
    JsonViewerWidget viewer;
    viewer.setEditorObjectName(QStringLiteral("testJsonViewerEdit"));
    viewer.setReadOnly(true);
    viewer.setPlainText(nestedJson);
    viewer.resize(700, 420);
    viewer.show();
    auto *viewerEditor = viewer.findChild<JsonCodeEdit *>(QStringLiteral("testJsonViewerEdit"));
    auto *minifyBtn = viewer.findChild<QToolButton *>(QStringLiteral("jsonViewerMinify"));
    auto *formatBtn = viewer.findChild<QToolButton *>(QStringLiteral("jsonViewerFormat"));
    auto *foldAllBtn = viewer.findChild<QToolButton *>(QStringLiteral("jsonViewerFoldAll"));
    auto *unfoldAllBtn = viewer.findChild<QToolButton *>(QStringLiteral("jsonViewerUnfoldAll"));
    QVERIFY(viewerEditor && minifyBtn && formatBtn && foldAllBtn && unfoldAllBtn);

    foldAllBtn->click();
    QVERIFY(viewerEditor->collapsedBlockCount() > 0);
    unfoldAllBtn->click();
    QCOMPARE(viewerEditor->collapsedBlockCount(), 0);
    minifyBtn->click();
    QVERIFY(!viewerEditor->toPlainText().contains(QLatin1Char('\n')));
    formatBtn->click();
    QVERIFY(viewerEditor->toPlainText().contains(QLatin1Char('\n')));

    viewer.openFindBar();
    auto *findInput = viewer.findChild<QLineEdit *>();
    QVERIFY(findInput && findInput->isVisible());
    findInput->setText(QStringLiteral("beta"));
    QTest::keyClick(findInput, Qt::Key_Return);
    QCOMPARE(viewerEditor->textCursor().selectedText(), QStringLiteral("beta"));

    // 4. CellInspectorDrawer toggles JSON toolbar & JsonCodeEdit highlighting per cell kind
    CellInspectorDrawer drawer;
    drawer.resize(480, 600);
    drawer.show();
    drawer.inspectRow(
        {QStringLiteral("payload"), QStringLiteral("note")},
        {QStringLiteral(R"({"alpha":1,"nested":{"ok":true}})"), QStringLiteral("hello world")},
        0,
        QStringLiteral("JSON"),
        {});
    auto *drawerTabs = drawer.findChild<QTabWidget *>();
    QVERIFY(drawerTabs);
    drawerTabs->setCurrentIndex(1);
    auto *drawerEdit = drawer.findChild<JsonCodeEdit *>(QStringLiteral("cellInspectorPreviewEdit"));
    auto *drawerToolbar = drawer.findChild<QWidget *>(QStringLiteral("cellInspectorJsonToolbar"));
    auto *drawerFoldBtn = drawer.findChild<QToolButton *>(QStringLiteral("cellInspectorJsonFoldAll"));
    QVERIFY(drawerEdit && drawerToolbar && drawerFoldBtn);
    QVERIFY(drawerEdit->jsonFeaturesEnabled());
    QVERIFY(!drawerToolbar->isHidden());
    drawerFoldBtn->click();
    QVERIFY(drawerEdit->collapsedBlockCount() > 0);

    drawer.inspectRow(
        {QStringLiteral("payload"), QStringLiteral("note")},
        {QStringLiteral(R"({"alpha":1,"nested":{"ok":true}})"), QStringLiteral("hello world")},
        1,
        QStringLiteral("TEXT"),
        {});
    QVERIFY(!drawerEdit->jsonFeaturesEnabled());
    QVERIFY(drawerToolbar->isHidden());
}

void UiTest::elasticsearchChartTabRelayoutsWithoutClipping() {
    using namespace quesail;
    QTemporaryDir directory;
    const auto dataDir = withSqliteFixture(directory.path());
    ProfileStore store(localStorePath(dataDir));
    auto workspace = store.loadWorkspace();

    ConnectionProfile es;
    es.id = QStringLiteral("es-chart-tab-test");
    es.name = QStringLiteral("ES Chart Test");
    es.driver = DatabaseKind::Elasticsearch;
    es.host = QStringLiteral("127.0.0.1");
    es.port = 9200;
    es.credentialSource = CredentialSource::Passwordless;
    workspace.connections.append(es);
    store.saveWorkspace(workspace);

    MainWindow window(dataDir);
    window.resize(1100, 760);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    auto *tabs = window.findChild<QTabWidget *>(QStringLiteral("queryTabs"));
    QVERIFY(tabs);

    window.newQuery({}, es.id, {});
    auto *esPane = qobject_cast<QueryPane *>(tabs->currentWidget());
    QVERIFY(esPane && esPane->resultTabs && esPane->chartView);

    const int chartIdx = esPane->resultTabs->indexOf(esPane->chartView);
    QVERIFY(chartIdx >= 0);
    QVERIFY(!esPane->resultTabs->isTabVisible(chartIdx));

    QueryOutcome outcome;
    outcome.result.columns = {QStringLiteral("status"), QStringLiteral("hits")};
    outcome.result.rows = {{QStringLiteral("200"), QStringLiteral("42")},
                           {QStringLiteral("500"), QStringLiteral("3")}};
    esPane->applyOutcome(outcome, QStringLiteral("2 行"), &es);
    QTest::qWait(20);

    auto *bar = esPane->resultTabs->tabBar();
    QVERIFY(bar);
    QVERIFY(esPane->resultTabs->isTabVisible(chartIdx));
    QVERIFY2(bar->width() >= bar->tabRect(chartIdx).right() - 1,
             qPrintable(QStringLiteral("tabBar width=%1, chart tabRect right=%2")
                            .arg(bar->width())
                            .arg(bar->tabRect(chartIdx).right())));
}

void UiTest::sshTerminalSyntaxHighlightingCompactMarginsAndNoHorizontalScrollbar() {
    using namespace quesail;
    ConnectionProfile sshProfile;
    sshProfile.id = QStringLiteral("ssh-ui-polish-test");
    sshProfile.name = QStringLiteral("SSH UI Polish");
    sshProfile.driver = DatabaseKind::Ssh;
    sshProfile.ssh.host = QStringLiteral("127.0.0.1");
    sshProfile.ssh.port = 22;
    sshProfile.ssh.user = QStringLiteral("root");

    SshPane pane(sshProfile, 1, {}, [] {}, {}, false, nullptr, false, {}, SshViewMode::TerminalOnly);
    pane.resize(960, 560);
    pane.show();
    QVERIFY(QTest::qWaitForWindowExposed(&pane));

    auto *notice = pane.findChild<QLabel *>(QStringLiteral("sshNotice"));
    QVERIFY(notice);
    QVERIFY(!notice->isVisibleTo(&pane));

    auto *terminal = static_cast<SshTerminal *>(pane.findChild<QPlainTextEdit *>(QStringLiteral("sshTerminal")));
    QVERIFY(terminal);
    QCOMPARE(terminal->horizontalScrollBarPolicy(), Qt::ScrollBarAlwaysOff);
    QVERIFY(terminal->document());
    QCOMPARE(terminal->font().pixelSize(), terminal->document()->defaultFont().pixelSize());

    // Compact container margins on SshPane root layout
    auto layouts = pane.findChildren<QVBoxLayout *>();
    QVERIFY(!layouts.isEmpty());
    bool foundCompactRootMargin = false;
    for (auto *lay : layouts) {
        if (lay->contentsMargins().left() > 0 && lay->contentsMargins().left() <= 6) {
            foundCompactRootMargin = true;
            break;
        }
    }
    QVERIFY(foundCompactRootMargin);

    // Client-side semantic syntax highlighting on plain uncolored shell lines
    const auto &spec = quesail::activeThemeSpec();
    terminal->output("root@app-server:~# ls -la /etc/caddy\r\n"
                     "ERROR failed to reach 172.18.0.5 at /usr/bin/docker-proxy database_structure.sql\r\n"
                     "\x1b[38;2;12;34;56mSERVER_ANSI_ERROR\x1b[0m\r\n");

    const auto findFormatForToken = [&](const QString &needle) -> QTextCharFormat {
        QTextCursor hit = terminal->document()->find(needle);
        if (hit.isNull())
            return {};
        QTextCursor probe(terminal->document());
        probe.setPosition(hit.selectionStart() + 1);
        return probe.charFormat();
    };

    const QTextCharFormat userFmt = findFormatForToken(QStringLiteral("root@app-server"));
    const QTextCharFormat cmdFmt = findFormatForToken(QStringLiteral("ls"));
    const QTextCharFormat errFmt = findFormatForToken(QStringLiteral("ERROR"));
    const QTextCharFormat ipFmt = findFormatForToken(QStringLiteral("172.18.0.5"));
    const QTextCharFormat pathFmt = findFormatForToken(QStringLiteral("/usr/bin/docker-proxy"));
    const QTextCharFormat extFmt = findFormatForToken(QStringLiteral("database_structure.sql"));
    const QTextCharFormat ansiFmt = findFormatForToken(QStringLiteral("SERVER_ANSI_ERROR"));

    QCOMPARE(userFmt.foreground().color(), QColor(spec.editor.stringLiteral));
    QCOMPARE(cmdFmt.foreground().color(), QColor(spec.editor.keyword));
    QCOMPARE(errFmt.foreground().color(), QColor(spec.colors.danger));
    QCOMPARE(ipFmt.foreground().color(), QColor(spec.editor.number));
    QCOMPARE(pathFmt.foreground().color(), QColor(spec.editor.functionName));
    QCOMPARE(extFmt.foreground().color(), QColor(spec.editor.quotedIdentifier));
    // Server-supplied ANSI color must never be overridden by client syntax highlighting
    QCOMPARE(ansiFmt.foreground().color(), QColor::fromRgb(12, 34, 56));

    // Alternate screen (vim/top) must not run client semantic highlighting
    terminal->output("\x1b[?1049h\x1b[2J\x1b[1;1HERROR plain_alt_screen\r\n");
    const QTextCharFormat altErrFmt = findFormatForToken(QStringLiteral("plain_alt_screen"));
    QVERIFY(altErrFmt.foreground().style() == Qt::NoBrush || altErrFmt.foreground().color() != QColor(spec.colors.danger));
    terminal->output("\x1b[?1049l");
}

void UiTest::workspaceTabsDoubleClickInlineRenameAndPersistence() {
    using namespace quesail::ui;
    WorkspaceTabs tabs;
    tabs.resize(800, 240);
    tabs.show();
    QVERIFY(QTest::qWaitForWindowExposed(&tabs));

    auto *tabA = new QWidget;
    auto *tabB = new QWidget;
    const int idxA = tabs.insertWorkspace(tabA, {}, QStringLiteral("查询 1 *"));
    const int idxB = tabs.insertWorkspace(tabB, {}, QStringLiteral("本机 SSH"));
    QVERIFY(idxA == 0 && idxB == 1);

    QString renamedSignalTitle;
    int renamedSignalIdx = -1;
    QObject::connect(&tabs, &WorkspaceTabs::tabRenamed, &tabs, [&](int idx, const QString &title) {
        renamedSignalIdx = idx;
        renamedSignalTitle = title;
    });

    // Double-clicking tab 0 opens inline editor with trailing dirty " *" stripped
    tabs.beginInlineRename(idxA);
    auto *editor = tabs.tabBar()->findChild<QLineEdit *>(QStringLiteral("workspaceTabRenameEditor"));
    QVERIFY(editor && editor->isVisible());
    QCOMPARE(editor->text(), QStringLiteral("查询 1"));

    editor->setText(QStringLiteral("生产报表"));
    QTest::keyClick(editor, Qt::Key_Return);
    QVERIFY(!tabs.isRenamingTab());
    QCOMPARE(renamedSignalIdx, idxA);
    QCOMPARE(renamedSignalTitle, QStringLiteral("生产报表"));
    QCOMPARE(tabs.customTabTitle(idxA), QStringLiteral("生产报表"));
    QCOMPARE(tabs.tabText(idxA), QStringLiteral("生产报表 *"));

    // Escape cancels rename without changing title
    tabs.beginInlineRename(idxB);
    QVERIFY(editor->isVisible());
    QCOMPARE(editor->text(), QStringLiteral("本机 SSH"));
    editor->setText(QStringLiteral("不应该生效"));
    QTest::keyClick(editor, Qt::Key_Escape);
    QVERIFY(!tabs.isRenamingTab());
    QCOMPARE(tabs.tabText(idxB), QStringLiteral("本机 SSH"));
    QCOMPARE(tabs.customTabTitle(idxB), QString());

    // Pinned tabs do not open inline rename editor
    tabs.setPinned(idxB, true);
    const int pinnedIdxB = tabs.indexOf(tabB);
    QVERIFY(tabs.isPinned(pinnedIdxB));
    tabs.beginInlineRename(pinnedIdxB);
    QVERIFY(!tabs.isRenamingTab());
}

void UiTest::calmToolbarHighlightsAndFullTableTranspose() {
    using namespace quesail;
    quesail::setCurrentThemeId(QStringLiteral("dark"));
    QWidget dummyHost;
    quesail::ui::applyTheme(&dummyHost, quesail::ui::ThemeMode::Dark);
    const QString css = qApp->styleSheet();
    const auto &darkColors = quesail::activeThemeSpec().colors;

    QVERIFY(!css.contains(QStringLiteral("QComboBox[connectionPicker=\"true\"]:enabled")));
    QVERIFY(css.contains(QStringLiteral("QWidget#globalToolbar QToolButton[categorySelected=\"true\"], QWidget#globalToolbar QToolButton[categorySelected=\"true\"]:hover { background:%1; border-color:transparent; color:%2; }")
                             .arg(darkColors.bgSelected, darkColors.textSelected)));
    QVERIFY(css.contains(QStringLiteral("QWidget#queryViewToolbar QToolButton:checked { background:%1; border-color:%2; color:%3; font-weight:600; }")
                             .arg(darkColors.accentSoft, darkColors.accentBorder, darkColors.accentText)));
    QVERIFY(css.contains(QStringLiteral("QWidget#resultHeader QToolButton:checked, QWidget#dataToolbar QToolButton:checked { background:%1; border-color:%2; color:%3; font-weight:600; }")
                             .arg(darkColors.accentSoft, darkColors.accentBorder, darkColors.accentText)));

    // Dedicated Transpose icon should be non-null and distinct from Columns
    const QIcon transposeIcon = quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Transpose, false);
    const QIcon columnsIcon = quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Columns, false);
    QVERIFY(!transposeIcon.pixmap(24, 24).isNull());
    QVERIFY(transposeIcon.pixmap(24, 24).toImage() != columnsIcon.pixmap(24, 24).toImage());
    const QIcon typeGlyph(QStringLiteral(":/navigation-icons/type.png"));
    QVERIFY(!typeGlyph.pixmap(24, 24).isNull() && typeGlyph.pixmap(24, 24).toImage() != QIcon(QStringLiteral(":/navigation-icons/table.png")).pixmap(24, 24).toImage());
    QVERIFY(quesail::ui::objectIcon(QStringLiteral("types")).pixmap(24, 24).toImage() != quesail::ui::objectIcon(QStringLiteral("tables")).pixmap(24, 24).toImage());

    // Full-table row/column transposition inside QueryPane
    QTemporaryDir directory;
    const auto dataDir = withSqliteFixture(directory.path());
    MainWindow window(dataDir);
    window.resize(1100, 760);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));

    auto *tabs = window.findChild<QTabWidget *>(QStringLiteral("queryTabs"));
    QVERIFY(tabs);
    auto *pane = qobject_cast<QueryPane *>(tabs->currentWidget());
    QVERIFY(pane && pane->table);

    QueryOutcome outcome;
    outcome.result.columns = {QStringLiteral("id"), QStringLiteral("name")};
    outcome.result.columnTypes = {QStringLiteral("INT"), QStringLiteral("VARCHAR(64)")};
    outcome.result.rows = {
        {1, QStringLiteral("Alice")},
        {2, QStringLiteral("Bob")},
        {3, QStringLiteral("Carol")},
    };
    pane->applyOutcome(outcome, QStringLiteral("3 行"), nullptr);
    QTest::qWait(20);

    auto *inspectorBtn = pane->findChild<QToolButton *>(QStringLiteral("queryResultInspector"));
    auto *rawGrid = pane->findChild<QTableView *>(QStringLiteral("resultTable"));
    QVERIFY(inspectorBtn && rawGrid && !pane->findChild<QTableView *>(QStringLiteral("transposedResultTable")) && !pane->findChild<quesail::ui::CellInspectorDrawer *>(QStringLiteral("cellInspectorDrawer")));
    QVERIFY(rawGrid->isVisibleTo(pane));
    inspectorBtn->click();
    QTest::qWait(20);
    auto *transposedGrid = pane->findChild<QTableView *>(QStringLiteral("transposedResultTable"));
    auto *drawer = pane->findChild<quesail::ui::CellInspectorDrawer *>(QStringLiteral("cellInspectorDrawer"));
    QVERIFY(transposedGrid && drawer);

    QVERIFY(!rawGrid->isVisibleTo(pane));
    QVERIFY(transposedGrid->isVisibleTo(pane));
    QVERIFY(drawer->isVisibleTo(pane));
    QVERIFY(transposedGrid->model());
    QCOMPARE(transposedGrid->model()->rowCount(), 2);
    QCOMPARE(transposedGrid->model()->columnCount(), 6); // 字段名, 类型, 注释, 行 1..3
    QVERIFY(!transposedGrid->isColumnHidden(1));         // types exist
    QVERIFY(transposedGrid->isColumnHidden(2));          // no comments -> hidden

    QCOMPARE(transposedGrid->model()->index(0, 0).data(Qt::DisplayRole).toString(), QStringLiteral("id"));
    QCOMPARE(transposedGrid->model()->index(1, 0).data(Qt::DisplayRole).toString(), QStringLiteral("name"));
    QCOMPARE(transposedGrid->model()->index(1, 3).data(Qt::DisplayRole).toString(), QStringLiteral("Alice"));
    QCOMPARE(transposedGrid->model()->index(1, 4).data(Qt::DisplayRole).toString(), QStringLiteral("Bob"));
    QCOMPARE(transposedGrid->model()->index(1, 5).data(Qt::DisplayRole).toString(), QStringLiteral("Carol"));

    // Selecting cell in transposedGrid syncs raw grid & drawer to that row/column
    transposedGrid->setCurrentIndex(transposedGrid->model()->index(1, 4));
    QCOMPARE(rawGrid->currentIndex().row(), 1);
    QCOMPARE(rawGrid->currentIndex().column(), 1);

    // Toggle back restores raw grid
    inspectorBtn->click();
    QTest::qWait(20);
    QVERIFY(rawGrid->isVisibleTo(pane));
    QVERIFY(!transposedGrid->isVisibleTo(pane));

    quesail::setCurrentThemeId(QStringLiteral("light"));
}

void UiTest::dataPaneTransposeFrozenColumnsAndInspectorDetails() {
    using namespace quesail;

    // 1. Preference default & round-trip persistence
    QTemporaryDir prefDir;
    QVERIFY(prefDir.isValid());
    ApplicationSettings settings;
    QVERIFY(settings.freezeTransposedFieldColumns);
    settings.freezeTransposedFieldColumns = false;
    saveApplicationSettings(localStorePath(prefDir.path()), settings);
    const ApplicationSettings loaded = loadApplicationSettings(localStorePath(prefDir.path()));
    QVERIFY(!loaded.freezeTransposedFieldColumns);

    // 2. CellInspectorDrawer displays real column types instead of cell preview values
    quesail::ui::CellInspectorDrawer drawer;
    drawer.inspectRow(
        {QStringLiteral("CUSTOMER_ID"), QStringLiteral("FULL_NAME"), QStringLiteral("CREATED_AT")},
        {36, QStringLiteral("陈若宁"), QStringLiteral("2026-12-16 02:44:11")},
        0,
        QStringLiteral("BIGINT"),
        {QStringLiteral("主键"), QStringLiteral("姓名"), QStringLiteral("时间")},
        {QStringLiteral("BIGINT"), QStringLiteral("VARCHAR(64)"), QStringLiteral("TIMESTAMP")});
    auto *drawerTable = drawer.findChild<QTableView *>(QStringLiteral("cellInspectorTransposeTable"));
    QVERIFY(drawerTable && drawerTable->model());
    QCOMPARE(drawerTable->model()->index(0, 2).data(Qt::DisplayRole).toString(), QStringLiteral("BIGINT"));
    QCOMPARE(drawerTable->model()->index(1, 2).data(Qt::DisplayRole).toString(), QStringLiteral("VARCHAR(64)"));
    QCOMPARE(drawerTable->model()->index(2, 2).data(Qt::DisplayRole).toString(), QStringLiteral("TIMESTAMP"));

    // 3. QueryPane: closing detail drawer does NOT revert transpose; frozen field/type columns work
    QTemporaryDir directory;
    const auto dataDir = withSqliteFixture(directory.path());
    MainWindow window(dataDir);
    window.resize(1100, 760);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));

    auto *tabs = window.findChild<QTabWidget *>(QStringLiteral("queryTabs"));
    QVERIFY(tabs);
    auto *qPane = qobject_cast<QueryPane *>(tabs->currentWidget());
    QVERIFY(qPane);

    QueryOutcome outcome;
    outcome.result.columns = {QStringLiteral("id"), QStringLiteral("name")};
    outcome.result.columnTypes = {QStringLiteral("INT"), QStringLiteral("VARCHAR(64)")};
    outcome.result.rows = {{1, QStringLiteral("Alice")}, {2, QStringLiteral("Bob")}};
    qPane->applyOutcome(outcome, QStringLiteral("2 行"), nullptr);
    QTest::qWait(20);

    auto *qInspectorBtn = qPane->findChild<QToolButton *>(QStringLiteral("queryResultInspector"));
    auto *qRawGrid = qPane->findChild<QTableView *>(QStringLiteral("resultTable"));
    QVERIFY(qInspectorBtn && qRawGrid && !qPane->findChild<QTableView *>(QStringLiteral("transposedResultTable")) && !qPane->findChild<quesail::ui::CellInspectorDrawer *>(QStringLiteral("cellInspectorDrawer")));
    qInspectorBtn->click();
    QTest::qWait(20);
    auto *qTransposedGrid = qPane->findChild<QTableView *>(QStringLiteral("transposedResultTable"));
    auto *qDrawer = qPane->findChild<quesail::ui::CellInspectorDrawer *>(QStringLiteral("cellInspectorDrawer"));
    QVERIFY(qTransposedGrid && qDrawer);
    auto *qFrozen = qTransposedGrid->findChild<QTableView *>(QStringLiteral("frozenTransposedColumnsView"));
    QVERIFY(qTransposedGrid->isVisibleTo(qPane));
    QVERIFY(!qRawGrid->isVisibleTo(qPane));
    QVERIFY(qDrawer->isVisibleTo(qPane));
    QVERIFY(qFrozen && qFrozen->isVisibleTo(qTransposedGrid));
    QVERIFY(!qFrozen->isColumnHidden(0));
    QVERIFY(!qFrozen->isColumnHidden(1));
    QVERIFY(qFrozen->isColumnHidden(2));

    // Close drawer: drawer hides, but transposed table & checked button remain
    auto *qCloseBtn = qDrawer->findChild<QToolButton *>(QStringLiteral("cellInspectorClose"));
    QVERIFY(qCloseBtn);
    qCloseBtn->click();
    QTest::qWait(20);
    QVERIFY(!qDrawer->isVisibleTo(qPane));
    QVERIFY(qInspectorBtn->isChecked());
    QVERIFY(qTransposedGrid->isVisibleTo(qPane));
    QVERIFY(!qRawGrid->isVisibleTo(qPane));

    // Preference toggle disables/enables frozen columns live
    qPane->setFreezeTransposedFieldColumns(false);
    QVERIFY(!qFrozen->isVisibleTo(qTransposedGrid));
    qPane->setFreezeTransposedFieldColumns(true);
    QVERIFY(qFrozen->isVisibleTo(qTransposedGrid));

    // Clicking toolbar transpose button restores raw table
    qInspectorBtn->click();
    QTest::qWait(20);
    QVERIFY(qRawGrid->isVisibleTo(qPane));
    QVERIFY(!qTransposedGrid->isVisibleTo(qPane));
    QVERIFY(!qInspectorBtn->isChecked());

    // 4. DataPane: full-table row/column transpose + frozen columns + drawer close behavior
    auto *service = window.findChild<QueryService *>();
    QVERIFY(service);
    ProfileStore store(localStorePath(dataDir));
    const auto ws = store.loadWorkspace();
    QVERIFY(!ws.connections.isEmpty());
    const ConnectionProfile profile = ws.connections.first();
    CatalogNode ordersNode;
    ordersNode.kind = QStringLiteral("table");
    ordersNode.object = ordersNode.name = QStringLiteral("orders");

    DataPane dataPane(profile, ordersNode, *service, [profile] { return std::optional{profile}; });
    dataPane.resize(1020, 620);
    dataPane.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dataPane));
    dataPane.requestRefresh();
    QTRY_VERIFY_WITH_TIMEOUT(dataPane.isLoaded(), 5000);

    auto *dInspectorBtn = dataPane.findChild<QToolButton *>(QStringLiteral("dataResultInspector"));
    auto *dRawGrid = dataPane.findChild<QTableView *>(QStringLiteral("dataGrid"));
    QVERIFY(dInspectorBtn && dRawGrid && !dataPane.findChild<QTableView *>(QStringLiteral("dataTransposedGrid")) && !dataPane.findChild<quesail::ui::CellInspectorDrawer *>(QStringLiteral("dataCellInspectorDrawer")));
    QVERIFY(dInspectorBtn->isEnabled());
    dInspectorBtn->click();
    QTest::qWait(20);
    auto *dTransposedGrid = dataPane.findChild<QTableView *>(QStringLiteral("dataTransposedGrid"));
    auto *dDrawer = dataPane.findChild<quesail::ui::CellInspectorDrawer *>(QStringLiteral("dataCellInspectorDrawer"));
    QVERIFY(dTransposedGrid && dDrawer);
    auto *dFrozen = dTransposedGrid->findChild<QTableView *>(QStringLiteral("frozenTransposedColumnsView"));
    QVERIFY(dTransposedGrid->isVisibleTo(&dataPane));
    QVERIFY(!dRawGrid->isVisibleTo(&dataPane));
    QVERIFY(dDrawer->isVisibleTo(&dataPane));
    QVERIFY(dFrozen && dFrozen->isVisibleTo(dTransposedGrid));
    QVERIFY(dTransposedGrid->model() && dTransposedGrid->model()->rowCount() >= 2);
    QVERIFY(dTransposedGrid->model()->columnCount() >= 4);

    // Drawer table in DataPane shows real column types
    auto *dDrawerTable = dDrawer->findChild<QTableView *>(QStringLiteral("cellInspectorTransposeTable"));
    QVERIFY(dDrawerTable && dDrawerTable->model());
    QVERIFY(!dDrawerTable->model()->index(0, 2).data(Qt::DisplayRole).toString().isEmpty());

    // Closing drawer keeps DataPane transposed until dataResultInspector is clicked again
    auto *dCloseBtn = dDrawer->findChild<QToolButton *>(QStringLiteral("cellInspectorClose"));
    QVERIFY(dCloseBtn);
    dCloseBtn->click();
    QTest::qWait(20);
    QVERIFY(!dDrawer->isVisibleTo(&dataPane));
    QVERIFY(dInspectorBtn->isChecked());
    QVERIFY(dTransposedGrid->isVisibleTo(&dataPane));
    QVERIFY(!dRawGrid->isVisibleTo(&dataPane));

    dInspectorBtn->click();
    QTest::qWait(20);
    QVERIFY(dRawGrid->isVisibleTo(&dataPane));
    QVERIFY(!dTransposedGrid->isVisibleTo(&dataPane));
    QVERIFY(!dInspectorBtn->isChecked());
}

void UiTest::explicitColumnQueryEditingPreferenceAndWorkflow() {
    using namespace quesail;

    // 1. Default value, persistence, export/import round-trip
    QTemporaryDir prefDir;
    QVERIFY(prefDir.isValid());
    ApplicationSettings settings;
    QVERIFY(settings.allowExplicitColumnQueryEditing);
    const QByteArray bundle = exportSanitizedSettingsBundle(settings);
    ApplicationSettings imported;
    imported.allowExplicitColumnQueryEditing = false;
    QVERIFY(importSanitizedSettingsBundle(bundle, imported));
    QVERIFY(imported.allowExplicitColumnQueryEditing);

    settings.allowExplicitColumnQueryEditing = false;
    saveApplicationSettings(localStorePath(prefDir.path()), settings);
    QVERIFY(!loadApplicationSettings(localStorePath(prefDir.path())).allowExplicitColumnQueryEditing);

    // 2. Preferences UI switch checks default and toggles value
    QWidget host;
    ApplicationSettingsEditor editor(&host, localStorePath(prefDir.path()), ApplicationSettings{});
    QTimer::singleShot(0, &host, [&] {
        auto *dialog = host.findChild<QDialog *>(QStringLiteral("applicationSettings"));
        QVERIFY(dialog && dialog->isVisible());
        auto *toggle = dialog->findChild<QCheckBox *>(QStringLiteral("settingsAllowExplicitColumnQueryEditing"));
        QVERIFY(toggle);
        QVERIFY(toggle->isChecked());
        toggle->setChecked(false);
        auto *box = dialog->findChild<QDialogButtonBox *>();
        QVERIFY(box);
        QAbstractButton *acceptBtn = nullptr;
        for (auto *btn : box->buttons()) {
            if (box->buttonRole(btn) == QDialogButtonBox::AcceptRole) {
                acceptBtn = btn;
                break;
            }
        }
        QVERIFY(acceptBtn);
        acceptBtn->click();
    });
    QVERIFY(editor.open(sql::compiler::Dialect::SQLite, {}, 0, {}));
    QVERIFY(!editor.settings().allowExplicitColumnQueryEditing);

    // 3. End-to-end MainWindow workflow with SQLite fixture
    QTemporaryDir directory;
    const QString dataDir = withSqliteFixture(directory.path());
    ConnectionProfile dbProfile;
    dbProfile.id = QStringLiteral("sqlite-fixture");
    dbProfile.driver = DatabaseKind::SQLite;
    dbProfile.database = quesail::test::sqliteFixture(directory.path());
    {
        const auto cancel = cancellation();
        auto db = connectDatabase(dbProfile);
        QVERIFY(db);
        QVERIFY(db->execute(
            "CREATE TABLE explicit_customers (customer_id INTEGER PRIMARY KEY, full_name TEXT NOT NULL, email TEXT)",
            {}, cancel).error.isEmpty());
        QVERIFY(db->execute(
            "INSERT INTO explicit_customers (customer_id, full_name, email) VALUES "
            "(1, 'Alice', 'alice@example.com'), (2, 'Bob', 'bob@test.org')",
            {}, cancel).error.isEmpty());
    }

    {
        MainWindow window(dataDir);
        window.resize(1100, 760);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));

        auto *tabs = window.findChild<QTabWidget *>(QStringLiteral("queryTabs"));
        QVERIFY(tabs);
        auto *pane = qobject_cast<QueryPane *>(tabs->currentWidget());
        QVERIFY(pane && pane->editor);

        pane->editor->setPlainText(QStringLiteral("SELECT customer_id, email FROM explicit_customers WHERE email LIKE '%a%';"));
        auto *runBtn = pane->findChild<QToolButton *>(QStringLiteral("runQuery"));
        QVERIFY(runBtn);
        QSignalSpy finished(&window, &MainWindow::queryFinished);
        runBtn->click();
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(pane->editingResultRows(), 5000);

        auto *rowEditor = pane->findChild<CachedQueryRowsEditor *>(QStringLiteral("queryResultEditor"));
        QVERIFY(rowEditor && rowEditor->model());
        QCOMPARE(rowEditor->model()->rowCount(), 1);
        QVERIFY(rowEditor->model()->setData(rowEditor->model()->index(0, 1), QStringLiteral("alice.ui@example.com"), Qt::EditRole));
        auto *commitBtn = rowEditor->findChild<QToolButton *>(QStringLiteral("commitCachedQueryRows"));
        QVERIFY(commitBtn && commitBtn->isEnabled());
        commitBtn->click();
        QTRY_VERIFY_WITH_TIMEOUT(!pane->committingResultEdits() && !pane->hasResultEdits(), 5000);

        const auto cancel = cancellation();
        auto db = connectDatabase(dbProfile);
        const auto check = db->execute("SELECT customer_id, full_name, email FROM explicit_customers ORDER BY customer_id", {}, cancel);
        QCOMPARE(check.rows.size(), 2);
        QCOMPARE(check.rows[0][1].toString(), QStringLiteral("Alice"));
        QCOMPARE(check.rows[0][2].toString(), QStringLiteral("alice.ui@example.com"));
        QVERIFY(window.close());
    }

    // 4. Disabling preference blocks explicit-column editing while keeping SELECT * editable
    ApplicationSettings disabledSettings = loadApplicationSettings(localStorePath(dataDir));
    disabledSettings.allowExplicitColumnQueryEditing = false;
    saveApplicationSettings(localStorePath(dataDir), disabledSettings);

    {
        MainWindow window(dataDir);
        window.resize(1100, 760);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));

        auto *tabs = window.findChild<QTabWidget *>(QStringLiteral("queryTabs"));
        QVERIFY(tabs);
        auto *pane = qobject_cast<QueryPane *>(tabs->currentWidget());
        QVERIFY(pane && pane->editor);
        auto *runBtn = pane->findChild<QToolButton *>(QStringLiteral("runQuery"));
        QVERIFY(runBtn);

        QSignalSpy finished(&window, &MainWindow::queryFinished);
        pane->editor->setPlainText(QStringLiteral("SELECT customer_id, email FROM explicit_customers;"));
        runBtn->click();
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 5000);
        QTest::qWait(50);
        QVERIFY(!pane->editingResultRows());

        pane->editor->setPlainText(QStringLiteral("SELECT * FROM explicit_customers;"));
        runBtn->click();
        QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 2, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(pane->editingResultRows(), 5000);
        QVERIFY(window.close());
    }
}

void UiTest::compactStyledResultHeadersAndAdaptiveColumnWidths() {
    using namespace quesail;

    // 1. maxGridColumnWidth preference default, persistence, export/import, and UI editor control
    QTemporaryDir prefDir;
    QVERIFY(prefDir.isValid());
    ApplicationSettings settings;
    QCOMPARE(settings.maxGridColumnWidth, 360);
    settings.maxGridColumnWidth = 480;
    const QByteArray bundle = exportSanitizedSettingsBundle(settings);
    ApplicationSettings imported;
    QVERIFY(importSanitizedSettingsBundle(bundle, imported));
    QCOMPARE(imported.maxGridColumnWidth, 480);

    saveApplicationSettings(localStorePath(prefDir.path()), settings);
    QCOMPARE(loadApplicationSettings(localStorePath(prefDir.path())).maxGridColumnWidth, 480);

    QWidget host;
    ApplicationSettingsEditor editor(&host, localStorePath(prefDir.path()), ApplicationSettings{});
    QTimer::singleShot(0, &host, [&] {
        auto *dialog = host.findChild<QDialog *>(QStringLiteral("applicationSettings"));
        QVERIFY(dialog && dialog->isVisible());
        auto *spin = dialog->findChild<QSpinBox *>(QStringLiteral("settingsMaxGridColumnWidth"));
        QVERIFY(spin);
        QCOMPARE(spin->value(), 360);
        spin->setValue(240);
        auto *box = dialog->findChild<QDialogButtonBox *>();
        QVERIFY(box);
        QAbstractButton *acceptBtn = nullptr;
        for (auto *btn : box->buttons()) {
            if (box->buttonRole(btn) == QDialogButtonBox::AcceptRole) {
                acceptBtn = btn;
                break;
            }
        }
        QVERIFY(acceptBtn);
        acceptBtn->click();
    });
    QVERIFY(editor.open(sql::compiler::Dialect::SQLite, {}, 0, {}));
    QCOMPARE(editor.settings().maxGridColumnWidth, 240);

    // 2. Compact styled header & bounded adaptive column widths in QueryPane
    QTemporaryDir directory;
    const QString dataDir = withSqliteFixture(directory.path());
    MainWindow window(dataDir);
    window.resize(1100, 760);
    window.show();
    QVERIFY(QTest::qWaitForWindowExposed(&window));

    auto *tabs = window.findChild<QTabWidget *>(QStringLiteral("queryTabs"));
    QVERIFY(tabs);
    auto *qPane = qobject_cast<QueryPane *>(tabs->currentWidget());
    QVERIFY(qPane);
    QCOMPARE(qPane->maxGridColumnWidth(), 360);

    QueryOutcome outcome;
    outcome.result.columns = {QStringLiteral("id"), QStringLiteral("email"), QStringLiteral("payload")};
    outcome.result.columnTypes = {QStringLiteral("INT"), QStringLiteral("VARCHAR"), QStringLiteral("TEXT")};
    const QString longPayload = QStringLiteral("payload_") + QString(200, QLatin1Char('X'));
    outcome.result.rows = {
        {1, QStringLiteral("alice.wonderland@example.com"), longPayload},
        {2, QStringLiteral("bob@example.com"), QStringLiteral("short")},
    };
    qPane->applyOutcome(outcome, QStringLiteral("2 行"), nullptr);
    QTest::qWait(20);

    auto *rawGrid = qPane->findChild<QTableView *>(QStringLiteral("resultTable"));
    QVERIFY(rawGrid && rawGrid->horizontalHeader());
    auto *header = rawGrid->horizontalHeader();
    QCOMPARE(header->objectName(), QStringLiteral("resultHorizontalHeader"));
    QVERIFY2(header->sizeHint().height() <= 40,
             qPrintable(QString("Expected compact multi-line header height <= 40, got %1")
                            .arg(header->sizeHint().height())));

    // Verify rendering in both light and dark themes
    quesail::setCurrentThemeId(QStringLiteral("dark"));
    quesail::ui::applyTheme(&window, quesail::ui::ThemeMode::Dark);
    const QImage darkRender = header->grab().toImage();
    QVERIFY(!darkRender.isNull());
    quesail::setCurrentThemeId(QStringLiteral("light"));
    quesail::ui::applyTheme(&window, quesail::ui::ThemeMode::Light);
    const QImage lightRender = header->grab().toImage();
    QVERIFY(!lightRender.isNull());
    QVERIFY(darkRender != lightRender);

    // Content-adaptive widths bounded by maxGridColumnWidth (360)
    const int idWidth = rawGrid->columnWidth(0);
    const int emailWidth = rawGrid->columnWidth(1);
    const int payloadWidth = rawGrid->columnWidth(2);
    QVERIFY2(idWidth >= 64 && idWidth < 130, qPrintable(QString("idWidth=%1").arg(idWidth)));
    QVERIFY2(emailWidth > idWidth && emailWidth < 360, qPrintable(QString("emailWidth=%1").arg(emailWidth)));
    QCOMPARE(payloadWidth, 360);

    // Updating maxGridColumnWidth re-clamps wide columns live
    qPane->setMaxGridColumnWidth(220);
    QCOMPARE(rawGrid->columnWidth(2), 220);

    // 3. DataPane uses compact ResultHeaderView and bounded adaptive widths
    auto *service = window.findChild<QueryService *>();
    QVERIFY(service);
    ProfileStore store(localStorePath(dataDir));
    const auto ws = store.loadWorkspace();
    QVERIFY(!ws.connections.isEmpty());
    const ConnectionProfile profile = ws.connections.first();
    {
        const auto cancel = cancellation();
        auto db = connectDatabase(profile);
        QVERIFY(db);
        QVERIFY(db->execute(
            "CREATE TABLE adaptive_tbl (id INTEGER PRIMARY KEY, code VARCHAR(16), detail TEXT)",
            {}, cancel).error.isEmpty());
        const QString veryLongDetail = QStringLiteral("detail_") + QString(180, QLatin1Char('Z'));
        QVERIFY(db->execute(
            QStringLiteral("INSERT INTO adaptive_tbl (id, code, detail) VALUES (1, 'A1', '%1')").arg(veryLongDetail),
            {}, cancel).error.isEmpty());
    }

    CatalogNode node;
    node.kind = QStringLiteral("table");
    node.object = node.name = QStringLiteral("adaptive_tbl");
    DataPane dataPane(profile, node, *service, [profile] { return std::optional{profile}; });
    dataPane.setMaxGridColumnWidth(260);
    dataPane.resize(1020, 620);
    dataPane.show();
    QVERIFY(QTest::qWaitForWindowExposed(&dataPane));
    dataPane.requestRefresh();
    QTRY_VERIFY_WITH_TIMEOUT(dataPane.isLoaded(), 5000);

    auto *dataGrid = dataPane.findChild<QTableView *>(QStringLiteral("dataGrid"));
    QVERIFY(dataGrid && dataGrid->horizontalHeader());
    QCOMPARE(dataGrid->horizontalHeader()->objectName(), QStringLiteral("resultHorizontalHeader"));
    QVERIFY(dataGrid->columnWidth(0) < 160);
    QCOMPARE(dataGrid->columnWidth(2), 260);

    dataPane.setMaxGridColumnWidth(200);
    QCOMPARE(dataGrid->columnWidth(2), 200);

    // 4. Short-cell columns with wider multi-line headers (e.g. VARCHAR(100 BYTE), VARCHAR(80 BYTE)) must not elide
    qPane->setMaxGridColumnWidth(360);
    QueryOutcome hdrWideOutcome;
    hdrWideOutcome.result.columns = {
        QStringLiteral("CUSTOMER_ID"), QStringLiteral("FULL_NAME"), QStringLiteral("CITY")};
    hdrWideOutcome.result.columnTypes = {
        QStringLiteral("INT"), QStringLiteral("VARCHAR(100 BYTE)"), QStringLiteral("VARCHAR(80 BYTE)")};
    hdrWideOutcome.result.rows = {
        {1, QStringLiteral("林晓"), QStringLiteral("上海")},
    };
    qPane->applyOutcome(hdrWideOutcome, QStringLiteral("1 行"), nullptr);
    QTest::qWait(20);

    auto assertNoHeaderElision = [](QTableView *grid, int col, const QString &line0, const QString &line1) {
        auto *hdr = grid->horizontalHeader();
        QVERIFY(hdr);
        QFont pf = hdr->font();
        pf.setWeight(QFont::Medium);
        QFont sf = hdr->font();
        sf.setWeight(QFont::Normal);
        if (sf.pixelSize() > 0)
            sf.setPixelSize(qMax(9, sf.pixelSize() - 2));
        else if (sf.pointSizeF() > 0.0)
            sf.setPointSizeF(qMax<qreal>(8.0, sf.pointSizeF() - 2.0));
        else
            sf.setPixelSize(10);
        const bool showSort = hdr->isSortIndicatorShown() && hdr->sortIndicatorSection() == col;
        const int avail = grid->columnWidth(col) - (showSort ? 27 : 14);
        QCOMPARE(QFontMetrics(pf).elidedText(line0, Qt::ElideRight, avail), line0);
        QCOMPARE(QFontMetrics(sf).elidedText(line1, Qt::ElideRight, avail), line1);
    };
    assertNoHeaderElision(rawGrid, 0, QStringLiteral("CUSTOMER_ID"), QStringLiteral("INT"));
    assertNoHeaderElision(rawGrid, 1, QStringLiteral("FULL_NAME"), QStringLiteral("VARCHAR(100 BYTE)"));
    assertNoHeaderElision(rawGrid, 2, QStringLiteral("CITY"), QStringLiteral("VARCHAR(80 BYTE)"));
    QVERIFY(rawGrid->columnWidth(1) > QFontMetrics(rawGrid->font()).horizontalAdvance(QStringLiteral("林晓")) + 30);

    {
        const auto cancel = cancellation();
        auto db = connectDatabase(profile);
        QVERIFY(db);
        QVERIFY(db->execute(
            "CREATE TABLE hdr_wide_tbl (CUSTOMER_ID INT PRIMARY KEY, FULL_NAME VARCHAR(100), CITY VARCHAR(80))",
            {}, cancel).error.isEmpty());
        QVERIFY(db->execute(
            "INSERT INTO hdr_wide_tbl (CUSTOMER_ID, FULL_NAME, CITY) VALUES (1, '林晓', '上海')",
            {}, cancel).error.isEmpty());
    }
    CatalogNode hdrNode;
    hdrNode.kind = QStringLiteral("table");
    hdrNode.object = hdrNode.name = QStringLiteral("hdr_wide_tbl");
    DataPane hdrPane(profile, hdrNode, *service, [profile] { return std::optional{profile}; });
    hdrPane.setMaxGridColumnWidth(360);
    hdrPane.resize(1020, 620);
    hdrPane.show();
    QVERIFY(QTest::qWaitForWindowExposed(&hdrPane));
    hdrPane.requestRefresh();
    QTRY_VERIFY_WITH_TIMEOUT(hdrPane.isLoaded(), 5000);
    auto *hdrGrid = hdrPane.findChild<QTableView *>(QStringLiteral("dataGrid"));
    QVERIFY(hdrGrid);
    assertNoHeaderElision(hdrGrid, 0, QStringLiteral("CUSTOMER_ID"), QStringLiteral("INT"));
    assertNoHeaderElision(hdrGrid, 1, QStringLiteral("FULL_NAME"),
                          hdrGrid->model()->headerData(1, Qt::Horizontal, Qt::DisplayRole).toString().section(QLatin1Char('\n'), 1));
    assertNoHeaderElision(hdrGrid, 2, QStringLiteral("CITY"),
                          hdrGrid->model()->headerData(2, Qt::Horizontal, Qt::DisplayRole).toString().section(QLatin1Char('\n'), 1));
    QVERIFY(hdrGrid->columnWidth(1) > QFontMetrics(hdrGrid->font()).horizontalAdvance(QStringLiteral("林晓")) + 30);

    QVERIFY(hdrPane.close());
    QVERIFY(dataPane.close());
    QVERIFY(window.close());
}
