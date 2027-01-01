#include "namespace_dialog.hpp"
#include "database_job.hpp"
#include "drop_impact_panel.hpp"
#include "database_action_form.hpp"
#include "export_paths.hpp"
#include "message_dialog.hpp"
#include "quesail/drop_impact.hpp"
#include "quesail/i18n.hpp"
#include "quesail/namespace_design.hpp"
#include "quesail/object_management.hpp"
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QSignalBlocker>
#include <QTimer>
#include <QUuid>
#include <QVBoxLayout>

NamespaceDialog::NamespaceDialog(const quesail::ConnectionProfile &p,
                                 quesail::NamespaceKind kind,
                                 quesail::QueryService &service, QWidget *parent,
                                 const QString &keyspace)
    : Dialog(parent), profile_(p), kind_(kind), service_(service), keyspace_(keyspace) {
  using namespace quesail::ui;
  namespace appearance = databaseActionForm;
  const bool schema = kind == quesail::NamespaceKind::Schema,
             localSqlite = p.driver == quesail::DatabaseKind::SQLite,
             mongo = quesail::isMongoFamily(p.driver),
             firebird = p.driver == quesail::DatabaseKind::Firebird,
             localFirebird = firebird && p.firebirdEmbedded,
             local = localSqlite || localFirebird,
             oracle = quesail::usesOracleSql(p.driver),
             oceanBase = p.driver == quesail::DatabaseKind::OceanBaseOracle,
             cql = quesail::isCqlFamily(p.driver),
             teradata = p.driver==quesail::DatabaseKind::Teradata;
  const auto title = cql ? (keyspace_.isEmpty() ? QString("新建键空间") : QString("编辑键空间"))
                     : oracle ? QString("新建用户 / Schema")
                     : schema ? QString("新建 Schema")
                              : QString("新建数据库");
  setObjectName("namespaceDialog");
  setProperty("databaseAction", true);
  setWindowTitle(title);
  resize(660, oracle ? 650 : cql ? 545 : 460);
  const auto context = cql && !keyspace_.isEmpty() ? p.name + " / " + keyspace_
                       : !cql && schema && !p.database.isEmpty()
                           ? (oracle ? quesail::trText(QStringLiteral("服务 / SID · %1"))
                                     : quesail::trText(QStringLiteral("数据库 · %1"))).arg(p.database)
                           : p.name;
  auto *layout = appearance::layout(*this, title, context);
  auto *fields = connectionForm::section(layout, keyspace_.isEmpty() ? "创建设置" : "键空间设置", "sliders-horizontal");
  fields->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
  form_ = fields->parentWidget();
  auto textInput = [this](const char *id) {
    auto *input = new TextInput(form_);
    input->setObjectName(id);
    input->setProperty("databaseActionInput", true);
    return input;
  };
  name_ = textInput("namespaceName");
  fields->addRow(cql ? "键空间名称"
                 : oracle ? "用户名 / Schema"
                 : schema ? "Schema 名称"
                 : (firebird && !localFirebird) ? "服务器路径或别名"
                            : "数据库名称",
                 name_);
  if (firebird && !localFirebird)
    name_->setPlaceholderText("例如 /var/lib/firebird/data/example.fdb");
  else if (localFirebird)
    name_->setPlaceholderText("例如 analytics");
  if (mongo) {
    firstCollection_ = textInput("mongoFirstCollection");
    firstCollection_->setPlaceholderText("例如 items");
    fields->addRow("首个集合", firstCollection_);
    fields->addRow({}, appearance::message("MongoDB 在首个集合创建后显示新数据库。"));
  }
  auto select = [this](const char *id, const QString &placeholder) {
    auto *combo = new Select(form_);
    combo->setObjectName(id);
    combo->setEditable(true);
    combo->setInsertPolicy(QComboBox::NoInsert);
    combo->addItem("");
    combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    combo->lineEdit()->setPlaceholderText(placeholder);
    combo->enableTextFilter();
    return combo;
  };
  if (cql) {
    if (!keyspace_.isEmpty()) {
      name_->setText(keyspace_);
      name_->setReadOnly(true);
    }
    replication_ = new MultiLineInput(form_);
    replication_->setObjectName("keyspaceReplication");
    replication_->setPlaceholderText("datacenter1=1");
    replication_->setMaximumHeight(86);
    fields->addRow("数据中心和副本数", replication_);
    durableWrites_ = new CheckBox("写入提交日志", form_);
    durableWrites_->setObjectName("keyspaceDurableWrites");
    durableWrites_->setChecked(true);
    fields->addRow({}, durableWrites_);
    auto *hint = appearance::message(keyspace_.isEmpty()
        ? "使用 NetworkTopologyStrategy。每行填写一个数据中心和副本数。"
        : "每行填写一个数据中心和副本数。变更复制配置后，请按集群运维流程处理数据副本。", "muted");
    fields->addRow({}, hint);
  }
  owner_ = select("namespaceOwner", "默认");
  charset_ = select("namespaceCharset", "默认 · 输入以筛选字符集");
  collation_ = select("namespaceCollation", "默认 · 输入以筛选排序规则");
  const bool owner = teradata ||
      (schema && !oracle && !cql && p.driver!=quesail::DatabaseKind::BigQuery && !quesail::isSpanner(p.driver) && !quesail::isStreamingSql(p.driver) && p.driver != quesail::DatabaseKind::DuckDb && p.driver!=quesail::DatabaseKind::Snowflake && p.driver!=quesail::DatabaseKind::DatabricksSql && p.driver!=quesail::DatabaseKind::Hive && !usesTranswarpWarehouse(p.driver) && !quesail::usesSparkObjectDialect(p.driver)) ||
      (!schema && (quesail::usesNativePostgres(p.driver) || quesail::usesPostgresDatabaseCatalogJdbc(p.driver) || quesail::usesGaussCatalog(p.driver)));
  const bool mysql = quesail::isMySqlFamily(p.driver);
  if (owner)
    fields->addRow("所有者", owner_);
  else
    owner_->hide();
  if (mysql || firebird) {
    fields->addRow("字符集", charset_);
    if (firebird) {
      charset_->addItems({"UTF8", "NONE", "ASCII", "ISO8859_1", "WIN1252", "GB18030"});
      charset_->setCurrentText("UTF8");
    }
  } else
    charset_->hide();
  if (mysql || (!schema && p.driver == quesail::DatabaseKind::SQLServer))
    fields->addRow("排序规则", collation_);
  else
    collation_->hide();
  if (!schema && (p.driver==quesail::DatabaseKind::OpenTenBase || quesail::usesGaussCatalog(p.driver))) {
    sqlCompatibility_=new quesail::ui::Select(form_);
    sqlCompatibility_->setObjectName("namespaceSqlCompatibility");
    sqlCompatibility_->addItem("服务器默认",QString{});
    const bool gauss = quesail::usesGaussCatalog(p.driver);
    sqlCompatibility_->addItem("PostgreSQL",gauss ? "PG" : "postgresql");
    sqlCompatibility_->addItem("Oracle 兼容",gauss ? "A" : "opentenbase_ora");
    if (gauss) {
      sqlCompatibility_->addItem("MySQL 兼容","B");
      sqlCompatibility_->addItem("Teradata 兼容","C");
      if (p.driver==quesail::DatabaseKind::GaussDb)
        sqlCompatibility_->addItem("MySQL 兼容（M 模式）","M");
    }
    fields->addRow("SQL 兼容模式",sqlCompatibility_);
    connect(sqlCompatibility_,qOverload<int>(&QComboBox::currentIndexChanged),this,[this] { updatePreview(); });
  }
  password_ = textInput("namespacePassword");
  password_->setEchoMode(QLineEdit::Password);
  confirmPassword_ = textInput("namespaceConfirmPassword");
  confirmPassword_->setEchoMode(QLineEdit::Password);
  tablespace_ = select("namespaceTablespace", "默认");
  temporaryTablespace_ = select("namespaceTemporaryTablespace", "默认");
  quota_ = new quesail::ui::NumberInput(form_);
  quota_->setObjectName("namespaceQuota");
  quota_->setRange(0, 1048576);
  quota_->setSuffix(" MiB");
  quota_->setSpecialValueText("不分配配额");
  grantSession_ = new quesail::ui::CheckBox("允许登录（CREATE SESSION）", form_);
  grantSession_->setObjectName("namespaceGrantSession");
  grantSession_->setChecked(true);
  locked_ = new quesail::ui::CheckBox("锁定账户", form_);
  locked_->setObjectName("namespaceLocked");
  if (oracle) {
    name_->setPlaceholderText("保持输入的大小写，如 APP_USER");
    fields->addRow("密码", password_);
    fields->addRow("确认密码", confirmPassword_);
    fields->addRow("默认表空间", tablespace_);
    fields->addRow({}, grantSession_);
    if (oceanBase) {
      temporaryTablespace_->hide();
      quota_->hide();
      locked_->hide();
    } else {
      fields->addRow("临时表空间", temporaryTablespace_);
      fields->addRow("默认表空间配额", quota_);
      fields->addRow({}, locked_);
    }
    auto *hint = new QLabel(oceanBase
        ? "在当前 Oracle 租户创建用户。可选择默认逻辑表空间。"
        : "连接目标 PDB 创建本地用户。仅授予勾选的登录权限；建表等权限可随后按需授予。密码不会保存到本地。");
    hint->setObjectName("muted");
    hint->setWordWrap(true);
    fields->addRow({}, hint);
  } else {
    for (auto *control : QList<QWidget *>{password_, confirmPassword_, tablespace_,
                                         temporaryTablespace_, quota_, grantSession_, locked_})
      control->hide();
    if (teradata) {
      quota_->show();
      quota_->setSpecialValueText("0 MiB");
      fields->addRow("永久空间", quota_);
    }
  }
  path_ = textInput("namespaceFile");
  if (local) {
    auto *pathRow = new QWidget(form_);
    auto *line = connectionForm::inlineRow(pathRow);
    line->addWidget(path_, 1);
    auto *browse = new quesail::ui::PushButton("选择", pathRow);
    browse->setObjectName("namespaceBrowse");
    connectionForm::buttonIcon(browse, "folder-open");
    line->addWidget(browse);
    fields->addRow("数据库文件", pathRow);
    const QString siblingDir = !p.database.trimmed().isEmpty()
                                   ? QFileInfo(p.database).absolutePath()
                                   : QDir::homePath();
    if (localFirebird) {
      connect(path_, &QLineEdit::textEdited, this, [this] { pathEditedByUser_ = true; });
      connect(name_, &QLineEdit::textChanged, this, [this, siblingDir] {
        if (pathEditedByUser_)
          return;
        QString base = name_->text().trimmed();
        base.replace(QLatin1Char('/'), QLatin1Char('_'));
        base.replace(QLatin1Char('\\'), QLatin1Char('_'));
        const QSignalBlocker blocker(path_);
        if (base.isEmpty()) {
          path_->clear();
        } else {
          if (!base.endsWith(QStringLiteral(".fdb"), Qt::CaseInsensitive) &&
              !base.endsWith(QStringLiteral(".gdb"), Qt::CaseInsensitive))
            base += QStringLiteral(".fdb");
          path_->setText(QDir(siblingDir).filePath(base));
        }
        updatePreview();
      });
    }
    connect(browse, &QPushButton::clicked, this, [this, localFirebird, siblingDir] {
      if (localFirebird) {
        QString defaultName = name_->text().trimmed();
        defaultName.replace(QLatin1Char('/'), QLatin1Char('_'));
        defaultName.replace(QLatin1Char('\\'), QLatin1Char('_'));
        if (defaultName.isEmpty())
          defaultName = QStringLiteral("new-database.fdb");
        else if (!defaultName.endsWith(QStringLiteral(".fdb"), Qt::CaseInsensitive) &&
                 !defaultName.endsWith(QStringLiteral(".gdb"), Qt::CaseInsensitive))
          defaultName += QStringLiteral(".fdb");
        const QString initialPath = !path_->text().trimmed().isEmpty()
                                        ? path_->text().trimmed()
                                        : QDir(siblingDir).filePath(defaultName);
        auto file = QFileDialog::getSaveFileName(
            this, "新建 Firebird 数据库", initialPath,
            "Firebird (*.fdb *.gdb);;所有文件 (*)", nullptr,
            QFileDialog::DontConfirmOverwrite);
        if (!file.isEmpty()) {
          if (!file.endsWith(QStringLiteral(".fdb"), Qt::CaseInsensitive) &&
              !file.endsWith(QStringLiteral(".gdb"), Qt::CaseInsensitive))
            file += QStringLiteral(".fdb");
          pathEditedByUser_ = true;
          path_->setText(file);
        }
        return;
      }
      QString defaultName = name_->text().trimmed();
      if (defaultName.isEmpty())
        defaultName = QStringLiteral("new-database.db");
      else if (!defaultName.contains(QLatin1Char('.')))
        defaultName += QStringLiteral(".db");
      auto file = QFileDialog::getSaveFileName(
          this, "新建 SQLite 数据库",
          quesail::ui::defaultSaveFilePath(this, defaultName, path_->text()),
          "SQLite (*.db *.sqlite *.sqlite3);;所有文件 (*)", nullptr,
          QFileDialog::DontConfirmOverwrite);
      if (!file.isEmpty())
        path_->setText(file);
    });
  } else
    path_->hide();
  preview_ = appearance::sqlPreview(layout, p.driver, "namespaceSqlPreview");
  preview_->setPlaceholderText("填写创建设置后显示预览。");
  auto *footer = new QHBoxLayout;
  message_ = appearance::message({});
  message_->setObjectName("namespaceMessage");
  footer->addWidget(message_, 1);
  retry_ = new quesail::ui::PushButton("重新加载选项");
  retry_->setObjectName("namespaceRetry");
  retry_->hide();
  footer->addWidget(retry_);
  buttons_ =
      new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
  auto *create = buttons_->button(QDialogButtonBox::Ok);
  create->setObjectName("executeNamespaceCreate");
  create->setText(cql ? (keyspace_.isEmpty() ? "创建键空间" : "保存修改")
                      : oracle ? "创建用户" : schema ? "创建 Schema" : "创建数据库");
  buttons_->button(QDialogButtonBox::Cancel)->setText("取消");
  footer->addWidget(buttons_);
  layout->addLayout(footer);
  connect(buttons_, &QDialogButtonBox::accepted, this,
          &NamespaceDialog::accept);
  connect(buttons_, &QDialogButtonBox::rejected, this,
          &NamespaceDialog::reject);
  connect(retry_, &QPushButton::clicked, this, &NamespaceDialog::loadOptions);
  for (auto *input : {name_, path_, password_, confirmPassword_, firstCollection_})
    if (input) connect(input, &QLineEdit::textChanged, this, &NamespaceDialog::updatePreview);
  for (auto *combo :
       {owner_, charset_, collation_, tablespace_, temporaryTablespace_})
    connect(combo, &QComboBox::currentTextChanged, this, [this, combo] {
      if (combo == charset_)
        updateCollations();
      updatePreview();
    });
  const auto commitCharset = [this] {
    updateCollations(true);
    updatePreview();
  };
  connect(charset_, qOverload<int>(&QComboBox::activated), this, commitCharset);
  connect(charset_->lineEdit(), &QLineEdit::editingFinished, this, commitCharset);
  connect(quota_, qOverload<int>(&QSpinBox::valueChanged), this,
          &NamespaceDialog::updatePreview);
  if (cql) {
    connect(replication_, &QPlainTextEdit::textChanged, this, &NamespaceDialog::updatePreview);
    connect(durableWrites_, &QCheckBox::toggled, this, &NamespaceDialog::updatePreview);
  }
  for (auto *check : {grantSession_, locked_})
    connect(check, &QCheckBox::toggled, this, &NamespaceDialog::updatePreview);
  connect(&service_, &quesail::QueryService::namespaceOptionsCompleted, this,
          [this](const QString &id, const quesail::NamespaceOptions &result) {
            if (id != optionsId_)
              return;
            loading_ = false;
            options_ = result;
            if (replication_) {
              if (result.keyspace) {
                const auto editable = quesail::editableKeyspaceReplication(*result.keyspace);
                replication_->setPlainText(editable.value_or(QString{}));
                replication_->setReadOnly(!editable);
                replication_->setPlaceholderText(editable ? QString{} : "当前复制策略需通过 CQL 修改");
                durableWrites_->setChecked(result.keyspace->durableWrites);
              } else if (keyspace_.isEmpty() && replication_->toPlainText().isEmpty() &&
                         !result.keyspaceDatacenter.isEmpty()) {
                replication_->setPlainText(result.keyspaceDatacenter + "=1");
              }
            }
            for (auto entry : {qMakePair(owner_, result.owners),
                               qMakePair(charset_, result.charsets),
                               qMakePair(tablespace_, result.tablespaces),
                               qMakePair(temporaryTablespace_,
                                         result.temporaryTablespaces)}) {
              const QSignalBlocker block(entry.first);
              auto text = entry.first->currentText();
              entry.first->clear();
              entry.first->addItem("");
              entry.first->addItems(entry.second);
              entry.first->setEditText(text);
            }
            updateCollations(true);
            retry_->setVisible(!result.error.isEmpty());
            message_->setText(result.error.isEmpty()
                                  ? QString{}
                                  : (keyspace_.isEmpty() ? quesail::trText(QStringLiteral("读取选项失败，可手动填写。\n%1"))
                                                         : quesail::trText(QStringLiteral("读取键空间失败。\n%1")))
                                        .arg(result.error));
            updatePreview();
          });
  connect(
      &service_, &quesail::QueryService::namespaceCompleted, this,
      [this](const QString &id, const quesail::NamespaceResult &result) {
        if (id != createId_)
          return;
        applying_ = false;
        partial_ = result.partial;
        form_->setEnabled(!partial_);
        buttons_->button(QDialogButtonBox::Cancel)->setEnabled(true);
        if (result.applied) {
          password_->clear();
          confirmPassword_->clear();
          QDialog::accept();
          return;
        }
        const auto error =
            partial_ ? result.error
            : result.cancelled
                ? QString(
                      "操作已停止，结果可能未确认，请刷新对象后核对再操作。")
                : result.error;
        message_->setText(error);
        updatePreview();
        quesail::ui::MessageDialog::warning(this, keyspace_.isEmpty() ? "创建失败" : "保存失败", error);
      });
  updatePreview();
  name_->setFocus();
  if (!local && !mongo && !firebird)
    QTimer::singleShot(0, this, &NamespaceDialog::loadOptions);
}
quesail::NamespaceDraft NamespaceDialog::draft() const {
  quesail::NamespaceDraft d;
  d.kind = kind_;
  d.name = name_->text();
  d.owner = owner_->currentText();
  d.charset = charset_->currentText();
  d.collation = collation_->currentText();
  if (sqlCompatibility_) d.sqlCompatibility=sqlCompatibility_->currentData().toString();
  d.filePath = path_->text().trimmed();
  d.password = password_->text();
  d.defaultTablespace = tablespace_->currentText();
  d.temporaryTablespace = temporaryTablespace_->currentText();
  d.quotaMiB = quota_->value();
  d.grantSession = grantSession_->isChecked();
  d.accountLocked = locked_->isChecked();
  if (firstCollection_) d.firstCollection = firstCollection_->text();
  if (replication_) {
    d.keyspaceReplication = replication_->toPlainText();
    d.keyspaceDurableWrites = durableWrites_->isChecked();
    d.keyspaceBaseline = options_.keyspace;
  }
  return d;
}
void NamespaceDialog::loadOptions() {
  optionsId_ = QUuid::createUuid().toString();
  if (service_.namespaceOptions(profile_, kind_, optionsId_, keyspace_)) {
    loading_ = true;
    retry_->hide();
    message_->setText("正在读取服务器选项…");
    updatePreview();
  } else {
    message_->setText("正在处理其他数据库操作，请稍后重新加载。");
    retry_->show();
  }
}
void NamespaceDialog::updateCollations(bool resetIncompatible) {
  const auto charset = charset_->currentText().trimmed();
  const bool knownCharset = options_.charsets.contains(charset, Qt::CaseInsensitive);
  QStringList choices;
  for (int i = 0; i < options_.collations.size(); ++i) {
    const auto collationCharset = options_.collationCharsets.value(i);
    if (!knownCharset || collationCharset.isEmpty() ||
        collationCharset.compare(charset, Qt::CaseInsensitive) == 0)
      choices << options_.collations[i];
  }
  const QSignalBlocker blocker(collation_);
  const auto old = collation_->currentText();
  const bool incompatible = resetIncompatible && options_.collations.contains(old, Qt::CaseInsensitive) &&
                            !choices.contains(old, Qt::CaseInsensitive);
  collation_->clear();
  collation_->addItem("");
  collation_->addItems(choices);
  collation_->setEditText(incompatible ? QString{} : old);
}
void NamespaceDialog::updatePreview() {
  auto *create = buttons_->button(QDialogButtonBox::Ok);
  if (name_->text().trimmed().isEmpty() || (!keyspace_.isEmpty() && !options_.keyspace)) {
    preview_->setSourceSql({});
    create->setEnabled(false);
    return;
  }
  bool valid = true;
  try {
    auto sql = quesail::namespaceSql(profile_, draft());
    if (quesail::usesOracleSql(profile_.driver) &&
        password_->text() != confirmPassword_->text())
      throw std::runtime_error("两次输入的密码不一致。");
    if (profile_.driver == quesail::DatabaseKind::SQLite) {
      sql = quesail::trText(QStringLiteral("-- SQLite 数据库由新文件创建，不执行 CREATE DATABASE。\n-- 文件：%1"))
                .arg(draft().filePath);
    } else if (profile_.driver == quesail::DatabaseKind::Firebird && profile_.firebirdEmbedded) {
      const auto charset = draft().charset.trimmed().isEmpty()
                               ? QStringLiteral("UTF8")
                               : draft().charset.trimmed().toUpper();
      sql = quesail::trText(QStringLiteral("-- Firebird 本地嵌入式数据库将创建新文件（字符集：%1）。\n-- 文件：%2"))
                .arg(charset, draft().filePath);
    }
    preview_->setSourceSql(sql);
  } catch (const std::exception &e) {
    valid = false;
    if (firstCollection_) {
      preview_->setSourceSql({});
      preview_->setPlaceholderText(QString::fromUtf8(e.what()));
    } else {
      preview_->setSourceSql("-- " + QString::fromUtf8(e.what()));
    }
  }
  create->setEnabled(valid && !loading_ && !applying_ && !partial_);
}
void NamespaceDialog::accept() {
  if (loading_ || applying_ || partial_ || name_->text().trimmed().isEmpty() ||
      (!keyspace_.isEmpty() && !options_.keyspace))
    return;
  if (quesail::usesOracleSql(profile_.driver) &&
      password_->text() != confirmPassword_->text()) {
    message_->setText("两次输入的密码不一致。");
    return;
  }
  if (quesail::isMySqlFamily(profile_.driver)) {
    updateCollations(true);
    updatePreview();
  }
  try {
    quesail::namespaceSql(profile_, draft());
  } catch (const std::exception &e) {
    message_->setText(QString::fromUtf8(e.what()));
    return;
  }
  createId_ = QUuid::createUuid().toString();
  if (service_.createNamespace(profile_, draft(), createId_)) {
    applying_ = true;
    form_->setEnabled(false);
    buttons_->button(QDialogButtonBox::Cancel)->setEnabled(false);
    message_->setText(keyspace_.isEmpty() ? "正在创建…" : "正在保存…");
    updatePreview();
  } else
    message_->setText("正在处理其他数据库操作，请稍后重试。");
}
void NamespaceDialog::reject() {
  if (applying_)
    return;
  if (loading_)
    service_.cancel();
  Dialog::reject();
}

NamespaceDropDialog::NamespaceDropDialog(quesail::DatabaseKind driver,
                                         quesail::NamespaceKind kind,
                                         const QString &name, const QString &sql,
                                         QWidget *parent, bool cascade,
                                         bool requireNameConfirm,
                                         const std::optional<quesail::ConnectionProfile> &impactProfile,
                                         bool canCheckDependencies)
    : Dialog(parent), driver_(driver), kind_(kind), cascade_(cascade),
      initialSql_(sql), impactProfile_(impactProfile),
      requireNameConfirm_(requireNameConfirm), name_(name),
      confirmation_(new quesail::ui::TextInput(this)) {
  using namespace quesail::ui;
  namespace appearance = databaseActionForm;
  const bool database = kind == quesail::NamespaceKind::Database;
  const auto command = buildCommandTitle(cascade_);
  setObjectName("namespaceDropDialog");
  setProperty("databaseAction", true);
  setWindowTitle(command);
  setMinimumSize(545, 400);
  resize(650, 460);

  auto *layout = appearance::layout(*this, command, name);
  titleLabel_ = findChild<QLabel *>(QStringLiteral("databaseActionTitle"));
  auto *warning = appearance::panel(layout, "databaseActionWarning");
  warningLabel_ = appearance::message(buildWarningText(cascade_), "databaseActionWarningText");
  warning->addWidget(warningLabel_);

  if (!database && impactProfile && quesail::supportsDependencyGraph(driver)) {
    quesail::CatalogNode schemaNode;
    schemaNode.kind = QStringLiteral("schema");
    schemaNode.database = impactProfile->database;
    schemaNode.schema = name;
    schemaNode.object = name;
    schemaNode.name = name;
    impactPanel_ = new DropImpactPanel(*impactProfile, {schemaNode}, cascade_, canCheckDependencies, this);
    layout->addWidget(impactPanel_);
    resize(720, 580);
  }

  preview_ = appearance::sqlPreview(layout, driver, "dropNamespaceSqlPreview");
  preview_->setSourceSql(sql);

  auto *cascadeHost = new QWidget(this);
  auto *cascadeOuter = new QVBoxLayout(cascadeHost);
  cascadeOuter->setContentsMargins(0, 0, 0, 0);
  auto *cascadeBox = appearance::panel(cascadeOuter, "databaseActionPanel");
  cascadeCheck_ = new CheckBox(quesail::trText(QStringLiteral("级联删除依赖对象 (CASCADE)")), cascadeHost);
  cascadeCheck_->setObjectName(QStringLiteral("namespaceDropCascadeCheck"));
  cascadeCheck_->setChecked(cascade_);
  cascadeBox->addWidget(cascadeCheck_);
  cascadeHint_ = appearance::message({}, "databaseActionHint");
  cascadeHint_->setObjectName(QStringLiteral("namespaceDropCascadeHint"));
  cascadeBox->addWidget(cascadeHint_);
  cascadeHint_->hide();
  cascadePanel_ = cascadeHost;
  layout->addWidget(cascadePanel_);
  cascadePanel_->hide();

  confirmation_->setObjectName("confirmNamespaceDrop");
  confirmation_->setPlaceholderText(name);
  if (requireNameConfirm_) {
    auto *confirmation = appearance::panel(layout);
    auto *prompt = appearance::message("输入完整名称确认删除", "databaseActionSection");
    prompt->setBuddy(confirmation_);
    confirmation->addWidget(prompt);
    confirmation_->setAccessibleName(prompt->text());
    confirmation->addWidget(confirmation_);
  } else {
    confirmation_->hide();
  }

  cascadePrompt_ = new QWidget(this);
  cascadePrompt_->setObjectName(QStringLiteral("namespaceDropCascadePrompt"));
  auto *promptOuter = new QVBoxLayout(cascadePrompt_);
  promptOuter->setContentsMargins(0, 0, 0, 0);
  auto *promptFrame = appearance::panel(promptOuter, "databaseActionWarning");
  auto *promptRow = new QHBoxLayout;
  promptRow->setContentsMargins(0, 0, 0, 0);
  promptRow->setSpacing(10);
  promptRow->addWidget(appearance::message(
      quesail::trText(QStringLiteral("其他对象依赖此对象导致无法直接删除。可切换为级联删除，核对影响对象与 SQL 后再确认执行。")),
      "databaseActionWarningText"), 1);
  switchToCascadeBtn_ = new Button(quesail::trText(QStringLiteral("切换为级联删除")),
                                   QStringLiteral("switchNamespaceToCascadeDrop"),
                                   QuickActionIcon::Remove);
  switchToCascadeBtn_->setParent(cascadePrompt_);
  promptRow->addWidget(switchToCascadeBtn_);
  promptFrame->addLayout(promptRow);
  layout->addWidget(cascadePrompt_);
  cascadePrompt_->hide();

  auto *footer = new QHBoxLayout;
  auto *feedback = feedback_ = appearance::message({}, "databaseActionHint");
  footer->addWidget(feedback, 1);
  auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
  auto *cancel = cancel_ = buttons->button(QDialogButtonBox::Cancel);
  cancel->setText("取消");
  cancel->setDefault(true);
  auto *drop = drop_ = buttons->addButton(command, QDialogButtonBox::AcceptRole);
  drop->setObjectName("executeNamespaceDrop");
  drop->setAutoDefault(false);
  drop->setEnabled(!requireNameConfirm_);
  connect(confirmation_, &QLineEdit::textChanged, this, [this, drop, feedback, name](const QString &value) {
    const bool match = !requireNameConfirm_ || value == name;
    drop->setEnabled(targetBlocker_.isEmpty() && match);
    if (!targetBlocker_.isEmpty()) feedback->setText(targetBlocker_);
    else feedback->setText(value.isEmpty() || match ? QString{} : QString("名称不匹配"));
  });
  connect(cascadeCheck_, &QCheckBox::toggled, this, [this](bool checked) {
    if (applying_) return;
    applyCascadeMode(checked);
  });
  connect(switchToCascadeBtn_, &QToolButton::clicked, this, [this] {
    if (applying_) return;
    if (!cascadeCheck_->isChecked()) cascadeCheck_->setChecked(true);
    else applyCascadeMode(true);
    if (cascadePrompt_) cascadePrompt_->hide();
    feedback_->setText(quesail::trText(QStringLiteral("已切换为级联删除，请核对上方依赖对象与 SQL 预览后再次点击“级联删除”确认执行。")));
  });
  if (impactPanel_) {
    connect(impactPanel_, &DropImpactPanel::analysisFinished, this, [this](int, int blockingItems) {
      if (cascadeSupported_ && !cascade_ && blockingItems > 0) {
        cascadeHint_->setText(quesail::trText(
            QStringLiteral("检测到 %1 个依赖对象可能阻止直接删除，可勾选上方选项使用 CASCADE 级联删除。"))
            .arg(blockingItems));
        cascadeHint_->show();
      } else {
        cascadeHint_->hide();
      }
    });
  }
  connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  footer->addWidget(buttons);
  layout->addLayout(footer);
  refreshCascadeAvailability();
  if (impactPanel_) impactPanel_->startAnalysis();
  if (!database && impactProfile_ && canCheckDependencies && quesail::supportsUserBoundDefaultSchema(driver_)) {
    auto tok = quesail::cancellation();
    runDatabaseJob(
        this,
        [p = *impactProfile_, kind = kind_, name = name_, tok] {
          return quesail::inspectNamespaceDropTarget(p, kind, name, tok);
        },
        [this](std::optional<quesail::NamespaceDropTargetInfo> info, const QString &) {
          if (!info) return;
          if (!info->blocker.isEmpty()) {
            applyTargetBlocker(info->blocker);
          } else if (info->isUserBoundDefaultSchema && driver_ != quesail::DatabaseKind::Oracle) {
            enterBoundUserDropMode(info->ownerUser.isEmpty() ? name_ : info->ownerUser);
          }
        });
  }
  if (requireNameConfirm_) confirmation_->setFocus();
  else cancel_->setFocus();
}

QString NamespaceDropDialog::buildCommandTitle(bool cascade) const {
  const bool database = kind_ == quesail::NamespaceKind::Database;
  const bool keyspace = quesail::isCqlFamily(driver_);
  const auto object = keyspace ? QStringLiteral("键空间") : database ? QStringLiteral("数据库")
                      : (driver_ == quesail::DatabaseKind::Oracle || boundUserDropMode_)
                          ? QStringLiteral("用户 / Schema") : QStringLiteral("Schema");
  const bool force = database && cascade && driver_ == quesail::DatabaseKind::CustomPostgres;
  return quesail::trText((force ? QStringLiteral("强制删除") : cascade ? QStringLiteral("级联删除") : QStringLiteral("删除")) + object);
}

QString NamespaceDropDialog::buildWarningText(bool cascade) const {
  const bool database = kind_ == quesail::NamespaceKind::Database;
  const bool keyspace = quesail::isCqlFamily(driver_);
  const bool force = database && cascade && driver_ == quesail::DatabaseKind::CustomPostgres;
  if (boundUserDropMode_ && driver_ != quesail::DatabaseKind::Oracle) {
    const QString owner = boundOwnerUser_.isEmpty() ? name_ : boundOwnerUser_;
    return quesail::trText(
               QStringLiteral("「%1」是数据库用户「%2」的同名默认 Schema，当前数据库不允许单独执行 DROP SCHEMA。继续执行将运行 DROP USER，同时删除该用户账号、权限及其默认 Schema 下的对象。"))
        .arg(name_, owner);
  }
  return quesail::trText(
      keyspace ? QStringLiteral("将永久删除此键空间及其中的表、视图以及数据。本地标签和草稿会保留。")
      : quesail::isMongoFamily(driver_) ? QStringLiteral("将永久删除此数据库及其中的集合、索引和数据。目标数据库会话会关闭，本地标签和草稿会保留。")
      : driver_ == quesail::DatabaseKind::Dolt ? QStringLiteral("将删除整个 Dolt 仓库，影响所有分支、提交历史和数据。目标会话会关闭，本地标签和草稿会保留。")
      : driver_ == quesail::DatabaseKind::Firebird ? QStringLiteral("将永久删除服务器上的数据库文件及关联文件。Firebird 会拒绝删除仍有其他活动连接的数据库。")
      : driver_ == quesail::DatabaseKind::Snowflake
          ? (cascade ? QStringLiteral("将删除此命名空间及其中对象，并级联删除引用其主键或唯一键的外键。")
                     : QStringLiteral("将删除此命名空间及其中对象。存在引用其主键或唯一键的外键时，Snowflake 会拒绝删除。"))
      : force ? QStringLiteral("将永久删除数据库及其内容。服务器会尝试终止连接到目标数据库的其他会话，未提交事务会回滚。")
      : database
          ? QStringLiteral("将永久删除数据库及其内容。目标库会话会关闭，未提交事务会回滚。本地标签和草稿会保留。")
          : cascade && driver_ == quesail::DatabaseKind::Db2
                    ? QStringLiteral("将删除此 Schema 及其中对象。发现其他 Schema 中的目录依赖时，应用会停止。操作需要 Db2 的 ADMIN_DROP_SCHEMA 权限和 SYSTOOLSPACE 表空间。")
          : cascade && driver_ == quesail::DatabaseKind::SQLServer
                    ? QStringLiteral("将删除此 Schema 及其中对象。发现范围外的依赖后回滚操作。")
          : cascade && driver_ == quesail::DatabaseKind::DuckDb
                    ? QStringLiteral("将删除此 Schema 及其中的对象。其他 Schema 中引用这些对象的视图可能失效。")
          : cascade ? QStringLiteral("将删除此对象及其中的内容，也可能删除其他 Schema 中的依赖对象。")
                    : QStringLiteral("将删除此对象。数据库会拒绝删除仍有对象或被依赖的 Schema。"));
}

void NamespaceDropDialog::refreshCascadeAvailability() {
  const bool database = kind_ == quesail::NamespaceKind::Database;
  const QString kindKey = database ? QStringLiteral("database") : QStringLiteral("schema");
  bool supported = cascade_;
  if (!supported && !(database && driver_ == quesail::DatabaseKind::CustomPostgres) &&
      quesail::supportsObjectCascade(driver_, kindKey)) {
    try {
      if (sqlBuilder_)
        supported = !sqlBuilder_(true).trimmed().isEmpty();
      else if (impactProfile_)
        supported = !quesail::dropNamespaceSql(*impactProfile_, kind_, name_, true).trimmed().isEmpty();
    } catch (const std::exception &) {
      supported = false;
    }
  }
  cascadeSupported_ = supported;
  if (cascadeCheck_) {
    const QSignalBlocker blocker(cascadeCheck_);
    cascadeCheck_->setChecked(cascade_);
  }
  if (cascadePanel_) cascadePanel_->setVisible(cascadeSupported_);
}

void NamespaceDropDialog::applyCascadeMode(bool cascade) {
  cascade_ = cascade;
  const QString command = buildCommandTitle(cascade_);
  setWindowTitle(command);
  if (titleLabel_) titleLabel_->setText(command);
  if (warningLabel_) warningLabel_->setText(buildWarningText(cascade_));
  QString nextSql = initialSql_;
  try {
    if (boundUserDropMode_ && impactProfile_)
      nextSql = quesail::dropBoundUserSql(*impactProfile_, boundOwnerUser_.isEmpty() ? name_ : boundOwnerUser_, cascade_);
    else if (sqlBuilder_) nextSql = sqlBuilder_(cascade_);
    else if (impactProfile_) nextSql = quesail::dropNamespaceSql(*impactProfile_, kind_, name_, cascade_);
  } catch (const std::exception &e) {
    feedback_->setText(QString::fromUtf8(e.what()));
  }
  if (preview_) preview_->setSourceSql(nextSql);
  if (impactPanel_) impactPanel_->setCascade(cascade_);
  if (drop_) drop_->setText(command);
  if (cascade_) {
    if (cascadeHint_) cascadeHint_->hide();
    if (cascadePrompt_) cascadePrompt_->hide();
  }
}

void NamespaceDropDialog::setSqlBuilder(std::function<QString(bool cascade)> builder) {
  sqlBuilder_ = std::move(builder);
  refreshCascadeAvailability();
}

void NamespaceDropDialog::setSubmit(std::function<bool()> submit) {
  submit_ = std::move(submit);
}

void NamespaceDropDialog::setSubmitWithCascade(std::function<bool(bool cascade)> submit) {
  submitWithCascade_ = std::move(submit);
}

void NamespaceDropDialog::enterBoundUserDropMode(const QString &ownerUser) {
  boundUserDropMode_ = true;
  boundOwnerUser_ = ownerUser.isEmpty() ? name_ : ownerUser;
  applyCascadeMode(cascade_);
  if (feedback_ && targetBlocker_.isEmpty())
    feedback_->setText(quesail::trText(QStringLiteral("已识别为同名用户默认 Schema，执行语句已切换为 DROP USER。")));
}

void NamespaceDropDialog::applyTargetBlocker(const QString &blocker) {
  targetBlocker_ = blocker;
  if (warningLabel_) warningLabel_->setText(blocker);
  if (feedback_) feedback_->setText(blocker);
  if (drop_) drop_->setEnabled(false);
}

void NamespaceDropDialog::setApplying(bool value) {
  applying_ = value;
  confirmation_->setEnabled(!value);
  cancel_->setEnabled(!value);
  drop_->setEnabled(!value && targetBlocker_.isEmpty() && (!requireNameConfirm_ || confirmation_->text() == name_));
  if (cascadeCheck_) cascadeCheck_->setEnabled(!value);
  if (switchToCascadeBtn_) switchToCascadeBtn_->setEnabled(!value);
}

void NamespaceDropDialog::done(int result) {
  if (applying_ || !targetBlocker_.isEmpty()) {
    if (result != QDialog::Accepted && !applying_) {
      if (impactPanel_) impactPanel_->cancel();
      Dialog::done(result);
    }
    return;
  }
  if (result != QDialog::Accepted) {
    if (impactPanel_) impactPanel_->cancel();
    Dialog::done(result);
    return;
  }
  if (requireNameConfirm_ && confirmation_->text() != name_) return;
  if (impactPanel_) impactPanel_->cancel();
  if (!submit_ && !submitWithCascade_) {
    Dialog::done(result);
    return;
  }
  if (cascadePrompt_) cascadePrompt_->hide();
  setApplying(true);
  feedback_->setText("正在删除，等待数据库返回结果…");
  const bool started = submitWithCascade_ ? submitWithCascade_(cascade_) : submit_();
  if (!started) {
    setApplying(false);
    feedback_->setText("删除未启动，请检查连接状态后重试。");
  }
}

void NamespaceDropDialog::finish(const quesail::NamespaceResult& result) {
  setApplying(false);
  if (result.applied) {
    Dialog::done(QDialog::Accepted);
    return;
  }
  if (result.cancelled) {
    feedback_->setText("删除已停止，请刷新目录核对结果");
    return;
  }
  if (result.requiresUserDrop && !boundUserDropMode_) {
    enterBoundUserDropMode(result.boundOwnerUser);
    if (confirmation_) confirmation_->clear();
    if (feedback_)
      feedback_->setText(quesail::trText(QStringLiteral("已切换为 DROP USER 预览，请核对上方提示与 SQL 后再次输入名称确认执行。")));
    return;
  }
  feedback_->setText(result.error);
  if (cascadePrompt_ && !cascade_ && cascadeSupported_ &&
      quesail::isDependencyBlockingDropError(driver_, result.error)) {
    cascadePrompt_->show();
  }
}
