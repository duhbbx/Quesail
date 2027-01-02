#include "quesail/database_sql.hpp"
#include "quesail/driver_packages.hpp"
#include "quesail/i18n.hpp"
#include "editor.hpp"
#include "connection_cluster_options_helper.hpp"
#include "connection_options_editor.hpp"
#include "sqlite_connection_panel.hpp"
#include "duckdb_connection_panel.hpp"
#include "connection_form.hpp"
#include "export_paths.hpp"
#include "quesail/jdbc_url_parser.hpp"
#include "quesail/manual_jdbc_profiles.hpp"
#include "quesail/native_wire_profiles.hpp"
#include "quesail/ssh_tunnel.hpp"
#include "quesail/secret_store.hpp"
#include "quesail/credentials.hpp"
#include "ssh_key_dialog.hpp"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QScrollArea>
#include <QFileDialog>
#include <QDialogButtonBox>
#include <QGroupBox>
#include <QHeaderView>
#include <QLabel>
#include <QSignalBlocker>
#include <QStandardItemModel>
#include <QSaveFile>
#include <QTableWidget>
#include "message_dialog.hpp"
#include "quesail/http_tunnel.hpp"
#include "quesail/ui_theme.hpp"
#include <QPalette>
#include <QStyle>
namespace {
using K=quesail::DatabaseKind;
using namespace quesail::ui;
using namespace quesail::ui::connectionForm;

void applyInlineTestLabel(QLabel *label, const QString &text, const QString &colorHex, const QString &detail) {
    if (!label)
        return;
    label->setText(text);
    label->setToolTip(detail.isEmpty() ? text : detail);
    const auto &c = quesail::activeThemeSpec().colors;
    const QString tone = colorHex == c.success ? QStringLiteral("success")
                       : colorHex == c.danger ? QStringLiteral("danger")
                       : colorHex == c.warning ? QStringLiteral("warning")
                       : QString{};
    QPalette pal = label->palette();
    const QColor color = colorHex.isEmpty() ? QColor(c.textMuted) : QColor(colorHex);
    pal.setColor(QPalette::WindowText, color);
    label->setPalette(pal);
    if (label->property("resultTone").toString() != tone) {
        label->setProperty("resultTone", tone);
        if (auto *st = label->style()) {
            st->unpolish(label);
            st->polish(label);
        }
        label->update();
    }
}
}
bool ConnectionOptionsEditor::sshEnabled() const { return check_.value("useSsh")->isChecked(); }
quesail::SqlServerAuthMode ConnectionOptionsEditor::sqlServerAuthMode() const {
    auto *box = select_.value("sqlServerAuthMode", nullptr);
    return box ? quesail::SqlServerAuthMode(qBound(0, box->currentIndex(), 4)) : quesail::SqlServerAuthMode::SqlPassword;
}
quesail::SnowflakeAuthMode ConnectionOptionsEditor::snowflakeAuthMode() const {
    auto *box = select_.value("snowflakeAuthMode", nullptr);
    return box ? quesail::SnowflakeAuthMode(qBound(0, box->currentIndex(), 2)) : quesail::SnowflakeAuthMode::Password;
}
void ConnectionOptionsEditor::notify(){
    if (!transportTesting_) {
        applyInlineTestLabel(sshTestResult_, {}, {}, {});
        applyInlineTestLabel(sslTestResult_, {}, {}, {});
        applyInlineTestLabel(httpTunnelTestResult_, {}, {}, {});
        applyInlineTestLabel(httpProxyTestResult_, {}, {}, {});
        applyInlineTestLabel(netProxyTestResult_, {}, {}, {});
    }
    if(changed)changed();
}
void ConnectionOptionsEditor::setTransportTesting(bool testing) {
    transportTesting_ = testing;
    updateEnabled();
}
void ConnectionOptionsEditor::setTransportTestResult(quesail::TransportTestKind kind,
                                                     const QString& text,
                                                     const QString& colorHex,
                                                     const QString& detail) {
    switch (kind) {
    case quesail::TransportTestKind::Ssh:
        setSshTestResult(text, colorHex, detail);
        break;
    case quesail::TransportTestKind::Ssl:
        setSslTestResult(text, colorHex, detail);
        break;
    case quesail::TransportTestKind::HttpTunnel:
        setHttpTunnelTestResult(text, colorHex, detail);
        break;
    case quesail::TransportTestKind::HttpTunnelProxy:
        setHttpProxyTestResult(text, colorHex, detail);
        break;
    case quesail::TransportTestKind::NetworkProxy:
        setNetProxyTestResult(text, colorHex, detail);
        break;
    }
}
void ConnectionOptionsEditor::setSshTestResult(const QString& text, const QString& colorHex, const QString& detail) {
    applyInlineTestLabel(sshTestResult_, text, colorHex, detail);
}
void ConnectionOptionsEditor::setSslTestResult(const QString& text, const QString& colorHex, const QString& detail) {
    applyInlineTestLabel(sslTestResult_, text, colorHex, detail);
}
void ConnectionOptionsEditor::setHttpTunnelTestResult(const QString& text, const QString& colorHex, const QString& detail) {
    applyInlineTestLabel(httpTunnelTestResult_, text, colorHex, detail);
}
void ConnectionOptionsEditor::setHttpProxyTestResult(const QString& text, const QString& colorHex, const QString& detail) {
    applyInlineTestLabel(httpProxyTestResult_, text, colorHex, detail);
}
void ConnectionOptionsEditor::setNetProxyTestResult(const QString& text, const QString& colorHex, const QString& detail) {
    applyInlineTestLabel(netProxyTestResult_, text, colorHex, detail);
}
void ConnectionOptionsEditor::setJdbcDriverJar(const QString& path) { text_["jdbcDriverJar"]->setText(path); }
void ConnectionOptionsEditor::watch(QWidget* widget){if(auto* e=qobject_cast<QLineEdit*>(widget))connect(e,&QLineEdit::textChanged,this,[this]{notify();});else if(auto* c=qobject_cast<QComboBox*>(widget))connect(c,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[this]{updateEnabled();notify();});else if(auto* s=qobject_cast<QSpinBox*>(widget))connect(s,QOverload<int>::of(&QSpinBox::valueChanged),this,[this]{notify();});else if(auto* b=qobject_cast<QCheckBox*>(widget))connect(b,&QCheckBox::toggled,this,[this]{updateEnabled();notify();});}
TextInput* ConnectionOptionsEditor::input(QFormLayout* form, QString key, QString label, bool password) {
    TextInput* edit = password ? static_cast<TextInput*>(new PasswordInput) : new TextInput;
    edit->setObjectName("connection_" + key);
    text_[key] = edit;
    form->addRow(label, edit);
    watch(edit);
    return edit;
}

TextInput* ConnectionOptionsEditor::file(QFormLayout* form, QString key, QString label, bool directory,
                                         const QString& defaultDir, bool showHidden) {
    auto* row = new QWidget;
    auto* layout = inlineRow(row);
    auto* edit = new TextInput;
    edit->setObjectName("connection_" + key);
    edit->setAccessibleName(label);
    text_[key] = edit;
    layout->addWidget(edit, 1);
    auto* browse = new PushButton;
    browse->setProperty("connectionIconOnly", true);
    browse->setToolTip(directory ? "选择文件夹" : "选择文件");
    browse->setAccessibleName(browse->toolTip());
    buttonIcon(browse, "folder-open");
    layout->addWidget(browse);
    auto* caption = new QLabel(label);
    caption->setBuddy(edit);
    form->addRow(caption, row);
    rows_[key] = row;
    watch(edit);
    connect(browse, &QPushButton::clicked, this, [edit, directory, row, defaultDir, showHidden] {
        const QString preferred = edit->text().trimmed().isEmpty() ? defaultDir : edit->text().trimmed();
        const auto path = directory
            ? QFileDialog::getExistingDirectory(row, "选择文件夹", quesail::ui::defaultOpenDirectory(row, preferred))
            : quesail::ui::chooseOpenFile(row, "选择文件", preferred, {}, showHidden);
        if (!path.isEmpty()) edit->setText(path);
    });
    return edit;
}

quesail::ui::CheckBox* ConnectionOptionsEditor::check(QFormLayout* form,QString key,QString label){auto* value=new quesail::ui::CheckBox(label);value->setObjectName("connection_"+key);check_[key]=value;form->addRow(value);watch(value);return value;}
quesail::ui::NumberInput* ConnectionOptionsEditor::number(QFormLayout* form,QString key,QString label,int min,int max){auto* value=new quesail::ui::NumberInput;value->setObjectName("connection_"+key);value->setRange(min,max);value->setMaximumWidth(110);number_[key]=value;form->addRow(label,value);watch(value);return value;}
quesail::ui::Select* ConnectionOptionsEditor::select(QFormLayout* form,QString key,QString label,const QStringList& values,bool editable){auto* value=new quesail::ui::Select;value->setObjectName("connection_"+key);value->setEditable(editable);value->addItems(values);select_[key]=value;form->addRow(label,value);watch(value);return value;}
void ConnectionOptionsEditor::optionalNumber(QFormLayout* form, const QString& flag, const QString& key,
                                              const QString& label, int minimum, int maximum) {
    auto* row = new QWidget;
    rows_[key] = row;
    auto* layout = inlineRow(row);
    layout->setSpacing(14);
    auto* enabled = new CheckBox("启用");
    enabled->setMinimumWidth(58);
    enabled->setObjectName("connection_" + flag);
    enabled->setAccessibleName(label);
    check_[flag] = enabled;
    layout->addWidget(enabled);
    auto* value = new NumberInput;
    value->setObjectName("connection_" + key);
    value->setAccessibleName(quesail::trText(QStringLiteral("%1数值")).arg(label));
    value->setRange(minimum, maximum);
    value->setFixedWidth(112);
    number_[key] = value;
    layout->addWidget(value);
    layout->addStretch();
    auto* caption = new QLabel(label);
    caption->setBuddy(enabled);
    form->addRow(caption, row);
    watch(enabled);
    watch(value);
}

ConnectionOptionsEditor::ConnectionOptionsEditor(QWidget* parent) : QObject(parent) {
    QVBoxLayout* advancedColumn;
    advancedPage = page(advancedColumn, parent);
    behaviorForm_ = section(advancedColumn, "连接行为", "timer");
    advancedForm = section(advancedColumn, "驱动与配置", "sliders-horizontal");
    sessionForm = section(advancedColumn, "会话设置", "terminal");
    auto* behavior = behaviorForm_;
    number(behavior, "connectTimeout", "连接超时（秒）", 1, 600);
    optionalNumber(behavior, "readTimeoutEnabled", "readTimeout", "读取 / 查询超时（秒）", 1, 86400);
    optionalNumber(behavior, "writeTimeoutEnabled", "writeTimeout", "写入超时（秒）", 1, 86400);
    optionalNumber(behavior, "keepAlive", "keepAliveSeconds", "保持连接间隔（秒）", 1, 86400);
    optionalNumber(behavior, "limitSessions", "maxSessions", "连接会话上限", 1, 16);
    optionalNumber(behavior, "overrideIdleTimeout", "idleSessionTimeoutMinutes", "空闲会话释放（分钟，0=关闭）", 0, 240);
    check(behavior, "autoConnect", "自动连接");
    check(behavior, "compression", "使用压缩");
    check(behavior, "useSocket", "使用 Socket 文件");
    file(behavior, "socket", "Socket 文件");

    select(advancedForm, "charset", "客户端字符集", {"utf8mb4"}, true);
    auto* clientTextEncodingPicker = select(advancedForm, "clientTextEncoding", "文本解码覆盖", {"自动（跟随字符集）", "GBK", "GB18030", "UTF-8", "BIG5", "LATIN1"}, true);
    clientTextEncodingPicker->setItemData(0, QStringLiteral("__auto__"), Qt::UserRole);
    clientTextEncodingPicker->setToolTip("当 MySQL 列（如 latin1 列）实际存储 GBK/GB18030 字节时，覆盖客户端文本读取解码编码。");
    check(advancedForm, "restrictDdl", "禁止执行 DDL 语句")
        ->setToolTip("在此连接上阻止执行 CREATE / ALTER / DROP / TRUNCATE / RENAME 语句。");
    auto* catalogLimit = number(advancedForm, "catalogObjectLimit", "单目录对象读取上限", 0, 50000);
    catalogLimit->setSpecialValueText("跟随全局");
    catalogLimit->setToolTip("0 表示使用首选项中导航树全局上限；否则设为 100 至 50,000 条。");
    auto* catalogLoadModePicker = select(advancedForm, "catalogLoadMode", "对象加载模式",
        {"自动感知（推荐）", "标准模式（全量实时）", "大库模式（轻量与缓存）"});
    catalogLoadModePicker->setItemData(0, QStringLiteral("auto"), Qt::UserRole);
    catalogLoadModePicker->setItemData(1, QStringLiteral("standard"), Qt::UserRole);
    catalogLoadModePicker->setItemData(2, QStringLiteral("large"), Qt::UserRole);
    catalogLoadModePicker->setToolTip("自动感知会在正常库保留全量信息，仅对实测较慢或对象极多的库自动启用轻量加载与缓存。");
    file(advancedForm, "jdbcDriverJar", "JDBC 驱动 JAR")->setPlaceholderText("选择数据库官方 JDBC JAR");
    file(advancedForm, "oracleClient", "Oracle 客户端", true);
    file(advancedForm, "oracleConfig", "TNS 配置目录", true);
    auto* sqlitePanel = new SqliteConnectionPanel(advancedPage);
    sqlitePanel->onChanged = [this] { notify(); };
    sqlitePanel_ = sqlitePanel;
    advancedForm->addRow(sqlitePanel_);
    auto* duckDbPanel = new DuckDbConnectionPanel(advancedPage);
    duckDbPanel->onChanged = [this] { notify(); };
    duckDbPanel_ = duckDbPanel;
    advancedForm->addRow(duckDbPanel_);
    auto* sqlServerModePicker = select(advancedForm, "sqlServerDriverMode", "SQL Server 驱动模式",
        {"自动（优先免客户端 JDBC / 已装 ODBC）", "免客户端模式 (JDBC Thin)", "本地 ODBC 模式 (msodbcsql)"});
    sqlServerModePicker->setToolTip("自动模式会在安装 mssql-jdbc 或本机未装 ODBC 时自动使用免客户端 JDBC Thin，无需单独安装系统 ODBC 驱动。");
    connect(sqlServerModePicker, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        updateDriverModeRows();
        notify();
    });
    select(advancedForm,"sqlServerOdbcDriver","SQL Server ODBC 驱动",{"自动（优先 18）","Microsoft ODBC 18","Microsoft ODBC 17"})
        ->setToolTip("选择本机安装的驱动。旧服务器的 TLS 能力取决于系统和服务器补丁。");
    select(advancedForm,"sqlServerAuthMode","SQL Server 认证",{
        "SQL 账号密码",
        "Windows 集成认证 (SSPI / NTLM)",
        "Azure Entra ID 密码",
        "Azure Entra ID 交互登录",
        "Azure Entra ID 默认凭据"})
        ->setToolTip("选择 SQL Server 登录认证方式；Windows 集成认证或交互式/默认 Entra ID 无需本地保存密码。");
    select(advancedForm, "snowflakeAuthMode", "Snowflake 认证", {
        "密码认证",
        "浏览器 SSO (externalbrowser)",
        "密钥对 (Key Pair)"})
        ->setToolTip("选择 Snowflake 认证方式；浏览器 SSO 无需本地密码，密钥对认证需指定 PEM/P8 私钥文件。");
    file(advancedForm, "snowflakePrivateKeyFile", "Snowflake 私钥文件", false, {}, true)->setPlaceholderText("选择 RSA PKCS#8 PEM 或 P8 私钥文件");
    file(advancedForm,"cacheJava","Caché 运行时")->setPlaceholderText("可选，选择 Java 17 的 bin/java");
    auto* atelier=number(advancedForm,"atelierPort","Atelier 源码 API 端口",0,65535);
    atelier->setSpecialValueText("关闭");
    atelier->setToolTip("使用当前连接主机、Namespace 和凭据访问 Web Gateway。Caché 通过此端口保存并编译对象源码。");
    check(advancedForm,"atelierTls","Atelier 使用 HTTPS（验证证书）")
        ->setToolTip("远程连接需要 HTTPS 或 SSH 隧道。本机可使用 HTTP。");
    input(advancedForm,"jdbcDriverClass","JDBC 驱动类");
    input(advancedForm,"jdbcConnectionUrl","JDBC URL")->setToolTip("按厂商说明配置地址和 TLS。账号、密码和令牌请填写在凭据栏。");
    input(advancedForm,"hiveHttpPath","Thrift HTTP 路径")->setPlaceholderText("留空使用 binary，HTTP 默认路径为 cliservice");
    input(advancedForm,"hivePrincipal","Kerberos 服务主体")->setPlaceholderText("可选，例如 hive/server.example.com@EXAMPLE.COM");
    file(advancedForm,"hiveJava","Kerberos 使用的 Java 17")->setPlaceholderText("选择 Java 17 的 bin/java");
    file(advancedForm,"hiveKrb5Config","Kerberos 配置")->setPlaceholderText("留空使用系统 krb5.conf");
    input(advancedForm,"databendWarehouse","Warehouse");
    input(advancedForm,"bigQueryLocation","作业区域")->setPlaceholderText("例如 US 或 europe-west1");
    input(advancedForm,"bigQueryMaxBilled","扫描预算（字节）")->setPlaceholderText("留空使用项目默认限制");
    input(advancedForm,"cnosTenant","CnosDB 租户")->setPlaceholderText("cnosdb");
    file(advancedForm,"tdWsLibrary","TDengine 客户端库")->setPlaceholderText("libtaosws（6041）或 libtaos（6030）");
    select(advancedForm,"iotdbModel","IoTDB 数据模型",{"树模型","表模型"},false);
    select(advancedForm,"cassandraConsistency","CQL 一致性级别",{"LOCAL_ONE","ONE","TWO","THREE","QUORUM","ALL","LOCAL_QUORUM","EACH_QUORUM","SERIAL","LOCAL_SERIAL","ANY"},false);
    input(advancedForm,"cassandraContactPoints","Cassandra 附加节点")->setPlaceholderText("host2,host3（逗号分隔，留空仅用主地址）");
    input(advancedForm,"cassandraLocalDc","Cassandra LocalDC")->setPlaceholderText("例如 datacenter1");
    file(advancedForm,"cassandraSecureBundle","Cassandra 安全连接包")->setPlaceholderText("secure-connect-*.zip（Astra DB 云端连接包）");
    {
        auto* roleSel = select(advancedForm, "gaussTargetServerType", "集群目标节点", {
            "默认（驱动自动）", "仅主节点 (master)", "优先备节点 (preferSlave)", "仅备节点 (slave)", "任意节点 (any)"}, false);
        const QStringList roleData{QString{}, QStringLiteral("master"), QStringLiteral("preferSlave"), QStringLiteral("slave"), QStringLiteral("any")};
        for (int i = 0; i < int(roleData.size()) && i < roleSel->count(); ++i)
            roleSel->setItemData(i, roleData.at(i));
        roleSel->setToolTip("映射 JDBC targetServerType 参数，控制多节点连接路由到主节点或备节点。");

        auto* balSel = select(advancedForm, "gaussAutoBalance", "负载均衡策略", {
            "关闭", "轮询 (roundrobin)", "最少连接 (leastconn)", "优先级轮询 (priorityroundrobin)"}, false);
        const QStringList balData{QString{}, QStringLiteral("roundrobin"), QStringLiteral("leastconn"), QStringLiteral("priorityroundrobin")};
        for (int i = 0; i < int(balData.size()) && i < balSel->count(); ++i)
            balSel->setItemData(i, balData.at(i));
        balSel->setToolTip("映射 JDBC autoBalance 参数，在多节点集群间分配连接。");

        auto* recheck = number(advancedForm, "gaussHostRecheckSeconds", "节点角色重检间隔（秒）", 0, 300);
        recheck->setSpecialValueText("默认 (10s)");
        recheck->setToolTip("映射 JDBC hostRecheckSeconds 参数。主备切换场景建议设置为 2 秒。");
    }
    clusterOptions_ = std::make_unique<quesail::ui::ConnectionClusterOptionsHelper>(advancedForm, [this] { notify(); });
    select(advancedForm,"kafkaSasl","SASL 机制",{"PLAIN","SCRAM-SHA-256","SCRAM-SHA-512"},false);
    input(sessionForm, "applicationName", "应用名称");
    initialSql_ = new SqlEditor;
    initialSql_->setSqlToolsEnabled(false, false);
    initialSql_->setObjectName("connectionInitialSql");
    initialSql_->setFixedHeight(82);
    initialSql_->setPlaceholderText("建立连接后执行的 SQL");
    sessionForm->addRow("初始查询", initialSql_);
    connect(initialSql_, &QPlainTextEdit::textChanged, this, [this] { notify(); });
    extraOptions_ = new MultiLineInput;
    extraOptions_->setObjectName("connection_extraOptions");
    extraOptions_->setAccessibleName("附加连接选项");
    extraOptions_->setFixedHeight(72);
    extraOptions_->setPlaceholderText("每行一个 key=value，例如：\nstatement_timeout=30000\nsearch_path=public");
    extraOptions_->setToolTip("附加到驱动或会话的连接参数（每行 key=value）。请勿在此填写密码或密钥。");
    sessionForm->addRow("附加连接选项", extraOptions_);
    connect(extraOptions_, &QPlainTextEdit::textChanged, this, [this] {
        syncJdbcTableFromExtraOptions();
        notify();
    });

    jdbcPropsRow_ = new QWidget;
    auto *jdbcPropsLayout = new QVBoxLayout(jdbcPropsRow_);
    jdbcPropsLayout->setContentsMargins(0, 0, 0, 0);
    jdbcPropsLayout->setSpacing(6);
    jdbcPropsTable_ = new QTableWidget(0, 2, jdbcPropsRow_);
    jdbcPropsTable_->setObjectName("connection_jdbcPropertiesTable");
    jdbcPropsTable_->setAccessibleName("JDBC 驱动属性");
    jdbcPropsTable_->setHorizontalHeaderLabels({QStringLiteral("属性名"), QStringLiteral("属性值")});
    jdbcPropsTable_->verticalHeader()->setVisible(false);
    jdbcPropsTable_->horizontalHeader()->setStretchLastSection(true);
    jdbcPropsTable_->setColumnWidth(0, 180);
    jdbcPropsTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    jdbcPropsTable_->setSelectionMode(QAbstractItemView::SingleSelection);
    jdbcPropsTable_->setFixedHeight(112);
    jdbcPropsLayout->addWidget(jdbcPropsTable_);
    auto *jdbcPropsBtns = new QHBoxLayout;
    jdbcPropsBtns->setContentsMargins(0, 0, 0, 0);
    jdbcPropsBtns->setSpacing(6);
    auto *addPropBtn = new PushButton(QStringLiteral("添加属性"));
    addPropBtn->setObjectName("connection_jdbcPropAdd");
    auto *removePropBtn = new PushButton(QStringLiteral("删除属性"));
    removePropBtn->setObjectName("connection_jdbcPropRemove");
    jdbcPropsBtns->addWidget(addPropBtn);
    jdbcPropsBtns->addWidget(removePropBtn);
    jdbcPropsBtns->addStretch();
    jdbcPropsLayout->addLayout(jdbcPropsBtns);
    advancedForm->addRow("JDBC 驱动属性", jdbcPropsRow_);
    rows_["jdbcProperties"] = jdbcPropsRow_;
    connect(addPropBtn, &QPushButton::clicked, this, [this] {
        syncingJdbcProps_ = true;
        const int row = jdbcPropsTable_->rowCount();
        jdbcPropsTable_->insertRow(row);
        jdbcPropsTable_->setItem(row, 0, new QTableWidgetItem);
        jdbcPropsTable_->setItem(row, 1, new QTableWidgetItem);
        jdbcPropsTable_->setCurrentCell(row, 0);
        syncingJdbcProps_ = false;
    });
    connect(removePropBtn, &QPushButton::clicked, this, [this] {
        const int row = jdbcPropsTable_->currentRow();
        if (row < 0)
            return;
        jdbcPropsTable_->removeRow(row);
        syncExtraOptionsFromJdbcTable();
        notify();
    });
    connect(jdbcPropsTable_, &QTableWidget::cellChanged, this, [this](int, int) {
        if (syncingJdbcProps_)
            return;
        syncExtraOptionsFromJdbcTable();
        notify();
    });

    QVBoxLayout* sslColumn;
    sslPage = page(sslColumn, parent);
    auto* ssl = sslForm_ = section(sslColumn, "传输加密", "shield-check");
    tls = check(ssl, "useTls", "使用 SSL");
    select(ssl, "sslVerification", "服务器验证", {"加密连接", "验证 CA 证书", "验证 CA 和服务器主机名"});
    file(ssl, "sslCA", "CA 证书", false, {}, true);
    file(ssl, "sslCertificate", "客户端证书", false, {}, true);
    file(ssl, "sslKey", "客户端密钥", false, {}, true);
    input(ssl, "sslServerName", "服务器主机名")->setPlaceholderText("默认使用数据库主机名");
    input(ssl, "sslCiphers", "TLS 密码套件")->setToolTip("例如 ECDHE-RSA-AES256-GCM-SHA384");
    auto* tlsVersions = select(ssl, "tlsVersions", "TLS 版本", {});
    tlsVersions->addItem("默认（由驱动协商）", QString{});
    tlsVersions->addItem("TLS 1.2 或 1.3", "TLSv1.2,TLSv1.3");
    tlsVersions->addItem("仅 TLS 1.2", "TLSv1.2");
    tlsVersions->addItem("仅 TLS 1.3", "TLSv1.3");
    tlsVersions->setToolTip("默认使用当前数据库驱动的 TLS 协商设置");
    file(ssl, "oracleWallet", "Oracle 钱包目录", true);
    input(ssl, "oracleServerDN", "服务器证书 DN");
    file(ssl, "damengKeystoreDirectory", "证书目录", true)->setPlaceholderText("包含 .keystore 的目录");
    input(ssl, "damengKeystorePassword", "密钥库密码", true)->setPlaceholderText("留空使用达梦默认密码");
    input(ssl, "damengKeystoreSecretUri", "密钥库密码引用")->setPlaceholderText(QStringLiteral("vault://kv/data/dameng#keystore_password"));
    check(ssl, "saveDamengKeystorePassword", "记住密钥库密码（本机加密）");
    auto* damengTlsHelp = new QLabel("达梦服务器需启用认证并加密的 SSL 模式（ENABLE_ENCRYPT 为 1 或 5）。SSL 可以和 SSH 隧道一起使用。");
    damengTlsHelp->setWordWrap(true);
    damengTlsHelp->setObjectName("connectionHint");
    ssl->addRow(damengTlsHelp);
    rows_["damengTlsHelp"] = damengTlsHelp;
    auto* sslTestRow = new QWidget(sslPage);
    auto* sslTestLayout = new QHBoxLayout(sslTestRow);
    sslTestLayout->setContentsMargins(0, 4, 0, 0);
    sslTestLayout->setSpacing(10);
    testSslBtn_ = new PushButton(quesail::trText(QStringLiteral("测试 SSL 连接")), sslTestRow);
    testSslBtn_->setObjectName(QStringLiteral("testSslConnection"));
    buttonIcon(testSslBtn_, "shield-check");
    sslTestResult_ = new QLabel(sslTestRow);
    sslTestResult_->setObjectName(QStringLiteral("sslTestResult"));
    sslTestResult_->setProperty("i18nSkip", true);
    sslTestResult_->setTextFormat(Qt::PlainText);
    sslTestResult_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    sslTestResult_->setWordWrap(true);
    sslTestResult_->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    sslTestLayout->addWidget(testSslBtn_, 0, Qt::AlignVCenter);
    sslTestLayout->addWidget(sslTestResult_, 1);
    ssl->addRow(QString{}, sslTestRow);
    connect(testSslBtn_, &QPushButton::clicked, this, [this] {
        if (testSslRequested) testSslRequested();
        if (testTransportRequested) testTransportRequested(quesail::TransportTestKind::Ssl);
    });

    QVBoxLayout* sshColumn;
    sshPage = page(sshColumn, parent);
    auto* ssh = sshForm = section(sshColumn, "SSH 隧道", "terminal");
    sshHeading_ = ssh->parentWidget()->findChild<QLabel*>("connectionSectionTitle");
    auto* auth = sshAuthForm_ = section(sshColumn, "身份验证与主机密钥", "key-round");
    auto* session = sshSessionForm_ = section(sshColumn, "会话与登录命令", "sliders-horizontal");
    check(ssh, "useSsh", "使用 SSH 隧道");
    auto* host = input(ssh, "sshHost", "主机");
    host->setPlaceholderText("主机名或 IP 地址");
    host->setAccessibleName("SSH 主机");
    auto* port = number(ssh, "sshPort", "端口", 1, 65535);
    port->setAccessibleName("SSH 端口");
    port->setFixedWidth(106);
    for (auto* field : {static_cast<QWidget*>(host), static_cast<QWidget*>(port)}) {
        auto row = ssh->takeRow(field);
        delete row.labelItem->widget();
        delete row.labelItem;
        delete row.fieldItem;
    }
    auto* endpoint = new QWidget;
    auto* address = inlineRow(endpoint);
    address->addWidget(host, 1);
    address->addWidget(port);
    ssh->addRow("主机与端口", endpoint);
    input(ssh, "sshUser", "用户名");
    auto *override = check(session, "sshOverrideDefaults", "使用此连接自己的会话设置");
    number(session, "sshTimeout", "连接超时（秒）", 1, 60);
    number(session, "sshOperationTimeout", "操作超时（秒）", 1, 300);
    number(session, "sshKeepAlive", "保活间隔（秒）", 0, 3600)->setSpecialValueText("关闭");
    check(session, "sshCompression", "启用 SSH 压缩");
    check(session, "sshX11Forwarding", "启用 X11 图形转发");
    check(session, "sshX11SingleConnection", "X11 单次连接限制");
    number(session, "sshX11Screen", "X11 屏幕号", 0, 64);
    input(session, "sshX11Display", "本地 DISPLAY")->setPlaceholderText("默认读取环境变量 DISPLAY");
    connect(override, &QCheckBox::toggled, this, [this](bool checked) {
        if (!checked) showSshSessionOptions(sshDefaults_);
    });
    check(session, "sshRunStartupCommand", "首次打开会话时执行登录后命令");
    sshStartup_ = new QPlainTextEdit;
    sshStartup_->setObjectName("connection_sshStartupCommand");
    sshStartup_->setFixedHeight(72);
    sshStartup_->setPlaceholderText(QStringLiteral("例如 cd /var/log"));
    sshStartup_->setToolTip("在远端 POSIX Shell 中执行，之后进入交互终端。请勿在命令中填写密码或令牌。");
    session->addRow("登录后命令", sshStartup_);
    connect(sshStartup_, &QPlainTextEdit::textChanged, this, [this] { notify(); });
    connect(text_["sshHost"], &QLineEdit::textEdited, this, [this] { resetHostKey(); });
    connect(number_["sshPort"], QOverload<int>::of(&QSpinBox::valueChanged), this, [this] { resetHostKey(); });
    select(auth, "sshAuthentication", "验证方法", {"密码", "公钥", "密码和公钥", "SSH Agent"});
    input(auth, "sshPassword", "密码", true);
    input(auth, "sshPasswordSecretUri", "密码密钥引用")->setPlaceholderText(QStringLiteral("vault://kv/data/ssh#password"));
    check(auth, "saveSshPassword", "保存密码");
    file(auth, "sshKey", "私钥", false, QDir::home().filePath(".ssh"), true)
        ->setPlaceholderText(QStringLiteral("例如 ~/.ssh/id_ed25519"));
    auto *keys = new Button("SSH 密钥管理", "connection_sshKeyManager", QuickActionIcon::Key);
    rows_["sshKey"]->layout()->addWidget(keys);
    connect(keys, &Button::clicked, this, [this] {
        const auto path = chooseSshKey(rows_["sshKey"], text_["sshKey"]->text());
        if (path.isEmpty() || path == text_["sshKey"]->text()) return;
        text_["sshPassphrase"]->clear();
        check_["saveSshPassphrase"]->setChecked(false);
        text_["sshKey"]->setText(path);
    });
    input(auth, "sshPassphrase", "密钥密码", true);
    input(auth, "sshPassphraseSecretUri", "密钥密码引用")->setPlaceholderText(QStringLiteral("vault://kv/data/ssh#passphrase"));
    check(auth, "saveSshPassphrase", "保存密钥密码");
    file(auth, "knownHosts", "known_hosts 文件", false, QDir::home().filePath(".ssh"), true)
        ->setPlaceholderText("默认 ~/.ssh/known_hosts");
    auto* clearKey = new PushButton("清除已保存的主机密钥");
    clearKey->setObjectName("clearSshHostKey");
    buttonIcon(clearKey, "key-round");
    auth->addRow(QString{}, clearKey);
    connect(clearKey, &QPushButton::clicked, this, [this] { resetHostKey(); });
    auto* sshTestRow = new QWidget(sshPage);
    auto* sshTestLayout = new QHBoxLayout(sshTestRow);
    sshTestLayout->setContentsMargins(0, 4, 0, 0);
    sshTestLayout->setSpacing(10);
    testSshBtn_ = new PushButton(quesail::trText(QStringLiteral("测试 SSH 连接")), sshTestRow);
    testSshBtn_->setObjectName(QStringLiteral("testSshConnection"));
    buttonIcon(testSshBtn_, "terminal");
    sshTestResult_ = new QLabel(sshTestRow);
    sshTestResult_->setObjectName(QStringLiteral("sshTestResult"));
    sshTestResult_->setProperty("i18nSkip", true);
    sshTestResult_->setTextFormat(Qt::PlainText);
    sshTestResult_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    sshTestResult_->setWordWrap(true);
    sshTestResult_->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    sshTestLayout->addWidget(testSshBtn_, 0, Qt::AlignVCenter);
    sshTestLayout->addWidget(sshTestResult_, 1);
    auth->addRow(QString{}, sshTestRow);
    connect(testSshBtn_, &QPushButton::clicked, this, [this] {
        if (testSshRequested) testSshRequested();
        if (testTransportRequested) testTransportRequested(quesail::TransportTestKind::Ssh);
    });

    QVBoxLayout* httpColumn;
    httpPage = page(httpColumn, parent);
    auto* http = section(httpColumn, "HTTP 隧道", "globe");
    auto* proxy = section(httpColumn, "HTTP 代理", "network");
    check(http, "useHttp", "使用 HTTP 隧道");
    input(http, "httpUrl", "隧道网址")->setPlaceholderText("https://example.com/quesail-tunnel.php");
    check(http, "httpAuthentication", "使用验证");
    input(http, "httpUser", "用户名");
    input(http, "httpPassword", "密码", true);
    check(http, "saveHttpPassword", "保存密码");
    check(http, "httpBase64", "用 base64 编码传出查询");
    input(advancedForm,"serviceBusToken","Service Bus 数据令牌",true)
        ->setToolTip("使用面向 https://servicebus.azure.net/ 的 Entra 访问令牌。ARM 令牌用于目录。");
    check(advancedForm,"saveServiceBusToken","记住数据令牌（本机加密）");
    auto* script = new PushButton("导出隧道脚本");
    script->setObjectName("exportHttpTunnelScript");
    buttonIcon(script, "file-code");
    http->addRow(QString{}, script);
    auto makeInlineTestRow = [](QWidget* hostPage, QFormLayout* form,
                                const QString& btnText, const QString& btnName,
                                const char* iconName, const QString& labelName,
                                PushButton** btnOut, QLabel** labelOut,
                                std::function<void()> onClick) {
        auto* row = new QWidget(hostPage);
        auto* lay = new QHBoxLayout(row);
        lay->setContentsMargins(0, 4, 0, 0);
        lay->setSpacing(10);
        auto* btn = new PushButton(quesail::trText(btnText), row);
        btn->setObjectName(btnName);
        buttonIcon(btn, iconName);
        auto* lbl = new QLabel(row);
        lbl->setObjectName(labelName);
        lbl->setProperty("i18nSkip", true);
        lbl->setTextFormat(Qt::PlainText);
        lbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
        lbl->setWordWrap(true);
        lbl->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        lay->addWidget(btn, 0, Qt::AlignVCenter);
        lay->addWidget(lbl, 1);
        form->addRow(QString{}, row);
        *btnOut = btn;
        *labelOut = lbl;
        QObject::connect(btn, &QPushButton::clicked, btn, std::move(onClick));
    };
    makeInlineTestRow(httpPage, http, QStringLiteral("测试 HTTP 隧道"),
                      QStringLiteral("testHttpTunnelConnection"), "globe",
                      QStringLiteral("httpTunnelTestResult"),
                      &testHttpTunnelBtn_, &httpTunnelTestResult_, [this] {
                          if (testHttpTunnelRequested) testHttpTunnelRequested();
                          if (testTransportRequested) testTransportRequested(quesail::TransportTestKind::HttpTunnel);
                      });
    auto* bridgeHelp = new QLabel("将脚本上传到启用 PDO 的 PHP 8+ 服务器，并配置 QUESAIL_TUNNEL_USER、QUESAIL_TUNNEL_PASSWORD、QUESAIL_DB_HOSTS。交互式事务和表设计请使用直连或 SSH。");
    bridgeHelp->setWordWrap(true);
    bridgeHelp->setObjectName("connectionHint");
    http->addRow(bridgeHelp);
    connect(script, &QPushButton::clicked, this, [this, parent] {
        const auto path = chooseExportFile(parent, "导出 Quesail HTTP 隧道脚本",
            outputContext ? outputContext() : ExportContext{}, "HTTP隧道脚本", "PHP (*.php)");
        if (path.isEmpty()) return;
        try {
            QSaveFile file(path);
            const auto bytes = quesail::httpTunnelScript();
            if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
                throw std::runtime_error("无法保存隧道脚本");
        } catch (const std::exception& error) {
            quesail::ui::MessageDialog::warning(parent, "导出失败", QString::fromUtf8(error.what()));
        }
    });
    check(proxy, "useProxy", "使用 HTTP 代理");
    input(proxy, "proxyHost", "代理主机");
    number(proxy, "proxyPort", "代理端口", 1, 65535);
    input(proxy, "proxyUser", "代理用户名");
    input(proxy, "proxyPassword", "代理密码", true);
    makeInlineTestRow(httpPage, proxy, QStringLiteral("测试 HTTP 代理"),
                      QStringLiteral("testHttpProxyConnection"), "network",
                      QStringLiteral("httpProxyTestResult"),
                      &testHttpProxyBtn_, &httpProxyTestResult_, [this] {
                          if (testHttpProxyRequested) testHttpProxyRequested();
                          if (testTransportRequested) testTransportRequested(quesail::TransportTestKind::HttpTunnelProxy);
                      });

    QVBoxLayout* proxyColumn;
    proxyPage = page(proxyColumn, parent);
    auto* netProxy = section(proxyColumn, "应用级网络代理", "network");
    select(netProxy, "netProxyType", "代理类型", {"不使用代理", "HTTP 代理", "SOCKS5 代理"});
    input(netProxy, "netProxyHost", "代理主机")->setPlaceholderText("例如 127.0.0.1 或 proxy.corp.local");
    number(netProxy, "netProxyPort", "代理端口", 1, 65535);
    input(netProxy, "netProxyUser", "用户名")->setPlaceholderText("可选");
    input(netProxy, "netProxyPassword", "密码", true)->setPlaceholderText("可选");
    check(netProxy, "saveNetProxyPassword", "记住代理密码（本机加密）");
    makeInlineTestRow(proxyPage, netProxy, QStringLiteral("测试代理连接"),
                      QStringLiteral("testNetProxyConnection"), "network",
                      QStringLiteral("netProxyTestResult"),
                      &testNetProxyBtn_, &netProxyTestResult_, [this] {
                          if (testNetProxyRequested) testNetProxyRequested();
                          if (testTransportRequested) testTransportRequested(quesail::TransportTestKind::NetworkProxy);
                      });
    auto* netProxyHelp = new QLabel("用于 HTTP 服务和 JDBC 驱动连接代理。开启 SSH 隧道或 HTTP 隧道时将禁用此代理。");
    netProxyHelp->setWordWrap(true);
    netProxyHelp->setObjectName("connectionHint");
    netProxy->addRow(netProxyHelp);

    QVBoxLayout* notesColumn;
    notesPage = page(notesColumn, parent);
    notesColumn->setAlignment({});
    auto* notesForm = section(notesColumn, "连接备注", "sticky-note");
    notes_ = new MultiLineInput;
    notes_->setObjectName("connectionNotes");
    notes_->setAccessibleName("连接备注");
    notes_->setPlaceholderText("记录用途、环境或维护人。请勿填写密码。");
    notes_->setMinimumHeight(270);
    notesForm->addRow(notes_);
    connect(notes_, &QPlainTextEdit::textChanged, this, [this] { notify(); });
    savePassword=new quesail::ui::CheckBox("记住密码（本机加密）");savePassword->setObjectName("saveConnectionPassword");savePassword->setEnabled(quesail::localSecretStoreAvailable());watch(savePassword);

    oracleDriverMode=new quesail::ui::Select(parent);oracleDriverMode->setObjectName("oracleDriverMode");oracleDriverMode->addItems({"免客户端模式 (JDBC Thin)","本地客户端模式 (OCI / Instant Client)"});
    oracleDriverMode->setToolTip("免客户端模式使用 Oracle 官方 ojdbc11 Thin 协议，无需安装 Oracle Instant Client；本地客户端模式使用本机 Instant Client (OCI)。");
    watch(oracleDriverMode);
    connect(oracleDriverMode, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        updateDriverModeRows();
        notify();
    });
    oracleAddress=new quesail::ui::Select;oracleAddress->setObjectName("oracleAddressKind");oracleAddress->addItems({"基本","TNS"});watch(oracleAddress);
    oracleRole=new quesail::ui::Select;oracleRole->setObjectName("oracleRole");oracleRole->addItems({"默认","SYSDBA","SYSOPER"});watch(oracleRole);
    externalAuthentication=new quesail::ui::CheckBox("操作系统验证");externalAuthentication->setObjectName("oracleExternalAuthentication");watch(externalAuthentication);
    serviceName=new QRadioButton("服务名称");sid=new QRadioButton("SID");serviceName->setChecked(true);connect(serviceName,&QRadioButton::toggled,this,[this]{notify();});
    connect(check_["useSsh"],&QCheckBox::toggled,this,[this](bool enabled){if(enabled)check_["useHttp"]->setChecked(false);});connect(check_["useHttp"],&QCheckBox::toggled,this,[this](bool enabled){if(enabled)check_["useSsh"]->setChecked(false);});
}
ConnectionOptionsEditor::~ConnectionOptionsEditor() = default;
void ConnectionOptionsEditor::resetHostKey(){hostKey.clear();notify();}
void ConnectionOptionsEditor::setSshDefaults(const quesail::SshSessionOptions &options) {
    sshDefaults_ = options;
    if (!check_["sshOverrideDefaults"]->isChecked()) showSshSessionOptions(options);
}
void ConnectionOptionsEditor::showSshSessionOptions(const quesail::SshSessionOptions &options) {
    number_["sshTimeout"]->setValue(options.connectTimeout);
    number_["sshOperationTimeout"]->setValue(options.operationTimeout);
    number_["sshKeepAlive"]->setValue(options.keepAliveSeconds);
    check_["sshCompression"]->setChecked(options.compression);
}
void ConnectionOptionsEditor::setProfile(const quesail::ConnectionProfile& p){
    text_["jdbcDriverJar"]->setText(p.jdbcDriverJar);
    if (jdbcPropsTable_) {
        syncingJdbcProps_ = true;
        jdbcPropsTable_->setRowCount(0);
        syncingJdbcProps_ = false;
    }
    text_["jdbcDriverClass"]->setText(p.jdbcDriverClass);
    text_["jdbcConnectionUrl"]->setText(p.jdbcConnectionUrl);
    text_["cacheJava"]->setText(p.cacheJava);
    number_["atelierPort"]->setValue(p.interSystemsAtelierPort);
    check_["atelierTls"]->setChecked(p.interSystemsAtelierTls);
    text_["hiveHttpPath"]->setText(p.hiveHttpPath);
    text_["hivePrincipal"]->setText(p.hivePrincipal);
    text_["hiveJava"]->setText(p.hiveJava);
    text_["hiveKrb5Config"]->setText(p.hiveKrb5Config);
    select_["iotdbModel"]->setCurrentIndex(p.iotdbTable?1:0);
    select_["cassandraConsistency"]->setCurrentText(p.cassandraConsistency.isEmpty()?"LOCAL_ONE":p.cassandraConsistency);
    text_["cassandraContactPoints"]->setText(p.cassandraContactPoints);
    text_["cassandraLocalDc"]->setText(p.cassandraLocalDc);
    text_["cassandraSecureBundle"]->setText(p.cassandraSecureBundle);
    select_["sqlServerDriverMode"]->setCurrentIndex(int(p.advanced.sqlServerDriverMode));
    if (!quesail::jdbcBridgeSupported()) {
        if (auto* model = qobject_cast<QStandardItemModel*>(select_["sqlServerDriverMode"]->model())) {
            if (auto* thinItem = model->item(int(quesail::SqlServerDriverMode::JdbcThin)))
                thinItem->setEnabled(false);
        }
        if (select_["sqlServerDriverMode"]->currentIndex() == int(quesail::SqlServerDriverMode::JdbcThin))
            select_["sqlServerDriverMode"]->setCurrentIndex(int(quesail::SqlServerDriverMode::Odbc));
    }
    select_["sqlServerOdbcDriver"]->setCurrentIndex(int(p.advanced.sqlServerOdbcDriver));
    select_["sqlServerAuthMode"]->setCurrentIndex(int(p.advanced.sqlServerAuthMode));
    select_["snowflakeAuthMode"]->setCurrentIndex(int(p.advanced.snowflakeAuthMode));
    text_["snowflakePrivateKeyFile"]->setText(p.advanced.snowflakePrivateKeyFile);
    kind_=p.driver;const auto& a=p.advanced;const auto& s=p.ssl;const auto& t=p.ssh;const auto& h=p.http;
    number_["connectTimeout"]->setValue(a.connectTimeout);number_["readTimeout"]->setValue(qMax(1,a.readTimeout));number_["writeTimeout"]->setValue(qMax(1,a.writeTimeout));number_["keepAliveSeconds"]->setValue(a.keepAliveSeconds);number_["maxSessions"]->setValue(qMax(1,a.maxSessions));number_["idleSessionTimeoutMinutes"]->setValue(a.idleSessionTimeoutMinutes>=0?a.idleSessionTimeoutMinutes:15);
    check_["keepAlive"]->setChecked(a.keepAlive);check_["readTimeoutEnabled"]->setChecked(a.readTimeout>0);check_["writeTimeoutEnabled"]->setChecked(a.writeTimeout>0);check_["compression"]->setChecked(a.compression);check_["autoConnect"]->setChecked(a.autoConnect);check_["limitSessions"]->setChecked(a.maxSessions>0);check_["overrideIdleTimeout"]->setChecked(a.idleSessionTimeoutMinutes>=0);check_["useSocket"]->setChecked(!a.socketFile.isEmpty());text_["socket"]->setText(a.socketFile);text_["applicationName"]->setText(a.applicationName);initialSql_->setPlainText(a.initialSql);extraOptions_->setPlainText(a.extraOptions);
    {
        const auto parsedProps = parseJdbcDriverProperties(a.extraOptions);
        QString targetType, autoBal;
        int recheckSec = 0;
        for (const auto& kv : parsedProps) {
            const QString k = kv.first.trimmed();
            if (k.compare(QLatin1String("targetServerType"), Qt::CaseInsensitive) == 0) targetType = kv.second.trimmed();
            else if (k.compare(QLatin1String("autoBalance"), Qt::CaseInsensitive) == 0) autoBal = kv.second.trimmed();
            else if (k.compare(QLatin1String("hostRecheckSeconds"), Qt::CaseInsensitive) == 0) recheckSec = qBound(0, kv.second.trimmed().toInt(), 300);
        }
        auto* roleSel = select_["gaussTargetServerType"];
        auto* balSel = select_["gaussAutoBalance"];
        auto* recheck = number_["gaussHostRecheckSeconds"];
        const QSignalBlocker b1(roleSel), b2(balSel), b3(recheck);
        roleSel->setCurrentIndex(qMax(0, roleSel->findData(targetType)));
        balSel->setCurrentIndex(qMax(0, balSel->findData(autoBal)));
        recheck->setValue(recheckSec);
        if (clusterOptions_)
            clusterOptions_->loadFromExtraOptions(parsedProps);
    }
    updateKind(p.driver);select_["charset"]->setCurrentText(quesail::connectionCharset(p));
    {
        auto* enc = select_["clientTextEncoding"];
        const QString saved = a.clientTextEncoding.trimmed();
        if (saved.isEmpty())
            enc->setCurrentIndex(0);
        else
            enc->setCurrentText(saved);
    }
    check_["restrictDdl"]->setChecked(a.restrictDdl);
    number_["catalogObjectLimit"]->setValue(a.catalogObjectLimit <= 0 ? 0 : qBound(100, a.catalogObjectLimit, 50000));
    if (auto* modePicker = select_.value("catalogLoadMode")) {
        const int idx = modePicker->findData(quesail::catalogLoadModeKey(a.catalogLoadMode), Qt::UserRole);
        modePicker->setCurrentIndex(idx >= 0 ? idx : 0);
    }
    text_["databendWarehouse"]->setText(p.databendWarehouse);
    text_["bigQueryLocation"]->setText(p.bigQueryLocation);
    text_["bigQueryMaxBilled"]->setText(p.bigQueryMaxBilled);
    text_["cnosTenant"]->setText(p.cnosTenant);
    text_["tdWsLibrary"]->setText(p.tdWsLibrary);
    select_["kafkaSasl"]->setCurrentText(p.kafkaSasl.isEmpty()?"PLAIN":p.kafkaSasl);
    tls->setChecked(p.tls);select_["sslVerification"]->setCurrentIndex(int(s.verification));text_["sslKey"]->setText(s.keyFile);text_["sslCertificate"]->setText(s.certificateFile);text_["sslCA"]->setText(s.caFile);text_["sslServerName"]->setText(s.serverName);text_["sslCiphers"]->setText(s.ciphers);text_["oracleWallet"]->setText(s.walletDirectory);text_["oracleServerDN"]->setText(s.serverDN);
    auto* tlsVersions = select_["tlsVersions"];
    const auto priorCustom = tlsVersions->findData(true, Qt::UserRole + 1);
    if (priorCustom >= 0)
        tlsVersions->removeItem(priorCustom);
    const auto savedVersions = s.tlsVersions.trimmed();
    int versionIndex = savedVersions.isEmpty() ? 0 : tlsVersions->findData(savedVersions);
    if (versionIndex < 0) {
        versionIndex = tlsVersions->count();
        tlsVersions->addItem(savedVersions, savedVersions);
        tlsVersions->setItemData(versionIndex, true, Qt::UserRole + 1);
    }
    tlsVersions->setCurrentIndex(versionIndex);
    text_["damengKeystoreDirectory"]->setText(s.damengKeystoreDirectory);
    text_["damengKeystorePassword"]->setText(s.damengKeystorePassword);
    text_["damengKeystoreSecretUri"]->setText(s.keystoreSecretUri);
    check_["saveDamengKeystorePassword"]->setChecked(s.saveDamengKeystorePassword && quesail::hasRememberedSecrets(p));
    check_["sshOverrideDefaults"]->setChecked(t.sessionOptions.has_value());
    showSshSessionOptions(t.sessionOptions.value_or(sshDefaults_));
    check_["sshX11Forwarding"]->setChecked(t.x11Forwarding);
    check_["sshX11SingleConnection"]->setChecked(t.x11SingleConnection);
    number_["sshX11Screen"]->setValue(qBound(0, t.x11Screen, 64));
    text_["sshX11Display"]->setText(t.x11Display);
    sshStartup_->setPlainText(t.startupCommand);
    check_["sshRunStartupCommand"]->setChecked(t.runStartupCommand);
    check_["useSsh"]->setChecked(t.enabled);text_["sshHost"]->setText(t.host);number_["sshPort"]->setValue(t.port);text_["sshUser"]->setText(t.user);select_["sshAuthentication"]->setCurrentIndex(int(t.authentication));text_["sshPassword"]->setText(t.password);text_["sshPasswordSecretUri"]->setText(t.passwordSecretUri);text_["sshKey"]->setText(t.keyFile);text_["sshPassphrase"]->setText(t.passphrase);text_["sshPassphraseSecretUri"]->setText(t.passphraseSecretUri);text_["knownHosts"]->setText(t.knownHostsFile);check_["saveSshPassword"]->setChecked(t.savePassword && quesail::hasRememberedSecrets(p));check_["saveSshPassphrase"]->setChecked(t.savePassphrase && quesail::hasRememberedSecrets(p));hostKey=t.hostKey;
    check_["useHttp"]->setChecked(h.enabled);text_["httpUrl"]->setText(h.url);check_["httpAuthentication"]->setChecked(h.authentication);text_["httpUser"]->setText(h.user);text_["httpPassword"]->setText(h.password);check_["saveHttpPassword"]->setChecked(h.savePassword && quesail::hasRememberedSecrets(p));check_["httpBase64"]->setChecked(h.base64);check_["useProxy"]->setChecked(h.proxyEnabled);text_["proxyHost"]->setText(h.proxyHost);number_["proxyPort"]->setValue(h.proxyPort);text_["proxyUser"]->setText(h.proxyUser);text_["proxyPassword"]->setText(h.proxyPassword);
    select_["netProxyType"]->setCurrentIndex(int(p.proxy.type));
    text_["netProxyHost"]->setText(p.proxy.host);
    number_["netProxyPort"]->setValue(p.proxy.port > 0 ? p.proxy.port : 8080);
    text_["netProxyUser"]->setText(p.proxy.user);
    text_["netProxyPassword"]->setText(p.proxy.password);
    check_["saveNetProxyPassword"]->setChecked(p.proxy.savePassword && quesail::hasRememberedSecrets(p));
    text_["serviceBusToken"]->setText(p.driver==K::ServiceBus?h.password:QString{});
    check_["saveServiceBusToken"]->setChecked(p.driver==K::ServiceBus && h.savePassword && quesail::hasRememberedSecrets(p));
    {
        const QSignalBlocker block(oracleDriverMode);
        const int targetMode = quesail::jdbcBridgeSupported() ? int(p.oracle.driverMode) : int(quesail::OracleDriverMode::Oci);
        oracleDriverMode->setCurrentIndex(targetMode);
        if (auto* model = qobject_cast<QStandardItemModel*>(oracleDriverMode->model())) {
            if (auto* thinItem = model->item(int(quesail::OracleDriverMode::Thin)))
                thinItem->setEnabled(quesail::jdbcBridgeSupported());
        }
    }
    oracleAddress->setCurrentIndex(p.oracle.addressKind==quesail::OracleAddressKind::TNS?1:0);serviceName->setChecked(p.oracle.addressKind!=quesail::OracleAddressKind::SID);sid->setChecked(p.oracle.addressKind==quesail::OracleAddressKind::SID);oracleRole->setCurrentIndex(int(p.oracle.role));externalAuthentication->setChecked(p.oracle.externalAuthentication);text_["oracleClient"]->setText(p.oracle.clientDirectory);text_["oracleConfig"]->setText(p.oracle.configDirectory);savePassword->setChecked(p.savePassword && quesail::hasRememberedSecrets(p));notes_->setPlainText(p.notes);if(auto* sp=static_cast<SqliteConnectionPanel*>(sqlitePanel_))sp->load(p.sqlite);if(auto* dp=static_cast<DuckDbConnectionPanel*>(duckDbPanel_))dp->load(p.duckdb);updateDriverModeRows();updateEnabled();
}
void ConnectionOptionsEditor::apply(quesail::ConnectionProfile& p)const {
    const bool supportsJdbc = quesail::usesJdbcDriver(kind_) ||
        (kind_ == K::Oracle && oracleDriverMode->currentIndex() == int(quesail::OracleDriverMode::Thin)) ||
        (kind_ == K::SQLServer && select_["sqlServerDriverMode"]->currentIndex() != int(quesail::SqlServerDriverMode::Odbc));
    p.jdbcDriverJar=supportsJdbc?text_["jdbcDriverJar"]->text().trimmed():QString{};
    p.jdbcDriverClass=quesail::isManualJdbc(kind_)?text_["jdbcDriverClass"]->text().trimmed():QString{};
    p.jdbcConnectionUrl=quesail::supportsDirectJdbcUrlMode(kind_)?text_["jdbcConnectionUrl"]->text().trimmed():QString{};
    p.cacheJava=kind_==K::Cache?text_["cacheJava"]->text().trimmed():QString{};
    p.interSystemsAtelierPort=quesail::isInterSystems(kind_)?number_["atelierPort"]->value():0;
    p.interSystemsAtelierTls=!quesail::isInterSystems(kind_) || check_["atelierTls"]->isChecked();
    p.bigQueryLocation=kind_==K::BigQuery?text_["bigQueryLocation"]->text().trimmed():QString{};
    p.bigQueryMaxBilled=kind_==K::BigQuery?text_["bigQueryMaxBilled"]->text().trimmed():QString{};
    p.hiveHttpPath=quesail::isHiveThrift(kind_)?text_["hiveHttpPath"]->text().trimmed():QString{};
    p.hivePrincipal=quesail::isHiveThrift(kind_)?text_["hivePrincipal"]->text().trimmed():QString{};
    p.hiveJava=quesail::isHiveThrift(kind_)?text_["hiveJava"]->text().trimmed():QString{};
    p.hiveKrb5Config=quesail::isHiveThrift(kind_)?text_["hiveKrb5Config"]->text().trimmed():QString{};
    p.iotdbTable=kind_==K::IoTDb && select_["iotdbModel"]->currentIndex()==1;
    p.cassandraConsistency=quesail::isCqlFamily(kind_)?select_["cassandraConsistency"]->currentText():QString{};
    p.cassandraContactPoints=quesail::isCqlFamily(kind_)?text_["cassandraContactPoints"]->text().trimmed():QString{};
    p.cassandraLocalDc=quesail::isCqlFamily(kind_)?text_["cassandraLocalDc"]->text().trimmed():QString{};
    p.cassandraSecureBundle=quesail::isCqlFamily(kind_)?text_["cassandraSecureBundle"]->text().trimmed():QString{};
    auto& a=p.advanced;
    a.sqlServerDriverMode=kind_==K::SQLServer?quesail::SqlServerDriverMode(qBound(0,select_["sqlServerDriverMode"]->currentIndex(),2)):quesail::SqlServerDriverMode::Automatic;
    a.sqlServerOdbcDriver=kind_==K::SQLServer?quesail::SqlServerOdbcDriver(select_["sqlServerOdbcDriver"]->currentIndex()):quesail::SqlServerOdbcDriver::Automatic;
    a.sqlServerAuthMode=kind_==K::SQLServer?sqlServerAuthMode():quesail::SqlServerAuthMode::SqlPassword;
    a.snowflakeAuthMode=kind_==K::Snowflake?snowflakeAuthMode():quesail::SnowflakeAuthMode::Password;
    a.snowflakePrivateKeyFile=kind_==K::Snowflake?text_["snowflakePrivateKeyFile"]->text().trimmed():QString{};
    a.connectTimeout=number_["connectTimeout"]->value();a.readTimeout=check_["readTimeoutEnabled"]->isChecked()?number_["readTimeout"]->value():0;a.writeTimeout=check_["writeTimeoutEnabled"]->isChecked()?number_["writeTimeout"]->value():0;a.keepAlive=check_["keepAlive"]->isChecked();a.keepAliveSeconds=number_["keepAliveSeconds"]->value();a.maxSessions=check_["limitSessions"]->isChecked()?number_["maxSessions"]->value():0;a.idleSessionTimeoutMinutes=check_["overrideIdleTimeout"]->isChecked()?number_["idleSessionTimeoutMinutes"]->value():-1;a.compression=check_["compression"]->isChecked();a.autoConnect=check_["autoConnect"]->isChecked();auto charset=select_["charset"]->currentText();if(!a.charset.isEmpty() || charset!=quesail::connectionCharset(p))a.charset=charset;
    {
        auto* enc = select_["clientTextEncoding"];
        if (!quesail::isMySqlFamily(kind_)) {
            a.clientTextEncoding.clear();
        } else {
            const QString codec = enc->currentText().trimmed();
            const bool isAutoItem =
                (enc->currentIndex() == 0 && codec == enc->itemText(0).trimmed()) ||
                enc->currentData(Qt::UserRole).toString() == QLatin1String("__auto__") ||
                codec == QStringLiteral("自动（跟随字符集）") ||
                codec == quesail::trText(QStringLiteral("自动（跟随字符集）"));
            a.clientTextEncoding = (codec.isEmpty() || isAutoItem) ? QString{} : codec;
        }
    }
    a.restrictDdl = check_["restrictDdl"]->isChecked();
    {
        const int lim = number_["catalogObjectLimit"]->value();
        a.catalogObjectLimit = lim <= 0 ? 0 : qBound(100, lim, 50000);
    }
    if (auto* modePicker = select_.value("catalogLoadMode"))
        a.catalogLoadMode = quesail::catalogLoadModeFromKey(modePicker->currentData(Qt::UserRole).toString());
    a.socketFile=check_["useSocket"]->isChecked()?text_["socket"]->text().trimmed():QString{};a.applicationName=text_["applicationName"]->text();a.initialSql=initialSql_->toPlainText();
    if (supportsJdbc && jdbcPropsTable_ && jdbcPropsTable_->rowCount() > 0) {
        QVector<QPair<QString, QString>> entries;
        entries.reserve(jdbcPropsTable_->rowCount());
        for (int r = 0; r < jdbcPropsTable_->rowCount(); ++r) {
            const QString k = jdbcPropsTable_->item(r, 0) ? jdbcPropsTable_->item(r, 0)->text() : QString{};
            const QString v = jdbcPropsTable_->item(r, 1) ? jdbcPropsTable_->item(r, 1)->text() : QString{};
            entries.append({k, v});
        }
        a.extraOptions = formatJdbcDriverProperties(entries);
    } else {
        a.extraOptions = extraOptions_->toPlainText();
    }
    if (kind_ == K::OpenGauss || kind_ == K::GaussDb || kind_ == K::MogDb) {
        QVector<QPair<QString, QString>> props = parseJdbcDriverProperties(a.extraOptions);
        const auto upsertOrRemove = [&props](const QString& key, const QString& val) {
            bool found = false;
            for (int i = int(props.size()) - 1; i >= 0; --i) {
                if (props[i].first.compare(key, Qt::CaseInsensitive) == 0) {
                    if (val.isEmpty()) props.removeAt(i);
                    else if (!found) { props[i].second = val; found = true; }
                    else props.removeAt(i);
                }
            }
            if (!found && !val.isEmpty())
                props.append({key, val});
        };
        upsertOrRemove(QStringLiteral("targetServerType"), select_["gaussTargetServerType"]->currentData().toString().trimmed());
        upsertOrRemove(QStringLiteral("autoBalance"), select_["gaussAutoBalance"]->currentData().toString().trimmed());
        const int recheckSec = number_["gaussHostRecheckSeconds"]->value();
        upsertOrRemove(QStringLiteral("hostRecheckSeconds"), recheckSec > 0 ? QString::number(recheckSec) : QString{});
        a.extraOptions = formatJdbcDriverProperties(props);
    }
    if (clusterOptions_) {
        QVector<QPair<QString, QString>> before = parseJdbcDriverProperties(a.extraOptions);
        QVector<QPair<QString, QString>> props = before;
        clusterOptions_->applyToExtraOptions(kind_, props);
        if (props != before)
            a.extraOptions = formatJdbcDriverProperties(props);
    }
    p.tdWsLibrary=kind_==K::Tdengine?text_["tdWsLibrary"]->text().trimmed():QString{};
    p.cnosTenant=kind_==K::CnosDb?text_["cnosTenant"]->text().trimmed():QString{};
    p.kafkaSasl=kind_==K::Kafka?select_["kafkaSasl"]->currentText():QString{};
    p.databendWarehouse=kind_==K::Databend?text_["databendWarehouse"]->text().trimmed():QString{};
    p.tls=tls->isChecked();auto& s=p.ssl;s.verification=quesail::SslVerification(select_["sslVerification"]->currentIndex());s.keyFile=text_["sslKey"]->text().trimmed();s.certificateFile=text_["sslCertificate"]->text().trimmed();s.caFile=text_["sslCA"]->text().trimmed();s.serverName=text_["sslServerName"]->text().trimmed();s.ciphers=text_["sslCiphers"]->text().trimmed();s.tlsVersions=select_["tlsVersions"]->currentData().toString();s.walletDirectory=text_["oracleWallet"]->text().trimmed();s.serverDN=text_["oracleServerDN"]->text().trimmed();
    s.damengKeystoreDirectory = kind_ == K::Dameng ? text_["damengKeystoreDirectory"]->text().trimmed() : QString{};
    s.damengKeystorePassword = kind_ == K::Dameng && p.tls ? text_["damengKeystorePassword"]->text() : QString{};
    s.keystoreSecretUri = kind_ == K::Dameng && p.tls ? text_["damengKeystoreSecretUri"]->text().trimmed() : QString{};
    s.saveDamengKeystorePassword = kind_ == K::Dameng && p.tls && check_["saveDamengKeystorePassword"]->isChecked();
    if(s.saveDamengKeystorePassword && s.damengKeystorePassword.isEmpty())
        s.damengKeystorePassword = "changeit";
    auto& t=p.ssh;t.enabled=kind_==K::Ssh || check_["useSsh"]->isChecked();t.host=text_["sshHost"]->text().trimmed();t.port=number_["sshPort"]->value();t.user=text_["sshUser"]->text().trimmed();t.authentication=quesail::SshAuthentication(select_["sshAuthentication"]->currentIndex());t.password=text_["sshPassword"]->text();t.passwordSecretUri=text_["sshPasswordSecretUri"]->text().trimmed();t.keyFile=text_["sshKey"]->text().trimmed();t.passphrase=text_["sshPassphrase"]->text();t.passphraseSecretUri=text_["sshPassphraseSecretUri"]->text().trimmed();t.knownHostsFile=text_["knownHosts"]->text().trimmed();t.hostKey=hostKey;t.savePassword=check_["saveSshPassword"]->isChecked();t.savePassphrase=check_["saveSshPassphrase"]->isChecked();
    if (kind_ == K::Ssh) {
        a = {};
        if (check_["sshOverrideDefaults"]->isChecked())
            t.sessionOptions = quesail::SshSessionOptions{number_["sshKeepAlive"]->value(),number_["sshTimeout"]->value(),
                number_["sshOperationTimeout"]->value(),check_["sshCompression"]->isChecked()};
        else t.sessionOptions.reset();
        t.x11Forwarding = check_["sshX11Forwarding"]->isChecked();
        t.x11SingleConnection = check_["sshX11SingleConnection"]->isChecked();
        t.x11Screen = number_["sshX11Screen"]->value();
        t.x11Display = text_["sshX11Display"]->text().trimmed();
        t.startupCommand = sshStartup_->toPlainText();
        t.runStartupCommand = check_["sshRunStartupCommand"]->isChecked() && !t.startupCommand.trimmed().isEmpty();
        const bool key = t.authentication == quesail::SshAuthentication::PublicKey ||
            t.authentication == quesail::SshAuthentication::PasswordAndKey;
        const bool password = t.authentication == quesail::SshAuthentication::Password ||
            t.authentication == quesail::SshAuthentication::PasswordAndKey;
        if (!key) {
            t.keyFile.clear();
            t.passphrase.clear();
            t.savePassphrase = false;
        }
        if (!password) {
            t.password.clear();
            t.savePassword = false;
        }
    }
    auto& h=p.http;h.enabled=check_["useHttp"]->isChecked();h.url=text_["httpUrl"]->text().trimmed();h.authentication=check_["httpAuthentication"]->isChecked();h.user=text_["httpUser"]->text();h.password=text_["httpPassword"]->text();h.savePassword=check_["saveHttpPassword"]->isChecked();h.base64=check_["httpBase64"]->isChecked();h.proxyEnabled=check_["useProxy"]->isChecked();h.proxyHost=text_["proxyHost"]->text().trimmed();h.proxyPort=number_["proxyPort"]->value();h.proxyUser=text_["proxyUser"]->text();h.proxyPassword=text_["proxyPassword"]->text();
    if (kind_==K::ServiceBus) {
        // The existing auxiliary encrypted credential can carry the data-plane
        // token without enabling an HTTP tunnel for the connection.
        h={};
        h.password=text_["serviceBusToken"]->text();
        h.savePassword=check_["saveServiceBusToken"]->isChecked();
    }
    if (quesail::supportsConnectionProxy(kind_)) {
        p.proxy.type = quesail::ConnectionProxyType(qBound(0, select_["netProxyType"]->currentIndex(), 2));
        p.proxy.host = text_["netProxyHost"]->text().trimmed();
        p.proxy.port = number_["netProxyPort"]->value();
        p.proxy.user = text_["netProxyUser"]->text();
        p.proxy.password = text_["netProxyPassword"]->text();
        p.proxy.savePassword = check_["saveNetProxyPassword"]->isChecked();
    } else {
        p.proxy = {};
    }
    if (auto* sp = static_cast<SqliteConnectionPanel*>(sqlitePanel_)) { if (kind_ == K::SQLite) sp->apply(p.sqlite); else p.sqlite = {}; }
    if (auto* dp = static_cast<DuckDbConnectionPanel*>(duckDbPanel_)) { if (kind_ == K::DuckDb) dp->apply(p.duckdb); else p.duckdb = {}; }
    p.oracle.driverMode=kind_==K::Oracle?quesail::OracleDriverMode(qBound(0,oracleDriverMode->currentIndex(),1)):quesail::OracleDriverMode::Thin;
    p.oracle.addressKind=oracleAddress->currentIndex()==1?quesail::OracleAddressKind::TNS:sid->isChecked()?quesail::OracleAddressKind::SID:quesail::OracleAddressKind::ServiceName;p.oracle.role=quesail::OracleRole(oracleRole->currentIndex());p.oracle.externalAuthentication=externalAuthentication->isChecked();p.oracle.clientDirectory=text_["oracleClient"]->text().trimmed();p.oracle.configDirectory=text_["oracleConfig"]->text().trimmed();p.savePassword=savePassword->isChecked();p.notes=notes_->toPlainText();
}
void ConnectionOptionsEditor::updateKind(K kind){kind_=kind;
    initialSql_->setHighlightDialect(quesail::compilerDialectFor(kind).value_or(quesail::sql::compiler::Dialect::PostgreSQL));
    const auto wire = quesail::nativeWireProfile(kind);
    const bool mysql = quesail::isMySqlFamily(kind) || (wire && wire->protocol == K::MySQL);
    const bool pg = quesail::usesNativePostgres(kind) || (wire && wire->protocol == K::PostgreSQL);
    const bool oracle = kind == K::Oracle, obOracle = kind == K::OceanBaseOracle;
    const bool local = kind == K::SQLite;
    behaviorForm_->parentWidget()->setVisible(!local);
    showRow(behaviorForm_, rows_["maxSessions"], !local);
    showRow(behaviorForm_, rows_["idleSessionTimeoutMinutes"], !local);
    showRow(behaviorForm_, check_["autoConnect"], !local);
    showRow(behaviorForm_, number_["connectTimeout"], !local);
    showRow(behaviorForm_, rows_["readTimeout"], !local);
    showRow(behaviorForm_, rows_["keepAliveSeconds"], pg || mysql || oracle || obOracle || quesail::usesPostgresCompatibleSql(kind) || quesail::isRedisFamily(kind) || kind == K::Redshift);
    showRow(behaviorForm_, rows_["writeTimeout"], pg || mysql || obOracle || quesail::isRedisFamily(kind));
    showRow(behaviorForm_, check_["compression"], mysql);
    showRow(behaviorForm_, check_["useSocket"], mysql);
    showRow(behaviorForm_, rows_["socket"], mysql);
    showRow(advancedForm, rows_["oracleConfig"], oracle);
    if (sqlitePanel_) showRow(advancedForm, sqlitePanel_, local);
    if (duckDbPanel_) showRow(advancedForm, duckDbPanel_, kind == K::DuckDb);
    showRow(advancedForm, select_["sqlServerDriverMode"], kind == K::SQLServer);
    if (oracle && !quesail::jdbcBridgeSupported()) {
        const QSignalBlocker block(oracleDriverMode);
        oracleDriverMode->setCurrentIndex(int(quesail::OracleDriverMode::Oci));
        if (auto* model = qobject_cast<QStandardItemModel*>(oracleDriverMode->model())) {
            if (auto* thinItem = model->item(int(quesail::OracleDriverMode::Thin)))
                thinItem->setEnabled(false);
        }
    }
    updateDriverModeRows();
    showRow(advancedForm, select_["charset"], mysql || pg || oracle);
    showRow(advancedForm, select_["clientTextEncoding"], mysql);
    showRow(advancedForm, check_["restrictDdl"], kind != K::Ssh);
    showRow(advancedForm, number_["catalogObjectLimit"], kind != K::Ssh);
    showRow(advancedForm, select_["catalogLoadMode"], !quesail::isNonDatabaseConnection(kind));
    showRow(sessionForm, text_["applicationName"], pg || kind == K::SQLServer);
    showRow(advancedForm,text_["databendWarehouse"],kind==K::Databend);
    showRow(advancedForm,text_["cnosTenant"],kind==K::CnosDb);
    showRow(advancedForm,rows_["tdWsLibrary"],kind==K::Tdengine);
    showRow(sessionForm,initialSql_,kind!=K::CnosDb);
    showRow(advancedForm,select_["kafkaSasl"],kind==K::Kafka);
    showRow(advancedForm,text_["serviceBusToken"],kind==K::ServiceBus);
    showRow(advancedForm,check_["saveServiceBusToken"],kind==K::ServiceBus);
    check_["saveServiceBusToken"]->setEnabled(quesail::localSecretStoreAvailable());
    const auto manual=quesail::manualJdbcProfile(kind);
    showRow(advancedForm,text_["jdbcDriverClass"],manual);
    showRow(advancedForm,text_["jdbcConnectionUrl"],false);
    if (manual) {
        text_["jdbcConnectionUrl"]->setPlaceholderText(QString::fromLatin1(manual->exampleUrl));
        if (text_["jdbcDriverClass"]->text().isEmpty())
            text_["jdbcDriverClass"]->setText(QString::fromLatin1(manual->driverClass));
    }

    showRow(advancedForm,rows_["cacheJava"],kind==K::Cache);
    showRow(advancedForm,number_["atelierPort"],quesail::isInterSystems(kind));
    showRow(advancedForm,check_["atelierTls"],quesail::isInterSystems(kind));
    showRow(advancedForm,text_["bigQueryLocation"],kind==K::BigQuery);
    showRow(advancedForm,text_["bigQueryMaxBilled"],kind==K::BigQuery);
    showRow(advancedForm,select_["sqlServerAuthMode"],kind==K::SQLServer);
    showRow(advancedForm,select_["snowflakeAuthMode"],kind==K::Snowflake);
    showRow(advancedForm,rows_["snowflakePrivateKeyFile"],kind==K::Snowflake);
    showRow(advancedForm,text_["hiveHttpPath"],quesail::isHiveThrift(kind));
    showRow(advancedForm,text_["hivePrincipal"],quesail::isHiveThrift(kind));
    showRow(advancedForm,rows_["hiveJava"],quesail::isHiveThrift(kind));
    showRow(advancedForm,rows_["hiveKrb5Config"],quesail::isHiveThrift(kind));
    showRow(advancedForm,select_["iotdbModel"],kind==K::IoTDb);
    showRow(advancedForm,select_["cassandraConsistency"],quesail::isCqlFamily(kind));
    showRow(advancedForm,text_["cassandraContactPoints"],quesail::isCqlFamily(kind));
    showRow(advancedForm,text_["cassandraLocalDc"],quesail::isCqlFamily(kind));
    showRow(advancedForm,rows_["cassandraSecureBundle"],quesail::isCqlFamily(kind));
    const bool gaussClusterUi = (kind == K::OpenGauss || kind == K::GaussDb || kind == K::MogDb);
    showRow(advancedForm, select_["gaussTargetServerType"], gaussClusterUi);
    showRow(advancedForm, select_["gaussAutoBalance"], gaussClusterUi);
    showRow(advancedForm, number_["gaussHostRecheckSeconds"], gaussClusterUi);
    if (clusterOptions_)
        clusterOptions_->updateVisibility(advancedForm, kind);
    auto* charset=select_["charset"];auto previous=charset->currentText();{QSignalBlocker block(charset);charset->clear();charset->addItems(mysql?QStringList{"utf8mb4","utf8mb3","latin1","gbk","gb18030","big5","sjis","ascii"}:pg?QStringList{"UTF8","LATIN1","WIN1252","GBK","GB18030","BIG5","SJIS"}:QStringList{"UTF8"});if(charset->findText(previous)>=0)charset->setCurrentText(previous);charset->setEditable(mysql || pg);}
    auto* ssl = sslForm_;
    const bool dameng = kind == K::Dameng;
    const bool spanner = quesail::isSpanner(kind);
    const bool redis = quesail::isRedisFamily(kind);
    tls->setText(redis ? "使用 TLS 并验证服务器身份" : spanner ? "使用云端 TLS（本机模拟器关闭）" : "使用 SSL");
    showRow(ssl,rows_["damengKeystoreDirectory"],dameng);
    showRow(ssl,text_["damengKeystorePassword"],dameng);
    showRow(ssl,text_["damengKeystoreSecretUri"],dameng);
    showRow(ssl,check_["saveDamengKeystorePassword"],dameng);
    showRow(ssl,rows_["damengTlsHelp"],dameng);
    const bool httpVerification = quesail::isHttpMetadataService(kind) || kind==K::Mqtt || kind==K::Nats || kind==K::NebulaGraph || kind==K::BigQuery || kind==K::Neo4j || quesail::isCqlFamily(kind) || kind==K::RabbitMq || kind==K::Databend || kind==K::CnosDb || quesail::isEtcd(kind) || quesail::isTrinoFamily(kind);
    if (auto* label=qobject_cast<QLabel*>(ssl->labelForField(rows_["sslCA"])))
        label->setText(quesail::isTrinoFamily(kind)?"Java 信任库：":"CA 证书：");
    showRow(ssl,select_["sslVerification"],!redis && !dameng && !spanner && !httpVerification && kind!=K::Kafka && kind!=K::Tdengine && !quesail::isCqlFamily(kind));
    for(auto key:{"sslKey","sslCertificate","sslCA"}){auto* row=rows_[key];showRow(ssl,row,(!redis || QString(key)=="sslCA") && !oracle && !dameng && !spanner && kind!=K::SQLServer && kind!=K::Tdengine && kind!=K::Neo4j && (!httpVerification || kind==K::RavenDb || quesail::isCqlFamily(kind) || QString(key)=="sslCA"));}
    showRow(ssl, rows_["oracleWallet"], oracle);
    showRow(ssl, select_["tlsVersions"], (mysql || pg || obOracle) && !spanner);
    const bool showSslTextFields = !dameng && !spanner && kind != K::Neo4j && kind != K::Kafka &&
        kind != K::Tdengine;
    showRow(ssl, text_["sslCiphers"], showSslTextFields && (mysql || obOracle));
    showRow(ssl, text_["sslServerName"],
        showSslTextFields && !oracle && !obOracle && !quesail::isTrinoFamily(kind) && kind != K::NebulaGraph);
    showRow(ssl, text_["oracleServerDN"], showSslTextFields && oracle);
    updateDriverModeRows();
    updateEnabled();
}

void ConnectionOptionsEditor::updateDriverModeRows() {
    const bool oracle = kind_ == K::Oracle;
    const bool sqlServer = kind_ == K::SQLServer;
    const bool oracleThin = oracle && oracleDriverMode->currentIndex() == int(quesail::OracleDriverMode::Thin);
    const bool sqlServerOdbcOnly = sqlServer &&
        select_["sqlServerDriverMode"]->currentIndex() == int(quesail::SqlServerDriverMode::Odbc);
    const bool sqlServerThinOnly = sqlServer &&
        select_["sqlServerDriverMode"]->currentIndex() == int(quesail::SqlServerDriverMode::JdbcThin);
    const bool showJdbc = quesail::usesJdbcDriver(kind_) ||
        (oracleThin && quesail::jdbcBridgeSupported()) ||
        (sqlServer && !sqlServerOdbcOnly && quesail::jdbcBridgeSupported());
    showRow(advancedForm, rows_["jdbcDriverJar"], showJdbc);
    showRow(advancedForm, rows_["jdbcProperties"], showJdbc);
    showRow(advancedForm, rows_["oracleClient"], oracle && !oracleThin);
    showRow(advancedForm, select_["sqlServerOdbcDriver"], sqlServer && !sqlServerThinOnly);
}
void ConnectionOptionsEditor::updateEnabled(){if(check_.isEmpty() || !check_.contains("useProxy"))return;bool ssh=kind_==K::Ssh || check_["useSsh"]->isChecked(),http=check_["useHttp"]->isChecked();check_["useSsh"]->setEnabled(kind_!=K::Access && quesail::sshAvailable() && !http);check_["useHttp"]->setEnabled((quesail::isMySqlFamily(kind_) || quesail::usesNativePostgres(kind_) || kind_==K::SQLite) && !ssh);
    const bool standalone = kind_ == K::Ssh;
    sshHeading_->setText(standalone ? "连接地址" : "SSH 隧道");
    showRow(sshForm, check_["useSsh"], !standalone);
    sshSessionForm_->parentWidget()->setVisible(standalone);
    const bool ownSshOptions = check_["sshOverrideDefaults"]->isChecked();
    for (const auto key : {"sshTimeout", "sshOperationTimeout", "sshKeepAlive"}) number_[key]->setEnabled(ownSshOptions);
    check_["sshCompression"]->setEnabled(ownSshOptions);
    const bool x11On = standalone && check_["sshX11Forwarding"]->isChecked();
    check_["sshX11SingleConnection"]->setEnabled(x11On);
    number_["sshX11Screen"]->setEnabled(x11On);
    text_["sshX11Display"]->setEnabled(x11On);
    if (kind_==K::SQLite) {
        showRow(behaviorForm_, rows_["readTimeout"], ssh);
        showRow(behaviorForm_, number_["connectTimeout"], ssh);
        behaviorForm_->parentWidget()->setVisible(ssh);
    }
    number_["readTimeout"]->setEnabled(check_["readTimeoutEnabled"]->isChecked());number_["writeTimeout"]->setEnabled(check_["writeTimeoutEnabled"]->isChecked());number_["keepAliveSeconds"]->setEnabled(check_["keepAlive"]->isChecked());number_["maxSessions"]->setEnabled(check_["limitSessions"]->isChecked());number_["idleSessionTimeoutMinutes"]->setEnabled(check_["overrideIdleTimeout"]->isChecked());rows_["socket"]->setEnabled(check_["useSocket"]->isChecked() && !ssh && !http);check_["useSocket"]->setEnabled(!ssh && !http);
    for(auto key:{"sslKey","sslCertificate","sslCA","oracleWallet"})rows_[key]->setEnabled(tls->isChecked() && !http);for(auto key:{"sslServerName","sslCiphers","oracleServerDN"})text_[key]->setEnabled(tls->isChecked() && !http);select_["tlsVersions"]->setEnabled(tls->isChecked() && !http);select_["sslVerification"]->setEnabled(tls->isChecked() && !http);tls->setEnabled(!http);
    rows_["damengKeystoreDirectory"]->setEnabled(tls->isChecked());
    text_["damengKeystorePassword"]->setEnabled(tls->isChecked());
    text_["damengKeystoreSecretUri"]->setEnabled(tls->isChecked());
    check_["saveDamengKeystorePassword"]->setEnabled(tls->isChecked() && quesail::localSecretStoreAvailable());
    for(auto key:{"sshHost","sshUser","sshPassword","sshPasswordSecretUri","sshPassphrase","sshPassphraseSecretUri","knownHosts","sshKey"})text_[key]->setEnabled(ssh);number_["sshPort"]->setEnabled(ssh);select_["sshAuthentication"]->setEnabled(ssh);int method=select_["sshAuthentication"]->currentIndex();bool password=method==0 || method==2,key=method==1 || method==2;text_["sshPassword"]->setEnabled(ssh && password);text_["sshPasswordSecretUri"]->setEnabled(ssh && password);rows_["sshKey"]->setEnabled(ssh && key);text_["sshPassphrase"]->setEnabled(ssh && key);text_["sshPassphraseSecretUri"]->setEnabled(ssh && key);check_["saveSshPassword"]->setEnabled(ssh && password && quesail::localSecretStoreAvailable());check_["saveSshPassphrase"]->setEnabled(ssh && key && quesail::localSecretStoreAvailable());
    auto showAuth = [this](QWidget* field, bool visible) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 4, 0)
        sshAuthForm_->setRowVisible(field, visible);
#else
        showRow(sshAuthForm_, field, visible);
#endif
    };
    showAuth(text_["sshPassword"], !standalone || password);
    showAuth(text_["sshPasswordSecretUri"], !standalone || password);
    showAuth(check_["saveSshPassword"], !standalone || password);
    showAuth(rows_["sshKey"], !standalone || key);
    showAuth(text_["sshPassphrase"], !standalone || key);
    showAuth(text_["sshPassphraseSecretUri"], !standalone || key);
    showAuth(check_["saveSshPassphrase"], !standalone || key);
    text_["httpUrl"]->setEnabled(http);check_["httpAuthentication"]->setEnabled(http);check_["httpBase64"]->setEnabled(http);bool auth=http && check_["httpAuthentication"]->isChecked();text_["httpUser"]->setEnabled(auth);text_["httpPassword"]->setEnabled(auth);check_["saveHttpPassword"]->setEnabled(auth && quesail::localSecretStoreAvailable());check_["useProxy"]->setEnabled(http);bool proxy=http && check_["useProxy"]->isChecked();for(auto key:{"proxyHost","proxyUser","proxyPassword"})text_[key]->setEnabled(proxy);number_["proxyPort"]->setEnabled(proxy);
    const bool snowflakeKeyPair = kind_ == K::Snowflake && snowflakeAuthMode() == quesail::SnowflakeAuthMode::KeyPair;
    rows_["snowflakePrivateKeyFile"]->setEnabled(snowflakeKeyPair);
    const bool netProxySupported = quesail::supportsConnectionProxy(kind_);
    const bool netProxyAllowed = netProxySupported && !ssh && !http;
    const bool netProxyOn = netProxyAllowed && select_["netProxyType"]->currentIndex() != 0;
    select_["netProxyType"]->setEnabled(netProxyAllowed);
    for (auto key : {"netProxyHost", "netProxyUser", "netProxyPassword"})
        text_[key]->setEnabled(netProxyOn);
    number_["netProxyPort"]->setEnabled(netProxyOn);
    check_["saveNetProxyPassword"]->setEnabled(netProxyOn && quesail::localSecretStoreAvailable());
    if (testSslBtn_) testSslBtn_->setEnabled(!transportTesting_ && tls->isChecked() && !http);
    if (testSshBtn_) testSshBtn_->setEnabled(!transportTesting_ && ssh && quesail::sshAvailable());
    if (testHttpTunnelBtn_) testHttpTunnelBtn_->setEnabled(!transportTesting_ && http);
    if (testHttpProxyBtn_) testHttpProxyBtn_->setEnabled(!transportTesting_ && proxy);
    if (testNetProxyBtn_) testNetProxyBtn_->setEnabled(!transportTesting_ && netProxyOn);
}

bool ConnectionOptionsEditor::sqliteEncrypted() const {
    auto* sp = static_cast<SqliteConnectionPanel*>(sqlitePanel_);
    return kind_ == K::SQLite && sp && sp->sqlCipherEnabled();
}

bool ConnectionOptionsEditor::sqliteInMemory() const {
    auto* sp = static_cast<SqliteConnectionPanel*>(sqlitePanel_);
    return kind_ == K::SQLite && sp && sp->inMemory();
}

bool ConnectionOptionsEditor::duckDbInMemory() const {
    auto* dp = static_cast<DuckDbConnectionPanel*>(duckDbPanel_);
    return kind_ == K::DuckDb && dp && dp->inMemory();
}

bool ConnectionOptionsEditor::duckDbMotherDuck() const {
    auto* dp = static_cast<DuckDbConnectionPanel*>(duckDbPanel_);
    return kind_ == K::DuckDb && dp && dp->motherDuck();
}

bool ConnectionOptionsEditor::duckDbNeedsCredential() const {
    auto* dp = static_cast<DuckDbConnectionPanel*>(duckDbPanel_);
    return kind_ == K::DuckDb && dp && (dp->motherDuck() || dp->encrypted());
}

namespace {
bool isDisallowedJdbcPropertyKey(const QString& key) {
    static const QRegularExpression forbidden(
        QStringLiteral("(?:password|passwd|pwd|passphrase|secret|token|apikey|api_key)"),
        QRegularExpression::CaseInsensitiveOption);
    return forbidden.match(key.trimmed()).hasMatch();
}
}

QVector<QPair<QString, QString>> ConnectionOptionsEditor::parseJdbcDriverProperties(const QString& extraOptions) {
    QVector<QPair<QString, QString>> out;
    QString normalized = extraOptions;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    const QStringList lines = normalized.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (const QString& rawLine : lines) {
        const QString line = rawLine.trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#')))
            continue;
        for (const QString& part : line.split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
            const QString trimmed = part.trimmed();
            const int eq = trimmed.indexOf(QLatin1Char('='));
            if (eq <= 0)
                continue;
            const QString key = trimmed.left(eq).trimmed();
            const QString val = trimmed.mid(eq + 1).trimmed();
            if (key.isEmpty() || isDisallowedJdbcPropertyKey(key))
                continue;
            bool updated = false;
            for (auto& existing : out) {
                if (existing.first == key) {
                    existing.second = val;
                    updated = true;
                    break;
                }
            }
            if (!updated)
                out.append({key, val});
        }
    }
    return out;
}

QString ConnectionOptionsEditor::formatJdbcDriverProperties(const QVector<QPair<QString, QString>>& properties) {
    QVector<QPair<QString, QString>> clean;
    for (const auto& entry : properties) {
        const QString key = entry.first.trimmed();
        const QString val = entry.second.trimmed();
        if (key.isEmpty() || isDisallowedJdbcPropertyKey(key))
            continue;
        bool updated = false;
        for (auto& existing : clean) {
            if (existing.first == key) {
                existing.second = val;
                updated = true;
                break;
            }
        }
        if (!updated)
            clean.append({key, val});
    }
    QStringList lines;
    lines.reserve(clean.size());
    for (const auto& entry : clean)
        lines << (entry.first + QLatin1Char('=') + entry.second);
    return lines.join(QLatin1Char('\n'));
}

void ConnectionOptionsEditor::syncJdbcTableFromExtraOptions() {
    if (syncingJdbcProps_ || !jdbcPropsTable_)
        return;
    syncingJdbcProps_ = true;
    const auto parsed = parseJdbcDriverProperties(extraOptions_->toPlainText());
    jdbcPropsTable_->setRowCount(parsed.size());
    for (int i = 0; i < parsed.size(); ++i) {
        jdbcPropsTable_->setItem(i, 0, new QTableWidgetItem(parsed.at(i).first));
        jdbcPropsTable_->setItem(i, 1, new QTableWidgetItem(parsed.at(i).second));
    }
    syncingJdbcProps_ = false;
}

void ConnectionOptionsEditor::syncExtraOptionsFromJdbcTable() {
    if (syncingJdbcProps_ || !jdbcPropsTable_)
        return;
    QVector<QPair<QString, QString>> entries;
    entries.reserve(jdbcPropsTable_->rowCount());
    for (int i = 0; i < jdbcPropsTable_->rowCount(); ++i) {
        const QString key = jdbcPropsTable_->item(i, 0) ? jdbcPropsTable_->item(i, 0)->text() : QString{};
        const QString val = jdbcPropsTable_->item(i, 1) ? jdbcPropsTable_->item(i, 1)->text() : QString{};
        entries.append({key, val});
    }
    syncingJdbcProps_ = true;
    extraOptions_->setPlainText(formatJdbcDriverProperties(entries));
    syncingJdbcProps_ = false;
}
