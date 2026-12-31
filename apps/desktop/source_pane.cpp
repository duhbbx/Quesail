#include "quesail/package_design.hpp"
#include "quesail/i18n.hpp"
#include "quesail/routine_design.hpp"
#include "quesail/sequence_design.hpp"
#include "quesail/trigger_design.hpp"
#include "quesail/trigger_metadata.hpp"
#include "source_pane.hpp"
#include "trigger_header_bar.hpp"
#include "debug_pane.hpp"
#include "ops_script_dialog.hpp"
#include "routine_test_window.hpp"
#include "quesail/routine_test_profiler.hpp"
#include "sql_problems_pane.hpp"
#include "export_paths.hpp"
#include "quesail/object_management.hpp"
#include "quesail/database.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/sql_editor_helpers.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/jdbc_routine_call.hpp"
#include "quesail/risingwave.hpp"
#include "quesail/script_document.hpp"
#include "compile_error_locator.hpp"
#include "components.hpp"
#include "database_job.hpp"
#include "editor.hpp"
#include "editor_live_template_session.hpp"
#include "sql_outline.hpp"
#include "editor_sql_tools.hpp"
#include <QHBoxLayout>
#include <QJsonArray>
#include <QVBoxLayout>
#include <QTableView>
#include <QTabWidget>
#include <QStandardItemModel>
#include <QHeaderView>
#include <QClipboard>
#include <QFileDialog>
#include <QSaveFile>
#include <QApplication>
#include <QLabel>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTimer>
#include <QUuid>
namespace {
QJsonObject nodeJson(const quesail::CatalogNode& n){return {{"kind",n.kind},{"name",n.name},{"object",n.object},{"database",n.database},{"schema",n.schema},{"key",n.key},{"detail",n.detail},{"tableProperties",QJsonObject::fromVariantMap(n.tableProperties)},{"comment",n.comment}};}
quesail::CatalogNode readNode(QJsonObject v){quesail::CatalogNode n;n.kind=v["kind"].toString();n.name=v["name"].toString();n.object=v["object"].toString();n.database=v["database"].toString();n.schema=v["schema"].toString();n.key=v["key"].toString();n.detail=v["detail"].toString();n.tableProperties=v["tableProperties"].toObject().toVariantMap();n.comment=v["comment"].toString();return n;}
quesail::ConnectionProfile effectiveSourceSyntaxProfile(const quesail::ConnectionProfile& profile, const quesail::CatalogNode& node) {
    auto syntaxProfile = profile;
    if (quesail::isGenericJdbc(profile.driver)) {
        const auto dialect = quesail::genericJdbcPostgresObject(node) ? quesail::DatabaseKind::PostgreSQL
                                                                       : quesail::genericJdbcViewDialect(node);
        if (dialect != quesail::DatabaseKind::Unknown) {
            syntaxProfile.driver = dialect;
            syntaxProfile.version = syntaxProfile.detectedVersion = quesail::DatabaseVersion::Auto;
            syntaxProfile.serverVersion = node.tableProperties.value("jdbcViewVersion").toString();
        }
    }
    return syntaxProfile;
}
}
SourcePane::SourcePane(const quesail::ConnectionProfile& p,const quesail::CatalogNode& n,bool existing,QWidget* parent):WorkspacePane(parent),profile(p),node(n),syntaxDriver_(p.driver){
    setObjectName("sourceDesigner");profileId=p.id;database=n.database;requestId=QUuid::createUuid().toString(QUuid::Id128);baseline.node=n;baseline.exists=existing;loaded=!existing;kind=quesail::WorkspaceTabKind::Definition;
    auto* layout=new QVBoxLayout(this);layout->setContentsMargins(0,0,0,0);layout->setSpacing(0);auto* tools=new QWidget;auto* toolbar=toolbar_=new QHBoxLayout(tools);quesail::ui::compactToolbarRow(toolbar,6,6);save=new quesail::ui::Button("保存","saveSource",quesail::ui::QuickActionIcon::Save);reload=new quesail::ui::Button("重新读取","reloadSource",quesail::ui::QuickActionIcon::Refresh);run=new quesail::ui::Button(quesail::isSourceRelation(n.kind)?"查看数据":(quesail::usesSchemaOnlyJdbc(p.driver) || quesail::supportsNativeMySqlRoutineCall(p.driver))?"调用例程":"生成调用 SQL","callSource");stop=new quesail::ui::Button("停止","stopSource",quesail::ui::QuickActionIcon::Stop);copy=new quesail::ui::Button("复制定义","copySource",quesail::ui::QuickActionIcon::Copy);toolbar->addWidget(save);toolbar->addWidget(reload);
    compile=new quesail::ui::Button("编译","compileSource",quesail::ui::QuickActionIcon::Compile);
    if (p.driver==quesail::DatabaseKind::Db2) compile->setText(
        n.kind=="packageBody" ? "重新编译包体" :
        quesail::isPackageObject(n.kind) || quesail::isPackageMember(n) ? "重新验证整个包" : "重新验证");
    toolbar->addWidget(compile);
    compile->setVisible(quesail::supportsObjectCompile(p.driver,n.kind) &&
        !(p.driver == quesail::DatabaseKind::MogDb && quesail::isPackageMember(n)));
    compile->setToolTip(p.driver==quesail::DatabaseKind::SQLServer ? "通过 sp_refreshsqlmodule 刷新并验证对象元数据与依赖绑定" :
        quesail::isInterSystems(p.driver) ? "编译服务器上保存的整个所属类；请先保存本地修改" :
        "编译服务器上的已保存定义；请先保存本地修改");
    properties=new quesail::ui::Button("属性","sourceProperties",quesail::ui::QuickActionIcon::Info);
    toolbar->addWidget(properties);
    connect(compile,&QToolButton::clicked,this,&SourcePane::compileRequested);
    connect(properties,&QToolButton::clicked,this,&SourcePane::propertiesRequested);
    query=new quesail::ui::Button("查询视图","querySource",quesail::ui::QuickActionIcon::NewQuery);
    query->setToolTip("在新查询标签中编辑 SELECT；查询已保存的视图");toolbar->addWidget(query);
    query->setVisible(quesail::isSourceRelation(n.kind));connect(query,&QToolButton::clicked,this,&SourcePane::queryRequested);
    toolbar->addWidget(run);run->setVisible(quesail::isSourceRelation(n.kind) || quesail::isRoutineObject(n.kind));debug=new quesail::ui::Button("调试","debugSource",quesail::ui::QuickActionIcon::Search);toolbar->addWidget(debug);debug->setVisible(quesail::isRoutineObject(n.kind));debug->setToolTip("按数据库能力检查环境并启动交互式或辅助调试");connect(debug,&QToolButton::clicked,this,&SourcePane::debugRequested);
    testProfile_ = new quesail::ui::Button(quesail::trText(QStringLiteral("测试与剖析")), QStringLiteral("testProfileSource"), quesail::ui::QuickActionIcon::Dashboard);
    toolbar->addWidget(testProfile_);
    testProfile_->setVisible(!quesail::isPackageMember(n) && quesail::isRoutineObject(n.kind) && quesail::supportsRoutineTestWindow(p.driver));
    testProfile_->setToolTip(quesail::trText(QStringLiteral("打开集成测试窗口并支持 DBMS_PROFILER / pg_stat_user_functions 剖析")));
    connect(testProfile_, &QToolButton::clicked, this, &SourcePane::openTestAndProfiler);
    opsScript_ = new quesail::ui::Button(quesail::trText(QStringLiteral("运维脚本")), QStringLiteral("opsScriptSource"), quesail::ui::QuickActionIcon::Run);
    toolbar->addWidget(opsScript_);
    opsScript_->setToolTip(quesail::trText(QStringLiteral("在运维脚本执行器中运行当前内容（支持 @/@@、SET DEFINE、SPOOL、\\copy、DELIMITER）")));
    connect(opsScript_, &QToolButton::clicked, this, [this] {
        openOpsScriptDialog(this, profile, editor ? editor->toPlainText() : QString{});
    });toolbar->addWidget(stop);auto* format=format_=new quesail::ui::Button("格式化 SQL","formatSource",quesail::ui::QuickActionIcon::Format);toolbar->addWidget(format);auto* convert=convert_=new quesail::ui::Button("转换 SQL","convertSource",quesail::ui::QuickActionIcon::Compare);toolbar->addWidget(convert);auto *outlineToggle = outlineToggle_ = new quesail::ui::Button("结构导航", "toggleSqlOutline", quesail::ui::QuickActionIcon::Outline);toolbar->addWidget(outlineToggle);connect(convert,&QToolButton::clicked,this,[this]{openSqlTool(EditorSqlTool::Convert);});connect(format,&QToolButton::clicked,this,&SourcePane::formatRequested);if (quesail::isPackageObject(n.kind)) {
        splitButton_ = new quesail::ui::Button("并排编辑", "splitPackageSource");
        connect(splitButton_, &QToolButton::clicked, this, &SourcePane::packageSplitRequested);
        toolbar->addWidget(splitButton_);
    }
    if (n.kind=="materializedView" && quesail::supportsMaterializedViewRevision(p.driver)) {
        materializedViewRevision_=new quesail::ui::Button("另存新版","reviseMaterializedView",quesail::ui::QuickActionIcon::Add);
        toolbar->addWidget(materializedViewRevision_);
        connect(materializedViewRevision_,&QToolButton::clicked,this,&SourcePane::materializedViewRevisionRequested);
    }
    if (p.driver==quesail::DatabaseKind::RisingWave && n.kind=="function") {
        deploymentDefinition_=new quesail::ui::Button("打开部署 SQL","openRisingWaveDeployment",quesail::ui::QuickActionIcon::Open);
        toolbar->addWidget(deploymentDefinition_);
        connect(deploymentDefinition_,&QToolButton::clicked,this,[this] {
            const auto path=QFileDialog::getOpenFileName(this,"打开 RisingWave 部署 SQL",quesail::ui::defaultOpenDirectory(this),"SQL 文件 (*.sql);;所有文件 (*)");
            if (path.isEmpty()) return;
            try {
                const auto document=quesail::readScriptDocument(path,1024*1024);
                const auto definition=quesail::risingWaveDeploymentDefinition(baseline,document.text);
                quesail::ui::Dialog dialog(this);
                dialog.setWindowTitle(quesail::trText(QStringLiteral("部署定义 · %1")).arg(baseline.node.object));
                dialog.resize(850,560);
                auto* layout=new QVBoxLayout(&dialog);
                auto* metadata=new QLabel(quesail::trText(QStringLiteral("目录签名  %1(%2)")).arg(baseline.node.object, baseline.node.detail));
                metadata->setTextFormat(Qt::PlainText);
                metadata->setTextInteractionFlags(Qt::TextSelectableByMouse);
                metadata->setWordWrap(true);
                layout->addWidget(metadata);
                auto* source=new SqlReadOnlyView;
                source->setDatabaseKind(quesail::DatabaseKind::RisingWave);
                source->setSourceSql(definition);
                layout->addWidget(source->withActions(),1);
                auto* buttons=new QDialogButtonBox(QDialogButtonBox::Close);
                connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
                layout->addWidget(buttons);
                dialog.exec();
            } catch (const std::exception& error) {
                message->setText(QString::fromUtf8(error.what()));
            }
        });
    }
    if (n.kind == QLatin1String("trigger") && quesail::supportsTriggerToggle(p.driver)) {
        enableTrigger_=new quesail::ui::Button(QStringLiteral("启用触发器"),QStringLiteral("enableTrigger"));
        disableTrigger_=new quesail::ui::Button(QStringLiteral("禁用触发器"),QStringLiteral("disableTrigger"));
        toolbar->addWidget(enableTrigger_);
        toolbar->addWidget(disableTrigger_);
        connect(enableTrigger_,&QToolButton::clicked,this,[this]{toggleTrigger(true);});
        connect(disableTrigger_,&QToolButton::clicked,this,[this]{toggleTrigger(false);});
    }
    toolbar->addStretch();
    saveLocal = new quesail::ui::Button(QStringLiteral("保存到本地"), QStringLiteral("sourceSaveLocal"),
                                        quesail::ui::QuickActionIcon::Export);
    toolbar->addWidget(saveLocal);
    toolbar->addWidget(copy);layout->addWidget(tools);
    splitToolRow_ = new QWidget;
    splitToolbar_ = new QHBoxLayout(splitToolRow_);
    quesail::ui::compactToolbarRow(splitToolbar_, 6, 6);
    splitToolbar_->addStretch();
    splitToolRow_->hide();
    layout->addWidget(splitToolRow_);
    auto* identity=new QWidget;auto* row=new QHBoxLayout(identity);row->setContentsMargins(12,5,12,8);nameLabel_=new QLabel(quesail::trText(QStringLiteral("%1名称")).arg(quesail::trText(quesail::catalogObjectTypeName(n.kind))));nameLabel_->setObjectName("sourceNameLabel");row->addWidget(nameLabel_);name=new quesail::ui::TextInput;name->setObjectName("sourceName");name->setMaximumWidth(300);name->setText(n.object);name->setReadOnly(existing || n.kind=="packageBody");row->addWidget(name);auto* context=connectionContext_=new QLabel(p.name+(!n.database.isEmpty()?" / "+n.database:QString{})+(!n.schema.isEmpty() && n.schema!=n.database?" / "+n.schema:QString{}));context->setObjectName("muted");row->addWidget(context);row->addStretch();
    if (quesail::isPackageObject(n.kind) || quesail::isRoutineObject(n.kind)) {
        routineOutline_ = new quesail::ui::Select;
        routineOutline_->setObjectName(QStringLiteral("routineOutline"));
        routineOutline_->setMinimumWidth(180);
        routineOutline_->setMaximumWidth(320);
        routineOutline_->setToolTip(QStringLiteral("跳转到子程序定义"));
        row->addWidget(routineOutline_);
        routineOutlineTimer_ = new QTimer(this);
        routineOutlineTimer_->setSingleShot(true);
        routineOutlineTimer_->setInterval(250);
        connect(routineOutlineTimer_, &QTimer::timeout, this, &SourcePane::refreshRoutineOutline);
        connect(routineOutline_, qOverload<int>(&QComboBox::activated),
                this, &SourcePane::jumpToRoutineOutline);
    }
    layout->addWidget(identity);
    if (n.kind == QLatin1String("trigger") &&
        quesail::triggerCapabilities(p.driver, p.serverVersion).structuredHeader) {
        triggerHeaderBar_ = new TriggerHeaderBar(this);
        layout->addWidget(triggerHeaderBar_);
        connect(triggerHeaderBar_, &TriggerHeaderBar::headerChanged, this, [this] {
            if (triggerHeaderBar_->isBodyMode() && editor)
                triggerHeaderBar_->updatePreview(editor->toPlainText());
            setBusy(serviceBusy_);
            emit draftChanged();
        });
        connect(triggerHeaderBar_, &TriggerHeaderBar::editorModeSwitched, this,
                [this](bool bodyMode, const QString &newEditorText) {
                    Q_UNUSED(bodyMode);
                    if (!editor) return;
                    {
                        QSignalBlocker block(editor);
                        editor->setPlainText(newEditorText);
                    }
                    refreshModifiedLineHighlights();
                    setBusy(serviceBusy_);
                    emit draftChanged();
                });
    }
    auto* tabs=sections_=new QTabWidget;tabs->setObjectName("sourceSections");editor=new SqlEditor;editor->setSqlToolsEnabled(true,true);connect(editor,&SqlEditor::conversionRequested,this,[this]{openSqlTool(EditorSqlTool::Convert);});connect(editor,&SqlEditor::optimizationRequested,this,[this]{openSqlTool(EditorSqlTool::Optimize);});
    const auto syntaxProfile = effectiveSourceSyntaxProfile(p, n);
    editor->setDatabaseContext(syntaxProfile, n.database, n.schema);
    syntaxDriver_ = syntaxProfile.driver;
    quesail::ui::SqlLiveTemplateController::install(editor, [this] {
        return quesail::ui::SqlLiveTemplateController::EditorContext{
            syntaxDriver_ != quesail::DatabaseKind::Unknown ? syntaxDriver_ : profile.driver,
            baseline.node.database, baseline.node.schema, profile.user};
    });
    editor->setObjectName("sourceEditor");editorArea_ = new SqlEditorArea(editor, outlineToggle, true);
    tabs->addTab(editorArea_, "定义");
    problemsPane_ = new SqlProblemsPane(tabs);
    const int problemsTabIdx = tabs->addTab(problemsPane_, quesail::trText(QStringLiteral("问题")));
    connect(editor, &SqlEditor::diagnosticsChanged, this, [this, tabs, problemsTabIdx] {
        if (!problemsPane_ || !editor) return;
        const auto &diags = editor->diagnostics();
        problemsPane_->setDiagnostics(diags, editor->document(), editor->isReadOnly());
        if (problemsTabIdx >= 0 && problemsTabIdx < tabs->count()) {
            tabs->setTabText(problemsTabIdx, diags.isEmpty()
                ? quesail::trText(QStringLiteral("问题"))
                : quesail::trText(QStringLiteral("问题 (%1)")).arg(diags.size()));
        }
    });
    connect(problemsPane_, &SqlProblemsPane::navigateRequested, this, [this, tabs](int begin, int end) {
        if (!editor || !editorArea_) return;
        tabs->setCurrentWidget(editorArea_);
        QTextCursor tc(editor->document());
        const int maxPos = qMax(0, editor->document()->characterCount() - 1);
        tc.setPosition(qBound(0, begin, maxPos));
        if (end > begin)
            tc.setPosition(qBound(0, end, maxPos), QTextCursor::KeepAnchor);
        editor->setTextCursor(tc);
        editor->setFocus();
        editor->ensureCursorVisible();
    });
    connect(problemsPane_, &SqlProblemsPane::applyQuickFixRequested, this, [this, tabs](const SqlQuickFix &fix) {
        if (!editor || !editorArea_) return;
        tabs->setCurrentWidget(editorArea_);
        editor->applyQuickFix(fix);
        editor->setFocus();
    });
    connect(problemsPane_, &SqlProblemsPane::fixAllRequested, this, [this, tabs] {
        if (!editor || !editorArea_) return;
        tabs->setCurrentWidget(editorArea_);
        editor->applyAllQuickFixes();
        editor->setFocus();
    });
    connect(outlineToggle, &QToolButton::toggled, tabs, [tabs, area = editorArea_](bool open) {
        if (open) tabs->setCurrentWidget(area);
    });auto* parameterPage=new QWidget(tabs);auto* parameterLayout=new QVBoxLayout(parameterPage);parameterLayout->setContentsMargins(0,0,0,0);auto* table=new QTableView;parameters=new QStandardItemModel(table);parameters->setHorizontalHeaderLabels({"参数","类型 / 模式"});table->setModel(parameters);table->setSelectionBehavior(QAbstractItemView::SelectItems);table->setEditTriggers(QAbstractItemView::NoEditTriggers);table->setAlternatingRowColors(true);table->horizontalHeader()->setStretchLastSection(true);table->horizontalHeader()->setDefaultSectionSize(220);parameterLayout->addWidget(table);auto* help=new QLabel(quesail::isInterSystems(p.driver) && existing ? "参数和成员属性由所属类维护；此页显示当前签名，定义页编辑成员源码体。" : "在完整定义中修改参数，保存后重新读取。例程内部变量可在定义中查看和编辑。");help->setContentsMargins(12,8,12,8);parameterLayout->addWidget(help);if(quesail::isRoutineObject(n.kind))tabs->addTab(parameterPage,"参数");else parameterPage->hide();
    if(!quesail::isPackageMember(n) && quesail::isRoutineObject(n.kind) && (quesail::debugCapabilities(p.driver,p.serverVersion).backend!=quesail::DebugBackend::None || quesail::supportsAssistedRoutineDebug(p.driver))){debugger=new DebugPane(editor,tabs);tabs->addTab(debugger,quesail::debugCapabilities(p.driver,p.serverVersion).backend==quesail::DebugBackend::None?"辅助调试":"调试");editor->setDebugAssistanceEnabled(true);
    connect(debugger,&DebugPane::activated,this,[this]{sections_->setCurrentWidget(debugger);});
    connect(debugger,&DebugPane::changed,this,&SourcePane::draftChanged);
    connect(debugger,&DebugPane::activityChanged,this,[this]{setBusy(serviceBusy_);});
    connect(debugger,&DebugPane::mysqlTestCopyRequested,this,&SourcePane::mysqlTestCopyRequested);
    connect(debugger,&DebugPane::queryRequested,this,&SourcePane::debugQueryRequested);
    connect(debugger,&DebugPane::traceCallRequested,this,&SourcePane::traceCallRequested);
    connect(debugger,&DebugPane::sourceInsertionRequested,this,[this](const QString& sql){if(debugging())return;sections_->setCurrentIndex(0);auto cursor=editor->textCursor();cursor.beginEditBlock();cursor.insertText(sql);cursor.endEditBlock();editor->setTextCursor(cursor);editor->setFocus();});
    }
    layout->addWidget(tabs,1);
    auto *bottomBar = new QWidget(this);
    bottomBar->setObjectName(QStringLiteral("sourceStatusBar"));
    auto *bottomLayout = new QHBoxLayout(bottomBar);
    bottomLayout->setContentsMargins(12, 6, 12, 6);
    bottomLayout->setSpacing(10);
    message = new quesail::ui::SingleLineStatusLabel(existing ? QStringLiteral("点击重新读取以加载完整定义") : QStringLiteral("编辑完整定义后保存"), bottomBar);
    message->setObjectName(QStringLiteral("sourceMessage"));
    message->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    message->setMaximumWidth(560);
    auto *sep = new QLabel(QStringLiteral("|"), bottomBar);
    sep->setObjectName(QStringLiteral("muted"));
    checkStatus_ = new QLabel(quesail::trText(QStringLiteral("等待检查…")), bottomBar);
    checkStatus_->setObjectName(QStringLiteral("sourceSqlCheckStatus"));
    checkStatus_->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    bottomLayout->addWidget(message, 0);
    bottomLayout->addWidget(sep, 0);
    bottomLayout->addWidget(checkStatus_, 0);
    bottomLayout->addStretch(1);
    layout->addWidget(bottomBar);
    bindLiveSqlDiagnosticStatus(editor, checkStatus_);
    if((quesail::isMySqlFamily(p.driver)) && existing && n.kind!="view")message->setText("MySQL 修改例程需要删除后重建；保存时核对原定义和授权，失败会尝试恢复。保存前将展示确认。");
    if(debugger)connect(debugger,&DebugPane::notice,this,[this](const QString& text){message->setText(text);});
    if(quesail::isRoutineObject(n.kind) && !quesail::routineDesignHint(p.driver).isEmpty())message->setText(quesail::routineDesignHint(p.driver));
    if(n.kind=="trigger")message->setText(existing?"触发器随表的数据写入自动执行。编辑保存会短暂删除后重建，并保留原有执行顺序；失败时尝试恢复。":"请将 ON 后的表名改为目标表，选择 BEFORE / AFTER 和 INSERT / UPDATE / DELETE，再编辑触发器逻辑。触发器由表写入自动执行，不能直接调用。");
    if(n.kind=="trigger" && (quesail::supportsCrossDatabaseTriggers(p.driver) ||
        p.driver==quesail::DatabaseKind::GreatSql)) message->setText(quesail::triggerDesignHint(p.driver));
    if(n.kind=="trigger" && p.driver==quesail::DatabaseKind::Teradata)
        message->setText(existing?"保存前核对服务器定义，再用原生 REPLACE TRIGGER 更新。":"在 ON 中指定目标表，并填写触发事件和动作。");
    if(n.kind=="sequence")message->setText(existing?"修改已有序列请使用 ALTER SEQUENCE。默认草稿保留序列参数，不重置起点，也不会读取下一值。":"编辑 CREATE SEQUENCE 后保存；新建完成后可以查看属性和修改参数。");
    if(n.kind=="sequence" && existing && (!quesail::supportsSequenceAlter(p.driver) || !baseline.creationContext.value("alterSupported").toBool(true)))message->setText("此连接提供序列新建、查看和删除操作；已有定义只读。");
    if(quesail::isPackageObject(n.kind))message->setText(n.kind=="packageBody"?"包体需实现包头中声明的子程序。保存包体保留包头。":"先保存包头，再通过包菜单新建 / 打开包体。修改包头后请检查包体；删除包头会同时删除包体。");
    if(p.driver==quesail::DatabaseKind::MariaDB && quesail::isPackageObject(n.kind) && n.kind!="packageBody")message->setText("MariaDB 替换已有包头时会删除包体。保存前会完整读取包体并保留为草稿；保存包头后，请核对并重新保存包体。");
    if(p.driver==quesail::DatabaseKind::GBase8s && quesail::isPackageObject(n.kind))message->setText("GBase 8s 包 DDL 需要以所属用户连接，JDBC URL 需启用 DELIMIDENT=y。替换包头会删除包体，原包体将保留为恢复草稿。");
    if (quesail::isPackageMember(n))
        message->setText(p.driver == quesail::DatabaseKind::MogDb
            ? "当前定义页保存所属包的完整包体。参数页仅显示当前成员。成员增删请同时维护包规范和包体。"
            : "当前定义页编辑所属包的完整包体；保存和编译会作用于整个包体。参数页仅显示当前成员。成员增删请同时维护包规范和包体。");
    if(n.kind=="view")message->setText(existing?"编辑完整视图定义后保存；查看数据和查询使用服务器上已保存的视图。":"填写视图名称并编辑 CREATE VIEW 定义，保存后可查看数据和查询。");
    if(p.http.enabled)message->setText("HTTP 连接可读取定义。保存对象请使用直连或 SSH 连接。");
    if(!existing){try{baseline.sql=quesail::sourceTemplate(p,n);if(triggerHeaderBar_){triggerHeaderBar_->setContext(p,baseline,false);editor->setPlainText(triggerHeaderBar_->isBodyMode()?triggerHeaderBar_->currentBodyText():baseline.sql);}else{editor->setPlainText(baseline.sql);}}catch(const std::exception& error){message->setText(QString::fromUtf8(error.what()));}}
    refreshRoutineOutline();
    if(debugger)debugger->setContext(profile,baseline);
    diffHighlightTimer_ = new QTimer(this);
    diffHighlightTimer_->setSingleShot(true);
    diffHighlightTimer_->setInterval(200);
    connect(diffHighlightTimer_, &QTimer::timeout, this, &SourcePane::refreshModifiedLineHighlights);
    editSyncTimer_ = new QTimer(this);
    editSyncTimer_->setSingleShot(true);
    editSyncTimer_->setInterval(120);
    connect(editSyncTimer_, &QTimer::timeout, this, [this] {
        if (triggerHeaderBar_ && editor) triggerHeaderBar_->updatePreview(editor->toPlainText());
        const bool isDirty = dirty();
        const bool nonEmpty = editor && !editor->document()->isEmpty();
        if (triggerHeaderBar_ || isDirty != lastReportedDirty_ || nonEmpty != lastReportedNonEmpty_) {
            setBusy(serviceBusy_);
            emit draftChanged();
        }
    });
    connect(save,&QToolButton::clicked,this,&SourcePane::saveRequested);connect(reload,&QToolButton::clicked,this,&SourcePane::reloadRequested);connect(stop,&QToolButton::clicked,this,&SourcePane::stopRequested);connect(run,&QToolButton::clicked,this,&SourcePane::callRequested);connect(saveLocal,&QToolButton::clicked,this,[this]{saveSourceToLocalFile();});connect(copy,&QToolButton::clicked,this,[this]{QApplication::clipboard()->setText(exportableSourceSql());});connect(editor,&QPlainTextEdit::textChanged,this,[this]{if(editSyncTimer_)editSyncTimer_->start();if(routineOutlineTimer_)routineOutlineTimer_->start();if(showModifiedLineHighlights_ && diffHighlightTimer_)diffHighlightTimer_->start();});connect(name,&QLineEdit::textChanged,this,[this]{node.object=node.name=name->text().trimmed();if(triggerHeaderBar_)triggerHeaderBar_->setTriggerName(node.object);if(!baseline.exists && !(triggerHeaderBar_ && triggerHeaderBar_->isBodyMode())){try{auto text=quesail::rewriteSourceTarget(editor->toPlainText(),profile,node);QSignalBlocker blocker(editor);editor->setPlainText(text);refreshRoutineOutline();}catch(...){} }setBusy(serviceBusy_);emit draftChanged();});setBusy(false);
}
bool SourcePane::dirty() const {
    if (triggerHeaderBar_ && triggerHeaderBar_->isHeaderDirty())
        return true;
    const auto sql = saveableSourceSql();
    if (baseline.exists)
        return sql != (node.kind=="sequence" ? quesail::sequenceEditSql(baseline) : baseline.sql);
    return baseline.creationContext.value("packageRecovery").toBool() ||
        baseline.creationContext.value("packageCreateOutcomeUncertain").toBool() ||
        name->text().trimmed() != baseline.node.object || sql != baseline.sql;
}
bool SourcePane::sqlToolsAvailable()const{
    return !(quesail::isPackageObject(node.kind) && baseline.creationContext.value("wrapped").toBool()) &&
        !(quesail::isInterSystems(profile.driver) && baseline.creationContext.value("sourceFormat").toString()!="iris-query");
}
QString SourcePane::suggestedLocalSqlFilename(const quesail::CatalogNode &node) {
    QString raw = node.object.trimmed().isEmpty() ? QStringLiteral("object") : node.object.trimmed();
    if (!node.schema.trimmed().isEmpty())
        raw = node.schema.trimmed() + QLatin1Char('_') + raw;
    for (QChar &ch : raw) {
        if (ch == QLatin1Char('/') || ch == QLatin1Char('\\') || ch == QLatin1Char(':') ||
            ch == QLatin1Char('*') || ch == QLatin1Char('?') || ch == QLatin1Char('"') ||
            ch == QLatin1Char('<') || ch == QLatin1Char('>') || ch == QLatin1Char('|') ||
            ch.isSpace()) {
            ch = QLatin1Char('_');
        }
    }
    if (node.kind == QLatin1String("packageBody"))
        raw += QStringLiteral("_body");
    return raw + QStringLiteral(".sql");
}
QString SourcePane::saveableSourceSql() const {
    if (!editor)
        return {};
    return triggerHeaderBar_ && triggerHeaderBar_->isBodyMode()
        ? triggerHeaderBar_->composeFullDdl(editor->toPlainText())
        : editor->toPlainText();
}
QString SourcePane::exportableSourceSql() const {
    return (node.kind == QLatin1String("sequence") && baseline.exists && !dirty())
        ? baseline.sql : saveableSourceSql();
}
bool SourcePane::saveSourceToLocalFile(const QString &path) {
    const QString sqlText = exportableSourceSql();
    if (sqlText.trimmed().isEmpty())
        return false;
    QString target = path;
    if (target.isEmpty()) {
        target = QFileDialog::getSaveFileName(
            this, QStringLiteral("保存对象源码到本地"),
            quesail::ui::defaultSaveFilePath(this, suggestedLocalSqlFilename(desiredNode())),
            QStringLiteral("SQL 文件 (*.sql);;所有文件 (*)"));
    }
    if (target.isEmpty())
        return false;
    QSaveFile file(target);
    if (!file.open(QIODevice::WriteOnly) || file.write(sqlText.toUtf8()) == -1 || !file.commit()) {
        quesail::ui::setStatusLabelText(message, quesail::trText(QStringLiteral("保存失败：%1")).arg(file.errorString()), quesail::ui::StatusTone::Error);
        return false;
    }
    quesail::ui::setStatusLabelText(message, quesail::trText(QStringLiteral("已保存到本地：%1")).arg(target), quesail::ui::StatusTone::Success);
    return true;
}
quesail::CatalogNode SourcePane::desiredNode()const{
    auto n = baseline.exists ? baseline.node : node;
    if (!baseline.exists && !(node.kind=="packageBody" && !packageBodyNameEditable_))
        n.object = n.name = name->text().trimmed();
    if (triggerHeaderBar_) {
        n.comment = triggerHeaderBar_->comment();
        n.tableProperties.insert(QStringLiteral("triggerCommentEdited"), triggerHeaderBar_->isCommentEdited());
        if (triggerHeaderBar_->isActivationModeEdited())
            n.tableProperties.insert(QStringLiteral("triggerActivationMode"), triggerHeaderBar_->activationMode());
    }
    return n;
}
void SourcePane::acceptDefinition(const quesail::SourceDefinition& d){baseline=d;node=d.node;database=d.node.database;if(d.exists)packageBodyNameEditable_=false;const auto syntaxProfile=effectiveSourceSyntaxProfile(profile,d.node);syntaxDriver_=syntaxProfile.driver;if(connectionContext_)connectionContext_->setText(profile.name+(!d.node.database.isEmpty()?" / "+d.node.database:QString{})+(!d.node.schema.isEmpty() && d.node.schema!=d.node.database?" / "+d.node.schema:QString{}));quesail::ui::setStatusLabelTone(message, quesail::ui::StatusTone::Normal);if(!d.creationContext["editorHint"].toString().isEmpty())message->setText(d.creationContext["editorHint"].toString());if(d.creationContext["readOnlyDefinition"].toBool() && !d.creationContext["readOnlyReason"].toString().isEmpty())quesail::ui::setStatusLabelText(message, d.creationContext["readOnlyReason"].toString(), quesail::ui::StatusTone::Muted);parameterMetadataLoaded_=true;if(d.node.kind=="sequence" && !d.creationContext.value("alterSupported").toBool(true))message->setText("此类型的序列仅支持查看定义和删除，不支持修改参数。");if(d.node.kind=="sequence" && d.creationContext["maxValueOnly"].toBool())message->setText("此版本的序列参数修改仅支持 MAXVALUE；默认草稿不会重置序列起点。");{QSignalBlocker block(name);name->setText(d.node.object);name->setReadOnly(d.exists || (d.node.kind=="packageBody" && !packageBodyNameEditable_));}if(triggerHeaderBar_){triggerHeaderBar_->setContext(profile,d,d.exists);QSignalBlocker block(editor);editor->setPlainText(triggerHeaderBar_->isBodyMode()?triggerHeaderBar_->currentBodyText():d.sql);}else{QSignalBlocker block(editor);editor->setPlainText(d.node.kind=="sequence"?quesail::sequenceEditSql(d):d.sql);}editor->setDatabaseContext(syntaxProfile,d.node.database,d.node.schema);if(routineOutlineTimer_)routineOutlineTimer_->stop();if(diffHighlightTimer_)diffHighlightTimer_->stop();if(editSyncTimer_)editSyncTimer_->stop();refreshRoutineOutline();refreshModifiedLineHighlights();parameters->removeRows(0,parameters->rowCount());for(auto n:d.parameters)parameters->appendRow({new QStandardItem(n.name),new QStandardItem(n.detail)});loaded=true;needsReload=false;if(debugger)debugger->setContext(profile,baseline);if(testWindow_)testWindow_->setContext(profile,baseline);setBusy(serviceBusy_);emit draftChanged();quesail::ui::applyPendingSourcePaneJump(this);}

QVector<QPair<int, QColor>> SourcePane::computeModifiedLineHighlights(
    const QString &baselineSql, const QString &currentSql, bool dark) {
    if (baselineSql.isEmpty() || baselineSql == currentSql)
        return {};
    QString normBase = baselineSql;
    normBase.replace(QStringLiteral("\r\n"), QStringLiteral("\n")).replace(QLatin1Char('\r'), QLatin1Char('\n'));
    QString normCur = currentSql;
    normCur.replace(QStringLiteral("\r\n"), QStringLiteral("\n")).replace(QLatin1Char('\r'), QLatin1Char('\n'));
    if (normBase == normCur)
        return {};

    const QStringList baseLines = normBase.split(QLatin1Char('\n'));
    const QStringList curLines = normCur.split(QLatin1Char('\n'));
    if (baseLines.size() > 20000 || curLines.size() > 20000)
        return {};

    int prefix = 0;
    const int minLen = qMin(baseLines.size(), curLines.size());
    while (prefix < minLen && baseLines.at(prefix) == curLines.at(prefix))
        ++prefix;

    int suffix = 0;
    while (suffix < (minLen - prefix) &&
           baseLines.at(baseLines.size() - 1 - suffix) == curLines.at(curLines.size() - 1 - suffix)) {
        ++suffix;
    }

    const int baseMid = baseLines.size() - prefix - suffix;
    const int curEnd = curLines.size() - suffix;
    const QColor modifiedColor = dark ? QColor(180, 120, 20, 65) : QColor(251, 191, 36, 70);
    const QColor addedColor = dark ? QColor(34, 150, 80, 65) : QColor(74, 222, 128, 70);

    QVector<QPair<int, QColor>> marks;
    for (int i = prefix; i < curEnd; ++i) {
        const int offsetInMid = i - prefix;
        const bool isModified = offsetInMid < baseMid;
        marks.push_back({i, isModified ? modifiedColor : addedColor});
    }
    return marks;
}

void SourcePane::setShowModifiedLineHighlights(bool enabled) {
    if (showModifiedLineHighlights_ == enabled)
        return;
    showModifiedLineHighlights_ = enabled;
    if (!enabled && diffHighlightTimer_)
        diffHighlightTimer_->stop();
    refreshModifiedLineHighlights();
}

void SourcePane::refreshModifiedLineHighlights() {
    if (!editor)
        return;
    if (!showModifiedLineHighlights_ || !baseline.exists) {
        editor->setDiffLineHighlights({});
        return;
    }
    const QString base = node.kind == QLatin1String("sequence")
        ? quesail::sequenceEditSql(baseline) : baseline.sql;
    const bool dark = QApplication::instance() &&
        QApplication::palette().color(QPalette::Window).lightness() < 128;
    editor->setDiffLineHighlights(computeModifiedLineHighlights(base, editor->toPlainText(), dark));
}
void SourcePane::recoverPackageDraft(const quesail::SourceDefinition& d,bool keepEditor){
    const auto local=editor->toPlainText();
    auto draft=d;draft.exists=false;draft.creationContext["packageRecovery"]=true;
    acceptDefinition(draft);
    if(keepEditor){QSignalBlocker block(editor);editor->setPlainText(local);}
    message->setText(quesail::trText(QStringLiteral("%1 替换包头可能删除包体。原包体源码和本地修改已保留，请核对新包头后保存此草稿以重新创建包体。创建不会覆盖其他会话已创建的包体。")).arg(quesail::databaseKindName(profile.driver)));
    setBusy(false);emit draftChanged();
}
void SourcePane::markPackageCreationUncertain(){
    if(baseline.exists || !quesail::isPackageObject(node.kind))return;
    baseline.node=desiredNode();
    baseline.creationContext["packageCreateOutcomeUncertain"]=true;
    setBusy(false);emit draftChanged();
}
void SourcePane::setBusy(bool busy){serviceBusy_=busy;
    const bool isDirty = dirty();
    const bool hasText = editor && editor->document() && !editor->document()->isEmpty() &&
        (editor->document()->blockCount() > 1 || !editor->document()->firstBlock().text().trimmed().isEmpty());
    lastReportedDirty_ = isDirty;
    lastReportedNonEmpty_ = hasText;
    const bool effectiveBusy = serviceBusy_ || triggerToggleBusy_;
    const bool activeDebug=debugging(),readOnly=baseline.creationContext.value("readOnlyDefinition").toBool();
    const bool ready=!effectiveBusy && !activeDebug && loaded && !needsReload;
    const bool editableSequence=node.kind!="sequence" || (quesail::supportsSequences(profile) &&
        (!baseline.exists || (quesail::supportsSequenceAlter(profile.driver) && baseline.creationContext.value("alterSupported").toBool(true))));
    const bool genericObject=quesail::isGenericJdbc(profile.driver) && quesail::genericJdbcPostgresObject(node);
    const bool genericWritable=!genericObject || node.tableProperties.value("jdbcPostgresWritable").toBool();
    const bool writable=editableSequence && quesail::supportsSourceDesign(profile.driver,node) && genericWritable &&
        !readOnly && !profile.readOnly && !profile.http.enabled;
    const bool canCompile = quesail::supportsObjectCompile(profile.driver,node.kind) &&
        !(profile.driver == quesail::DatabaseKind::MogDb && quesail::isPackageMember(node)) &&
        !(profile.driver == quesail::DatabaseKind::Oscar && node.tableProperties.value("routineOverloads").toInt()>1);
    compile->setVisible(canCompile);
    compile->setEnabled(canCompile && writable && ready && baseline.exists && !isDirty);
    properties->setEnabled(!effectiveBusy && loaded && baseline.exists && quesail::supportsObjectProperties(profile.driver,node.kind));
    const auto backend=quesail::debugCapabilities(profile.driver,profile.serverVersion).backend;
    const auto format=baseline.creationContext.value("sourceFormat").toString();
    const bool postgresJdbc=genericObject && quesail::isRoutineObject(node.kind);
    const bool supportedAtelierSource=backend!=quesail::DebugBackend::InterSystems || format.isEmpty() || format=="iris-body";
    const bool spl = quesail::supportsSplFileTrace(profile.driver);
    const bool debugSupported=!quesail::isPackageMember(node) && quesail::isRoutineObject(node.kind) &&
        supportedAtelierSource && (postgresJdbc || backend!=quesail::DebugBackend::None || quesail::supportsAssistedRoutineDebug(profile.driver));
    const bool debugLoaded = !spl || quesail::canTraceSplDefinition(baseline);
    const bool callable=!postgresJdbc || !baseline.creationContext.contains("pgCallUnavailable");
    if (postgresJdbc) {
        run->setText("调用例程");
        debug->setText("跟踪调用");
        debug->setToolTip("收集 PostgreSQL 例程发回的 NOTICE 和 WARNING");
    }
    debug->setVisible(debugSupported);debug->setEnabled(debugSupported && debugLoaded && callable && genericWritable && ready && parameterMetadataLoaded_ && baseline.exists && (!isDirty || canTrialTrinoDraft()));
    if (testProfile_) {
        const bool canTest = !quesail::isPackageMember(node) && quesail::isRoutineObject(node.kind) &&
                             quesail::supportsRoutineTestWindow(profile.driver);
        testProfile_->setVisible(canTest);
        testProfile_->setEnabled(canTest && !effectiveBusy && loaded && baseline.exists);
    }
    if (opsScript_)
        opsScript_->setEnabled(!effectiveBusy);
    if (debugger && spl) sections_->setTabVisible(sections_->indexOf(debugger), debugLoaded);
    save->setEnabled(writable && ready && (baseline.exists ? isDirty : hasText));
    reload->setEnabled(!activeDebug && !effectiveBusy && (baseline.exists || baseline.creationContext.value("packageRecovery").toBool() || baseline.creationContext.value("packageCreateOutcomeUncertain").toBool()));
    stop->setEnabled(effectiveBusy && (loading || saving));
    const bool overloadChoice=(profile.driver==quesail::DatabaseKind::H2 || profile.driver==quesail::DatabaseKind::H2Legacy || profile.driver==quesail::DatabaseKind::DuckDb) && baseline.creationContext.value("overloads").toInt()>1;
    run->setEnabled(!overloadChoice && callable && genericWritable && ready && (!quesail::isRoutineObject(node.kind) || parameterMetadataLoaded_) && baseline.exists && !isDirty);
    query->setEnabled(ready && baseline.exists);
    run->setToolTip(quesail::isSourceRelation(node.kind)?"查看服务器上已保存的视图数据":overloadChoice?"此对象包含多个重载，请按完整定义选择参数后编写调用 SQL":"生成当前对象的调用 SQL");
    if (splitButton_) splitButton_->setEnabled(!effectiveBusy && baseline.exists);
    if (materializedViewRevision_) {
        const auto available=profile.driver==quesail::DatabaseKind::Oscar
            ? baseline.creationContext.value("oscarMaterializedRevisionAvailable").toBool()
            : !baseline.creationContext.contains("h2MaterializedRevisionAvailable") ||
                baseline.creationContext.value("h2MaterializedRevisionAvailable").toBool();
        materializedViewRevision_->setEnabled(available && ready && baseline.exists && !profile.readOnly && !profile.http.enabled);
        materializedViewRevision_->setToolTip(available ? QString{} : baseline.creationContext.value("readOnlyReason").toString());
    }
    if (deploymentDefinition_)
        deploymentDefinition_->setEnabled(ready && baseline.exists && baseline.node.key.toUInt()!=0);
    if (enableTrigger_)
        enableTrigger_->setEnabled(baseline.exists && !effectiveBusy && !profile.readOnly && !profile.http.enabled);
    if (disableTrigger_)
        disableTrigger_->setEnabled(baseline.exists && !effectiveBusy && !profile.readOnly && !profile.http.enabled);
    if (saveLocal)
        saveLocal->setEnabled(!effectiveBusy && (hasText || (triggerHeaderBar_ && triggerHeaderBar_->isBodyMode())));
    if (routineOutline_) {
        const bool hasMembers = routineOutline_->count() > 0 && routineOutline_->itemData(0).isValid();
        routineOutline_->setEnabled(hasMembers && !effectiveBusy);
    }
    if (triggerHeaderBar_)
        triggerHeaderBar_->setReadOnly(readOnly || !genericWritable || effectiveBusy || profile.readOnly || profile.http.enabled,
                                       baseline.creationContext.value("readOnlyReason").toString());
    copy->setEnabled(editor && editor->document() && !editor->document()->isEmpty());
    editor->setReadOnly(readOnly || !genericWritable || !editableSequence || !quesail::supportsSourceDesign(profile.driver,node) ||
        activeDebug || effectiveBusy || (baseline.exists && !loaded));name->setEnabled(!effectiveBusy);
    const bool objectScript=quesail::isInterSystems(profile.driver) && baseline.creationContext.value("sourceFormat").toString()!="iris-query";
    const bool toolsAvail = sqlToolsAvailable();
    if (format_) format_->setVisible(toolsAvail);
    if (convert_) convert_->setVisible(toolsAvail);
    if (outlineToggle_) outlineToggle_->setVisible(toolsAvail);
    editor->setSqlToolsEnabled(toolsAvail,toolsAvail);
    if(!toolsAvail)editorArea_->setOutlineOpen(false);
    const auto language=baseline.creationContext.value("language").toString();
    const QString tab0 = quesail::isPackageMember(node) ? quesail::trText(QStringLiteral("所属包体"))
                       : objectScript ? quesail::trText(QStringLiteral("%1 源码")).arg(language.isEmpty() ? QStringLiteral("ObjectScript") : language)
                                      : quesail::trText(QStringLiteral("定义"));
    if (sections_->tabText(0) != tab0) sections_->setTabText(0, tab0);
}
QJsonObject SourcePane::sessionState()const {
    QJsonObject state{{"debugger",debugger?debugger->sessionState():QJsonObject{}},{"kind","source"},{"profileId",profileId},{"database",database},{"node",nodeJson(desiredNode())},{"baselineNode",nodeJson(baseline.node)},{"exists",baseline.exists},{"baselineSql",baseline.sql},{"sqlMode",baseline.sqlMode},{"debugSql",baseline.debugSql},{"creationContext",baseline.creationContext},{"outlineOpen",editorArea_->outlineOpen()},{"sql",saveableSourceSql()}};
    if (triggerHeaderBar_) state["triggerHeader"] = triggerHeaderBar_->sessionState();
    if (!loaded) state["loaded"] = false;
    if (needsReload) state["needsReload"] = true;
    if(parameterMetadataLoaded_) {
        QJsonArray args;for(const auto& n:baseline.parameters)args.append(nodeJson(n));state["parameters"]=args;
    }
    return state;
}
void SourcePane::restoreState(const QJsonObject& state) {
    if(debugger)debugger->restoreState(state["debugger"].toObject());
    node=readNode(state["node"].toObject());baseline.node=readNode(state["baselineNode"].toObject());
    baseline.exists=state["exists"].toBool();baseline.sql=state["baselineSql"].toString();baseline.sqlMode=state["sqlMode"].toString();baseline.debugSql=state["debugSql"].toString();baseline.creationContext=state["creationContext"].toObject();
    if (!baseline.exists && baseline.sql.isEmpty()) {
        try { baseline.sql = quesail::sourceTemplate(profile,baseline.node); }
        catch (const std::exception&) {}
    }
    baseline.parameters.clear();parameters->removeRows(0,parameters->rowCount());
    parameterMetadataLoaded_=state["parameters"].isArray();
    for(const auto& value:state["parameters"].toArray()) {
        if(baseline.parameters.size()>=1000){parameterMetadataLoaded_=false;break;}
        const auto n=readNode(value.toObject());baseline.parameters<<n;
        parameters->appendRow({new QStandardItem(n.name),new QStandardItem(n.detail)});
    }
    {QSignalBlocker block(name);name->setText(node.object);name->setReadOnly(baseline.exists || (node.kind=="packageBody" && !packageBodyNameEditable_));}
    if (triggerHeaderBar_) {
        triggerHeaderBar_->setContext(profile, baseline, baseline.exists);
        triggerHeaderBar_->restoreState(state["triggerHeader"].toObject());
        QSignalBlocker block(editor);
        editor->setPlainText(triggerHeaderBar_->isBodyMode() ? triggerHeaderBar_->currentBodyText() : state["sql"].toString());
    } else {
        QSignalBlocker block(editor);editor->setPlainText(state["sql"].toString());
    }
    if (routineOutlineTimer_) routineOutlineTimer_->stop();
    if (editSyncTimer_) editSyncTimer_->stop();
    refreshRoutineOutline();
    editorArea_->setOutlineOpen(state["outlineOpen"].toBool(true));
    loaded = state["loaded"].toBool(true);
    needsReload = state["needsReload"].toBool();
    emit draftChanged();
    if(debugger)debugger->setContext(profile,baseline);setBusy(false);
    message->setText(!loaded || needsReload ? "点击重新读取以核对服务器定义。" :
        quesail::isRoutineObject(node.kind) && !parameterMetadataLoaded_?"已恢复本地草稿；旧草稿未保存参数元数据，重新读取后可生成调用 SQL。":"已恢复本地草稿；保存时会重新核对服务器定义。");
}

void SourcePane::openSqlTool(EditorSqlTool tool) {
    if(quesail::isPackageObject(node.kind) && baseline.creationContext.value("wrapped").toBool()) {
        message->setText("WRAPPED 编码定义不适用 SQL 转换或优化；修改逻辑时请用原始未包装源码替换完整定义。");return;
    }
    if(baseline.creationContext.value("sourceFormat").toString()=="iris-body") {
        message->setText("当前编辑器显示 IRIS 方法体；SQL 工具请在查询工作区使用。");return;
    }
    if (sqlTools_ && !sourceWorkspace(this)->property("closingWorkspace").toBool())
        sqlTools_->open(*this, *editor, tool, profileId, database, node.schema);
}

bool SourcePane::canTrialTrinoDraft() const {
    return profile.driver==quesail::DatabaseKind::Trino && !profile.readOnly && !profile.http.enabled &&
        !serviceBusy_ && !debugging() && loaded && !needsReload && baseline.exists && parameterMetadataLoaded_;
}
void SourcePane::startDebugger(const quesail::ConnectionProfile& p){if(!debugger || !loaded || !parameterMetadataLoaded_ || needsReload || !baseline.exists || (dirty() && !canTrialTrinoDraft()))return;profile=p;debugger->activate(p,baseline);}
void SourcePane::openTestAndProfiler() {
    if (quesail::isPackageMember(node) || !quesail::isRoutineObject(node.kind) ||
        !quesail::supportsRoutineTestWindow(profile.driver))
        return;
    if (!testWindow_) {
        testWindow_ = new RoutineTestWindow(sections_);
        sections_->addTab(testWindow_, quesail::trText(QStringLiteral("测试与剖析")));
        connect(testWindow_, &RoutineTestWindow::sourceLineSelected, this, [this](int lineNumber) {
            if (!editor || !editor->document() || lineNumber <= 0)
                return;
            if (sections_ && editorArea_)
                sections_->setCurrentWidget(editorArea_);
            const int maxLine = qMax(0, editor->document()->blockCount() - 1);
            const int targetLine = qBound(0, lineNumber - 1, maxLine);
            const QTextBlock block = editor->document()->findBlockByLineNumber(targetLine);
            if (block.isValid()) {
                QTextCursor cursor(block);
                editor->setTextCursor(cursor);
                editor->centerCursor();
                editor->ensureCursorVisible();
                editor->setFocus();
            }
        });
        connect(testWindow_, &RoutineTestWindow::statusNotice, this, [this](const QString &text) {
            if (message)
                message->setText(text);
        });
    }
    testWindow_->setContext(profile, baseline);
    sections_->setCurrentWidget(testWindow_);
}
bool SourcePane::debugging()const{return debugger && debugger->active();}

QString SourcePane::tabTitle() const {
    const QString prefix = quesail::isPackageObject(node.kind)
        ? quesail::trText(quesail::catalogObjectTypeName(node.kind)) + " · " : QString{};
    return (baseline.exists ? quesail::trText(QStringLiteral("设计 · %1%2"))
                            : quesail::trText(QStringLiteral("新建 · %1%2")))
        .arg(prefix, name->text()) + (dirty() ? " *" : "");
}

void SourcePane::changeEvent(QEvent *event) {
    WorkspacePane::changeEvent(event);
    if (event && event->type() == QEvent::LanguageChange && nameLabel_) {
        nameLabel_->setText(
            quesail::trText(QStringLiteral("%1名称"))
                .arg(quesail::trText(quesail::catalogObjectTypeName(node.kind))));
    }
}

void SourcePane::setPackageSplitMode(bool split, bool restored) {
    if (split) {
        outlineBeforeSplit_ = editorArea_->outlineOpen();
        if (!restored)
            editorArea_->setOutlineOpen(false);
    } else {
        editorArea_->setOutlineOpen(outlineBeforeSplit_ && sqlToolsAvailable());
    }
    connectionContext_->setVisible(!split);
    auto *from = split ? toolbar_ : splitToolbar_;
    auto *to = split ? splitToolbar_ : toolbar_;
    for (auto *button : {format_, convert_, outlineToggle_, copy}) {
        from->removeWidget(button);
        if (!split && button == copy)
            to->addWidget(button);
        else
            to->insertWidget(to->count() - (split ? 1 : 2), button);
    }
    splitToolRow_->setVisible(split);
    splitButton_->setVisible(!split);
}

void SourcePane::setPackageBodyNameEditable(bool editable) {
    packageBodyNameEditable_ = editable;
    name->setReadOnly(baseline.exists || (node.kind == "packageBody" && !packageBodyNameEditable_));
}

void SourcePane::refreshRoutineOutline() {
    if (!routineOutline_)
        return;
    const QString sql = editor ? editor->toPlainText() : QString{};
    const auto members = quesail::extractRoutineOutlineMembers(sql, quesail::scriptDialect(syntaxDriver_));
    const QSignalBlocker block(routineOutline_);
    routineOutline_->clear();
    if (members.isEmpty()) {
        routineOutline_->addItem(QStringLiteral("无子程序"));
        routineOutline_->setEnabled(false);
        return;
    }
    for (const auto &member : members) {
        const QString kindTag = member.kind == QLatin1String("FUNCTION")
            ? QStringLiteral("FUNCTION")
            : QStringLiteral("PROCEDURE");
        routineOutline_->addItem(
            QStringLiteral("%1 %2  :%3").arg(kindTag, member.name).arg(member.line),
            member.offset);
    }
    routineOutline_->setEnabled(!serviceBusy_ && !triggerToggleBusy_);
}

void SourcePane::jumpToRoutineOutline(int index) {
    if (!routineOutline_ || !editor || index < 0 || index >= routineOutline_->count())
        return;
    const QVariant data = routineOutline_->itemData(index);
    if (!data.isValid())
        return;
    bool ok = false;
    const int offset = data.toInt(&ok);
    if (!ok || offset < 0)
        return;
    if (sections_)
        sections_->setCurrentWidget(editorArea_);
    const int docLen = editor->document() ? qMax(0, editor->document()->characterCount() - 1) : 0;
    const int clamped = qBound(0, offset, docLen);
    QTextCursor cursor = editor->textCursor();
    cursor.setPosition(clamped);
    editor->setTextCursor(cursor);
    editor->centerCursor();
    editor->ensureCursorVisible();
    editor->setFocus();
}

bool SourcePane::jumpToSourceLocation(int line, int column, const QString &errorContext) {
    if (!editor || !editor->document())
        return false;
    const QString initialText = editor->toPlainText();
    quesail::ui::CompileErrorCalibrationContext ctx;
    ctx.driver = profile.driver;
    ctx.objectKind = node.kind;
    ctx.editorText = initialText;
    ctx.serverDebugSql = baseline.debugSql;
    ctx.triggerBodyMode = triggerHeaderBar_ && triggerHeaderBar_->isBodyMode();
    ctx.fullDdlText = ctx.triggerBodyMode ? triggerHeaderBar_->composeFullDdl(initialText) : initialText;
    ctx.errorText = errorContext;

    const auto calibrated = quesail::ui::calibrateCompileErrorLocation(line, column, ctx);
    if (calibrated.line <= 0)
        return false;

    if (calibrated.requiresFullDdlMode && triggerHeaderBar_ && triggerHeaderBar_->isBodyMode()) {
        triggerHeaderBar_->updatePreview(initialText);
        triggerHeaderBar_->setBodyMode(false);
    }

    if (sections_ && editorArea_)
        sections_->setCurrentWidget(editorArea_);
    const int maxLine = qMax(0, editor->document()->blockCount() - 1);
    const int targetLine = qBound(0, calibrated.line - 1, maxLine);
    const QTextBlock block = editor->document()->findBlockByLineNumber(targetLine);
    if (!block.isValid())
        return false;
    const int col = calibrated.column > 0
        ? qBound(0, calibrated.column - 1, int(block.text().size()))
        : 0;
    const int startPos = block.position() + col;
    const int blockEnd = block.position() + int(block.text().size());
    const int endPos = calibrated.highlightLength > 0
        ? qMin(startPos + calibrated.highlightLength, blockEnd)
        : blockEnd;
    editor->centerRangeInViewport(startPos, endPos, false);
    QTextCursor cursor(block);
    cursor.setPosition(startPos);
    if (calibrated.highlightLength > 0 && endPos > startPos)
        cursor.setPosition(endPos, QTextCursor::KeepAnchor);
    editor->setTextCursor(cursor);
    editor->centerCursor();
    editor->ensureCursorVisible();
    editor->setFocus();

    if (dirty() && message) {
        const QString warn = quesail::trText(
            QStringLiteral("本地源码有未保存修改，服务器报错行号可能与当前内容存在偏移"));
        const QString existingMsg = message->text().trimmed();
        if (existingMsg.isEmpty())
            quesail::ui::setStatusLabelText(message, warn, quesail::ui::StatusTone::Warning);
        else if (!existingMsg.contains(warn))
            message->setText(existingMsg + QStringLiteral(" · ") + warn);
    }
    return true;
}

void SourcePane::showCompileErrors(const QList<quesail::SourceCompileError> &errors) {
    if (errors.isEmpty())
        return;
    const QString formatted = quesail::formatCompileErrors(errors);
    if (!formatted.isEmpty() && message)
        quesail::ui::setStatusLabelText(message, formatted, quesail::ui::StatusTone::Error);
    const auto &first = errors.first();
    const QString ctx = !first.text.isEmpty() ? first.text : formatted;
    if (first.line > 0 || !ctx.trimmed().isEmpty())
        jumpToSourceLocation(first.line, first.position, ctx);
}

void SourcePane::toggleTrigger(bool enable) {
    if (!baseline.exists || serviceBusy_ || triggerToggleBusy_ || debugging())
        return;
    if (profile.readOnly || profile.http.enabled) {
        message->setText(QStringLiteral("触发器状态修改需要可写的直连或 SSH 连接"));
        return;
    }
    quesail::CatalogNode toggleNode = baseline.node;
    if (toggleNode.object.isEmpty())
        toggleNode.object = node.object;
    if (toggleNode.schema.isEmpty())
        toggleNode.schema = node.schema;
    if (toggleNode.key.isEmpty())
        toggleNode.key = node.key;
    if (toggleNode.tableProperties.value(QStringLiteral("table")).toString().trimmed().isEmpty()) {
        const QString ownerTable =
            baseline.creationContext.value(QStringLiteral("table")).toString(toggleNode.key).trimmed();
        if (!ownerTable.isEmpty())
            toggleNode.tableProperties.insert(QStringLiteral("table"), ownerTable);
    }
    const QString tableSchema =
        baseline.creationContext.value(QStringLiteral("tableSchema")).toString().trimmed();
    if (!tableSchema.isEmpty() &&
        toggleNode.tableProperties.value(QStringLiteral("tableSchema")).toString().trimmed().isEmpty()) {
        toggleNode.tableProperties.insert(QStringLiteral("tableSchema"), tableSchema);
    }

    const QString sql = quesail::triggerToggleSql(profile.driver, toggleNode, enable);
    if (sql.isEmpty()) {
        message->setText(QStringLiteral("无法确定触发器所属表，无法生成切换 SQL"));
        return;
    }

    auto target = profile;
    if (!database.isEmpty() && target.driver != quesail::DatabaseKind::SQLite &&
        !quesail::usesOracleSql(target.driver)) {
        target.database = database;
    }

    triggerToggleBusy_ = true;
    setBusy(serviceBusy_);
    message->setText(enable ? QStringLiteral("正在启用触发器…") : QStringLiteral("正在禁用触发器…"));

    const auto cancel = quesail::cancellation();
    runDatabaseJob(
        this,
        [target = std::move(target), sql, cancel]() -> quesail::QueryResult {
            auto db = quesail::connectDatabase(target);
            return db->executeDefinition(sql, {1, 256 * 1024, 1024 * 1024}, cancel);
        },
        [this, enable](std::optional<quesail::QueryResult> result, const QString &error) {
            triggerToggleBusy_ = false;
            if (!result) {
                message->setText(
                    (enable ? QStringLiteral("启用触发器失败：") : QStringLiteral("禁用触发器失败：")) +
                    error);
            } else if (result->cancelled) {
                message->setText(QStringLiteral("触发器状态修改已取消"));
            } else if (!result->error.isEmpty()) {
                message->setText(
                    (enable ? QStringLiteral("启用触发器失败：") : QStringLiteral("禁用触发器失败：")) +
                    result->error);
            } else {
                baseline.creationContext.insert(QStringLiteral("enabled"), enable);
                message->setText(enable ? QStringLiteral("触发器已启用") : QStringLiteral("触发器已禁用"));
            }
            setBusy(serviceBusy_);
        });
}

PackageSplitPane::PackageSplitPane(SourcePane *packageSpec, SourcePane *packageBody, bool restored)
    : spec(packageSpec), body(packageBody),
      detachButton(new quesail::ui::Button("拆为独立标签", "detachPackageEditors")),
      splitter_(new QSplitter(Qt::Horizontal)), active_(spec) {
    setObjectName("packageSplitPane");
    kind = quesail::WorkspaceTabKind::Definition;
    profileId = spec->profileId;
    database = spec->database;
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    auto *toolbar = new QHBoxLayout;
    quesail::ui::compactToolbarRow(toolbar, 6, 6);
    toolbar->addWidget(detachButton);
    const auto contextText = spec->profile.name +
        (database.isEmpty() ? QString{} : " / " + database) +
        (spec->node.schema.isEmpty() || spec->node.schema == database ? QString{} : " / " + spec->node.schema);
    auto *context = new QLabel(contextText);
    context->setTextFormat(Qt::PlainText);
    context->setToolTip(contextText);
    context->setObjectName("muted");
    context->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    toolbar->addWidget(context, 1);
    layout->addLayout(toolbar);
    splitter_->setObjectName("packageEditorSplitter");
    splitter_->setChildrenCollapsible(false);
    splitter_->setHandleWidth(1);
    for (auto *source : {spec, body}) {
        splitter_->addWidget(source);
        source->setPackageSplitMode(true, restored);
        source->show();
    }
    splitter_->setSizes({1, 1});
    layout->addWidget(splitter_, 1);
    connect(qApp, &QApplication::focusChanged, this, [this](QWidget *, QWidget *focused) {
        if (!focused)
            return;
        for (auto *source : {spec, body})
            if (source == focused || source->isAncestorOf(focused))
                active_ = source;
    });
}

void PackageSplitPane::selectEditor(SourcePane *source) {
    active_ = source;
    source->editor->setFocus();
}

QString PackageSplitPane::tabTitle() const {
    return quesail::trText(QStringLiteral("并排 · %1")).arg(spec->node.object) + (dirty() ? " *" : "");
}

bool PackageSplitPane::dirty() const {
    return spec->dirty() || body->dirty();
}

void PackageSplitPane::clearDeletedBody() {
    quesail::SourceDefinition missing;
    missing.node = body->baseline.node;
    body->acceptDefinition(missing);
    body->message->setText("包体已删除。输入完整包体定义后可保存。");
}

void PackageSplitPane::setBusy(bool busy) {
    spec->setBusy(busy);
    body->setBusy(busy);
    detachButton->setEnabled(!busy);
}

void PackageSplitPane::openSqlTool(EditorSqlTool tool) {
    active_->openSqlTool(tool);
}

QJsonObject PackageSplitPane::sessionState() const {
    return {{"kind", "packageSplit"}, {"profileId", profileId}, {"database", database},
            {"spec", spec->sessionState()}, {"body", body->sessionState()},
            {"layout", QString::fromLatin1(splitter_->saveState().toBase64())},
            {"activeBody", active_ == body}};
}

void PackageSplitPane::restoreLayout(const QJsonObject &state) {
    const auto layout = state["layout"].toString();
    if (layout.size() <= 256)
        splitter_->restoreState(QByteArray::fromBase64(layout.toLatin1()));
    splitter_->setOrientation(Qt::Horizontal);
    splitter_->setChildrenCollapsible(false);
    splitter_->setHandleWidth(1);
    active_ = state["activeBody"].toBool() ? body : spec;
    setFocusProxy(active_->editor);
}

QVector<SourcePane *> sourceEditors(QWidget *pane) {
    if (auto *split = dynamic_cast<PackageSplitPane *>(pane))
        return {split->spec, split->body};
    if (auto *source = qobject_cast<SourcePane *>(pane))
        return {source};
    return {};
}

SourcePane *activeSourceEditor(QWidget *pane) {
    if (auto *split = dynamic_cast<PackageSplitPane *>(pane))
        return split->activeEditor();
    return qobject_cast<SourcePane *>(pane);
}

WorkspacePane *sourceWorkspace(SourcePane *source) {
    if (!source)
        return nullptr;
    for (auto *parent = source->parentWidget(); parent; parent = parent->parentWidget())
        if (auto *split = dynamic_cast<PackageSplitPane *>(parent))
            return split;
    return source;
}

SqlEditor *resolveActiveSearchEditor(QWidget *tabWidget) {
    if (!tabWidget)
        return nullptr;
    for (QWidget *w = QApplication::focusWidget(); w; w = w->parentWidget()) {
        if (auto *ed = qobject_cast<SqlEditor *>(w); ed && ed->isVisible())
            return ed;
        if (w == tabWidget)
            break;
    }
    if (auto *src = activeSourceEditor(tabWidget); src && src->editor && src->editor->isVisible())
        return src->editor;
    const auto editors = tabWidget->findChildren<SqlEditor *>();
    for (auto *ed : editors) {
        if (ed && ed->isVisible())
            return ed;
    }
    if (auto *src = activeSourceEditor(tabWidget); src && src->editor)
        return src->editor;
    return tabWidget->findChild<SqlEditor *>();
}
