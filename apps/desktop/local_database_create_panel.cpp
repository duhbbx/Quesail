// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "local_database_create_panel.hpp"

#include "export_paths.hpp"
#include "message_dialog.hpp"
#include "quesail/i18n.hpp"

#include <QButtonGroup>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QMetaObject>
#include <QPointer>
#include <QVBoxLayout>
#include <thread>

namespace {

QString fileDialogTitle(quesail::DatabaseKind kind, bool createMode) {
    if (createMode) {
        if (kind == quesail::DatabaseKind::H2 || kind == quesail::DatabaseKind::H2Legacy)
            return quesail::trText(QStringLiteral("新建 H2 数据库"));
        if (kind == quesail::DatabaseKind::DuckDb) return quesail::trText(QStringLiteral("新建 DuckDB 数据库"));
        if (kind == quesail::DatabaseKind::Firebird) return quesail::trText(QStringLiteral("新建 Firebird 数据库"));
        if (kind == quesail::DatabaseKind::Access) return quesail::trText(QStringLiteral("新建 Access 数据库"));
        return quesail::trText(QStringLiteral("新建 SQLite 数据库"));
    }
    if (kind == quesail::DatabaseKind::H2 || kind == quesail::DatabaseKind::H2Legacy)
        return quesail::trText(QStringLiteral("选择 H2 数据库"));
    if (kind == quesail::DatabaseKind::DuckDb) return quesail::trText(QStringLiteral("选择 DuckDB 数据库"));
    if (kind == quesail::DatabaseKind::Access) return quesail::trText(QStringLiteral("选择 Access 数据库"));
    if (kind == quesail::DatabaseKind::Firebird) return quesail::trText(QStringLiteral("选择 Firebird 数据库"));
    return quesail::trText(QStringLiteral("选择 SQLite 数据库"));
}

QString fileDialogFilter(quesail::DatabaseKind kind, bool createMode = false) {
    if (kind == quesail::DatabaseKind::H2 || kind == quesail::DatabaseKind::H2Legacy)
        return quesail::trText(QStringLiteral("H2 (*.mv.db)"));
    if (kind == quesail::DatabaseKind::DuckDb) return quesail::trText(QStringLiteral("DuckDB (*.duckdb *.db);;所有文件 (*)"));
    if (kind == quesail::DatabaseKind::Access) {
        return createMode
                   ? quesail::trText(QStringLiteral("Access 2007+ (*.accdb);;Access 2000-2003 (*.mdb);;所有文件 (*)"))
                   : quesail::trText(QStringLiteral("Access (*.mdb *.accdb)"));
    }
    if (kind == quesail::DatabaseKind::Firebird) return quesail::trText(QStringLiteral("Firebird (*.fdb *.gdb);;所有文件 (*)"));
    return quesail::trText(QStringLiteral("SQLite (*.db *.sqlite *.sqlite3);;所有文件 (*)"));
}

} // namespace

LocalDatabaseCreatePanel::LocalDatabaseCreatePanel(QWidget* parent) : QWidget(parent) {
    setObjectName(QStringLiteral("localDatabaseCreatePanel"));
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(6);

    auto* modeRow = new QHBoxLayout;
    modeRow->setContentsMargins(0, 0, 0, 0);
    modeRow->setSpacing(14);
    openExisting_ = new quesail::ui::RadioButton(quesail::trText(QStringLiteral("打开现有文件")), this);
    openExisting_->setObjectName(QStringLiteral("localDbOpenExisting"));
    createNew_ = new quesail::ui::RadioButton(quesail::trText(QStringLiteral("新建空数据库")), this);
    createNew_->setObjectName(QStringLiteral("localDbCreateNew"));
    auto* modeGroup = new QButtonGroup(this);
    modeGroup->addButton(openExisting_, 0);
    modeGroup->addButton(createNew_, 1);
    openExisting_->setChecked(true);
    modeRow->addWidget(openExisting_);
    modeRow->addWidget(createNew_);
    modeRow->addStretch();
    root->addLayout(modeRow);

    createDetails_ = new QWidget(this);
    createDetails_->setObjectName(QStringLiteral("localDbCreateDetails"));
    auto* detailsLayout = new QVBoxLayout(createDetails_);
    detailsLayout->setContentsMargins(0, 0, 0, 0);
    detailsLayout->setSpacing(6);

    pathPreview_ = new QLabel(createDetails_);
    pathPreview_->setObjectName(QStringLiteral("localDbPathPreview"));
    pathPreview_->setWordWrap(true);
    pathPreview_->setProperty("i18nSkip", true);
    detailsLayout->addWidget(pathPreview_);

    optionsToggle_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("初始化选项")), createDetails_);
    optionsToggle_->setObjectName(QStringLiteral("localDbOptionsToggle"));
    optionsToggle_->setCheckable(true);
    optionsToggle_->setChecked(false);
    optionsToggle_->setIcon(quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Unfold, false));
    optionsToggle_->setFlat(true);
    optionsToggle_->setCursor(Qt::PointingHandCursor);
    auto* toggleRow = new QHBoxLayout;
    toggleRow->setContentsMargins(0, 0, 0, 0);
    toggleRow->addWidget(optionsToggle_);
    toggleRow->addStretch();
    detailsLayout->addLayout(toggleRow);

    optionsBody_ = new QWidget(createDetails_);
    optionsBody_->setObjectName(QStringLiteral("localDbOptionsBody"));
    auto* bodyLayout = new QVBoxLayout(optionsBody_);
    bodyLayout->setContentsMargins(10, 6, 10, 6);
    bodyLayout->setSpacing(6);

    sqliteOptionsRow_ = new QWidget(optionsBody_);
    auto* sqLay = new QVBoxLayout(sqliteOptionsRow_);
    sqLay->setContentsMargins(0, 0, 0, 0);
    sqLay->setSpacing(6);
    auto* sqTop = new QHBoxLayout;
    sqTop->setContentsMargins(0, 0, 0, 0);
    sqTop->setSpacing(8);
    sqTop->addWidget(new QLabel(quesail::trText(QStringLiteral("日志模式")), sqliteOptionsRow_));
    sqliteJournal_ = new quesail::ui::Select(sqliteOptionsRow_);
    sqliteJournal_->setObjectName(QStringLiteral("localDbSqliteJournal"));
    sqliteJournal_->addItem(QStringLiteral("DELETE"), int(quesail::SqliteJournalMode::Delete));
    sqliteJournal_->addItem(QStringLiteral("WAL"), int(quesail::SqliteJournalMode::Wal));
    sqTop->addWidget(sqliteJournal_);
    sqTop->addSpacing(8);
    sqTop->addWidget(new QLabel(quesail::trText(QStringLiteral("页大小")), sqliteOptionsRow_));
    sqlitePageSize_ = new quesail::ui::Select(sqliteOptionsRow_);
    sqlitePageSize_->setObjectName(QStringLiteral("localDbSqlitePageSize"));
    for (int sz : {4096, 8192, 16384, 32768})
        sqlitePageSize_->addItem(QString::number(sz), sz);
    sqTop->addWidget(sqlitePageSize_);
    sqTop->addStretch();
    sqLay->addLayout(sqTop);
    sqliteForeignKeys_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("连接时默认启用外键约束")), sqliteOptionsRow_);
    sqliteForeignKeys_->setObjectName(QStringLiteral("localDbSqliteForeignKeys"));
    sqliteForeignKeys_->setChecked(true);
    sqLay->addWidget(sqliteForeignKeys_);
    bodyLayout->addWidget(sqliteOptionsRow_);

    h2OptionsRow_ = new QWidget(optionsBody_);
    auto* h2Lay = new QHBoxLayout(h2OptionsRow_);
    h2Lay->setContentsMargins(0, 0, 0, 0);
    h2Lay->setSpacing(8);
    h2Lay->addWidget(new QLabel(quesail::trText(QStringLiteral("兼容模式")), h2OptionsRow_));
    h2CompatMode_ = new quesail::ui::Select(h2OptionsRow_);
    h2CompatMode_->setObjectName(QStringLiteral("localDbH2CompatMode"));
    h2CompatMode_->addItem(quesail::trText(QStringLiteral("默认")), QString{});
    h2CompatMode_->addItem(QStringLiteral("MySQL"), QStringLiteral("MySQL"));
    h2CompatMode_->addItem(QStringLiteral("PostgreSQL"), QStringLiteral("PostgreSQL"));
    h2CompatMode_->addItem(QStringLiteral("Oracle"), QStringLiteral("Oracle"));
    h2Lay->addWidget(h2CompatMode_);
    h2Lay->addStretch();
    bodyLayout->addWidget(h2OptionsRow_);

    firebirdOptionsRow_ = new QWidget(optionsBody_);
    auto* fbLay = new QHBoxLayout(firebirdOptionsRow_);
    fbLay->setContentsMargins(0, 0, 0, 0);
    fbLay->setSpacing(8);
    fbLay->addWidget(new QLabel(quesail::trText(QStringLiteral("字符集")), firebirdOptionsRow_));
    firebirdCharset_ = new quesail::ui::Select(firebirdOptionsRow_);
    firebirdCharset_->setObjectName(QStringLiteral("localDbFirebirdCharset"));
    firebirdCharset_->addItem(QStringLiteral("UTF8"), QStringLiteral("UTF8"));
    firebirdCharset_->addItem(QStringLiteral("NONE"), QStringLiteral("NONE"));
    firebirdCharset_->addItem(QStringLiteral("ISO8859_1"), QStringLiteral("ISO8859_1"));
    fbLay->addWidget(firebirdCharset_);
    fbLay->addSpacing(8);
    fbLay->addWidget(new QLabel(quesail::trText(QStringLiteral("页大小")), firebirdOptionsRow_));
    firebirdPageSize_ = new quesail::ui::Select(firebirdOptionsRow_);
    firebirdPageSize_->setObjectName(QStringLiteral("localDbFirebirdPageSize"));
    for (int sz : {4096, 8192, 16384, 32768})
        firebirdPageSize_->addItem(QString::number(sz), sz);
    firebirdPageSize_->setCurrentIndex(1);
    fbLay->addWidget(firebirdPageSize_);
    fbLay->addStretch();
    bodyLayout->addWidget(firebirdOptionsRow_);

    accessOptionsRow_ = new QWidget(optionsBody_);
    auto* acLay = new QHBoxLayout(accessOptionsRow_);
    acLay->setContentsMargins(0, 0, 0, 0);
    acLay->setSpacing(8);
    acLay->addWidget(new QLabel(quesail::trText(QStringLiteral("文件格式")), accessOptionsRow_));
    accessFormatVersion_ = new quesail::ui::Select(accessOptionsRow_);
    accessFormatVersion_->setObjectName(QStringLiteral("localDbAccessFormatVersion"));
    accessFormatVersion_->addItem(QStringLiteral("Access 2010+ (.accdb)"), QStringLiteral("V2010"));
    accessFormatVersion_->addItem(QStringLiteral("Access 2007 (.accdb)"), QStringLiteral("V2007"));
    accessFormatVersion_->addItem(QStringLiteral("Access 2003 (.mdb)"), QStringLiteral("V2003"));
    accessFormatVersion_->addItem(QStringLiteral("Access 2000 (.mdb)"), QStringLiteral("V2000"));
    acLay->addWidget(accessFormatVersion_);
    acLay->addStretch();
    bodyLayout->addWidget(accessOptionsRow_);
    connect(accessFormatVersion_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] {
        updatePathPreview(lastRawPath_);
    });

    duckDbHint_ = new QLabel(
        quesail::trText(QStringLiteral("将创建空白 DuckDB 文件，创建后可直接执行 SQL 或查询本地 CSV / Parquet 文件。")),
        optionsBody_);
    duckDbHint_->setWordWrap(true);
    duckDbHint_->setObjectName(QStringLiteral("localDbDuckHint"));
    bodyLayout->addWidget(duckDbHint_);

    detailsLayout->addWidget(optionsBody_);
    optionsBody_->hide();
    root->addWidget(createDetails_);
    createDetails_->hide();

    connect(createNew_, &QRadioButton::toggled, this, [this](bool) {
        refreshModeVisibility();
        emit modeChanged(isCreateMode());
    });
    connect(optionsToggle_, &QPushButton::toggled, this, [this](bool checked) {
        optionsExpanded_ = checked;
        optionsBody_->setVisible(checked);
        optionsToggle_->setIcon(quesail::ui::quickActionIcon(
            checked ? quesail::ui::QuickActionIcon::Fold : quesail::ui::QuickActionIcon::Unfold, false));
    });

    quesail::ui::bindThemeRefresh(this, [this] { refreshThemeStyles(); });
}

void LocalDatabaseCreatePanel::refreshThemeStyles() {
    const auto& c = quesail::activeThemeSpec().colors;
    setStyleSheet(
        QStringLiteral(
            "QLabel#localDbPathPreview, QLabel#localDbDuckHint { color:%1; }"
            "QPushButton#localDbOptionsToggle { background:transparent; border:0; padding:2px 0; color:%2; font-weight:500; text-align:left; }"
            "QPushButton#localDbOptionsToggle:hover { color:%3; background:transparent; border:0; }"
            "QWidget#localDbOptionsBody { background:%4; border:1px solid %5; border-radius:3px; }")
            .arg(c.textSecondary, c.textPrimary, c.accentText, c.bgSubtle, c.borderSubtle));
}

bool LocalDatabaseCreatePanel::updateForDriver(quesail::DatabaseKind kind, bool h2FileMode,
                                               bool editing, bool remoteOrHttp) {
    kind_ = kind;
    h2FileMode_ = h2FileMode;
    const bool canCreate = !editing && !remoteOrHttp && !quesail::isManualJdbc(kind) &&
                           quesail::supportsLocalDatabaseCreation(kind, h2FileMode);
    allowed_ = canCreate;
    if (!canCreate && createNew_->isChecked()) {
        openExisting_->setChecked(true);
    }
    sqliteOptionsRow_->setVisible(kind == quesail::DatabaseKind::SQLite);
    h2OptionsRow_->setVisible(kind == quesail::DatabaseKind::H2 && h2FileMode);
    firebirdOptionsRow_->setVisible(kind == quesail::DatabaseKind::Firebird && h2FileMode);
    accessOptionsRow_->setVisible(kind == quesail::DatabaseKind::Access);
    duckDbHint_->setVisible(kind == quesail::DatabaseKind::DuckDb);
    refreshModeVisibility();
    return canCreate;
}

bool LocalDatabaseCreatePanel::isCreateMode() const {
    return allowed_ && createNew_->isChecked();
}

void LocalDatabaseCreatePanel::resetToOpenMode() {
    if (openExisting_->isChecked())
        return;
    openExisting_->setChecked(true);
    refreshModeVisibility();
}

void LocalDatabaseCreatePanel::refreshModeVisibility() {
    createDetails_->setVisible(isCreateMode());
}

QString LocalDatabaseCreatePanel::browseFile(QWidget* parent, quesail::DatabaseKind kind,
                                             bool h2FileMode, const QString& currentPath) const {
    const bool createMode = isCreateMode() && quesail::supportsLocalDatabaseCreation(kind, h2FileMode);
    const QString title = fileDialogTitle(kind, createMode);
    const QString dir = quesail::ui::defaultOpenDirectory(parent, currentPath);
    const QString filter = fileDialogFilter(kind, createMode);
    if (createMode) {
        const QString picked = QFileDialog::getSaveFileName(
            parent, title, dir, filter, nullptr, QFileDialog::DontConfirmOverwrite);
        if (picked.isEmpty())
            return {};
        quesail::LocalDatabaseCreateOptions opts;
        opts.driver = kind;
        opts.targetPath = picked;
        if (accessFormatVersion_)
            opts.accessFormatVersion = accessFormatVersion_->currentData().toString();
        return quesail::normalizeLocalDatabasePathForOptions(opts);
    }
    return QFileDialog::getOpenFileName(parent, title, dir, filter);
}

void LocalDatabaseCreatePanel::updatePathPreview(const QString& rawPath) const {
    const_cast<LocalDatabaseCreatePanel*>(this)->lastRawPath_ = rawPath;
    if (!isCreateMode()) {
        pathPreview_->clear();
        return;
    }
    if (rawPath.trimmed().isEmpty()) {
        pathPreview_->setText(quesail::trText(QStringLiteral("请选择保存位置；点击「创建并保存」时才会写入文件。")));
        return;
    }
    quesail::LocalDatabaseCreateOptions opts;
    opts.driver = kind_;
    opts.targetPath = rawPath;
    if (accessFormatVersion_)
        opts.accessFormatVersion = accessFormatVersion_->currentData().toString();
    const QString normalized = quesail::normalizeLocalDatabasePathForOptions(opts);
    pathPreview_->setText(normalized.isEmpty()
                              ? quesail::trText(QStringLiteral("请输入有效的文件路径。"))
                              : quesail::trText(QStringLiteral("将创建文件：%1")).arg(normalized));
}

quesail::LocalDatabaseCreateOptions LocalDatabaseCreatePanel::buildOptions(
    const quesail::ConnectionProfile& profile) const {
    quesail::LocalDatabaseCreateOptions opts;
    opts.driver = profile.driver;
    opts.targetPath = profile.database;
    opts.sqliteJournalMode = static_cast<quesail::SqliteJournalMode>(sqliteJournal_->currentData().toInt());
    opts.sqlitePageSize = sqlitePageSize_->currentData().toInt();
    opts.sqliteForeignKeys = sqliteForeignKeys_->isChecked();
    if (profile.driver == quesail::DatabaseKind::SQLite) {
        opts.sqliteEncrypt = profile.sqlite.sqlCipherEnabled;
        opts.sqlCipherCompatibility = profile.sqlite.sqlCipherCompatibility;
        opts.sqlCipherKdfIter = profile.sqlite.sqlCipherKdfIter;
        opts.sqlCipherPageSize = profile.sqlite.sqlCipherPageSize;
        opts.sqlCipherLibraryPath = profile.sqlite.sqlCipherLibraryPath;
    } else if (profile.driver == quesail::DatabaseKind::Access) {
        opts.accessFormatVersion = accessFormatVersion_
                                       ? accessFormatVersion_->currentData().toString()
                                       : QStringLiteral("V2010");
    }
    opts.user = profile.user.isEmpty() ? QStringLiteral("sa") : profile.user;
    opts.password = profile.password;
    opts.jdbcDriverJar = profile.jdbcDriverJar;
    opts.h2CompatibilityMode = h2CompatMode_->currentData().toString();
    opts.firebirdCharset = firebirdCharset_ ? firebirdCharset_->currentData().toString() : QStringLiteral("UTF8");
    opts.firebirdPageSize = firebirdPageSize_ ? firebirdPageSize_->currentData().toInt() : 8192;
    opts.firebirdEmbeddedRoot = profile.firebirdEmbeddedRoot;
    opts.connectTimeoutSeconds = profile.advanced.connectTimeout > 0 ? profile.advanced.connectTimeout : 10;
    return opts;
}

void LocalDatabaseCreatePanel::applyCreatedProfileDefaults(quesail::ConnectionProfile& profile) const {
    if (profile.driver == quesail::DatabaseKind::SQLite) {
        if (profile.sqlite.sqlCipherEnabled) {
            profile.sqlite.foreignKeys = sqliteForeignKeys_->isChecked();
            profile.sqlite.journalMode =
                (sqliteJournal_->currentData().toInt() == int(quesail::SqliteJournalMode::Wal))
                    ? QStringLiteral("WAL")
                    : QStringLiteral("DELETE");
            profile.credentialSource = quesail::CredentialSource::Prompt;
            profile.savePassword = false;
        } else if (sqliteForeignKeys_->isChecked() &&
                   profile.advanced.initialSql.trimmed().isEmpty()) {
            profile.advanced.initialSql = QStringLiteral("PRAGMA foreign_keys = ON;");
        }
    } else if (profile.driver == quesail::DatabaseKind::Access) {
        profile.readOnly = false;
    } else if (profile.driver == quesail::DatabaseKind::H2 && profile.h2File) {
        const QString mode = h2CompatMode_->currentData().toString();
        if (!mode.isEmpty() && !profile.advanced.extraOptions.contains(QStringLiteral("MODE="), Qt::CaseInsensitive)) {
            if (!profile.advanced.extraOptions.trimmed().isEmpty())
                profile.advanced.extraOptions += QLatin1Char('\n');
            profile.advanced.extraOptions += QStringLiteral("MODE=") + mode;
        }
    }
}

void LocalDatabaseCreatePanel::syncHostControls(quesail::ui::PushButton* browseBtn,
                                                quesail::ui::PushButton* saveBtn,
                                                quesail::ui::TextInput* pathEdit,
                                                quesail::ui::CheckBox* readOnlyCheck,
                                                quesail::DatabaseKind kind,
                                                bool h2FileMode,
                                                bool remoteOrHttp) const {
    const bool createMode = isCreateMode();
    if (browseBtn)
        browseBtn->setText(createMode ? quesail::trText(QStringLiteral("选择位置"))
                                      : quesail::trText(QStringLiteral("浏览")));
    if (saveBtn)
        saveBtn->setText(createMode ? quesail::trText(QStringLiteral("创建并保存"))
                                    : quesail::trText(QStringLiteral("保存连接")));
    if (readOnlyCheck && createMode) {
        readOnlyCheck->setChecked(false);
        readOnlyCheck->setEnabled(false);
    }
    if (pathEdit) {
        if (createMode) {
            pathEdit->setPlaceholderText(
                kind == quesail::DatabaseKind::H2 && h2FileMode
                    ? quesail::trText(QStringLiteral("选择新 .mv.db 文件保存位置"))
                    : kind == quesail::DatabaseKind::Firebird && h2FileMode
                    ? quesail::trText(QStringLiteral("选择新 Firebird .fdb 文件保存位置"))
                    : kind == quesail::DatabaseKind::Access
                    ? quesail::trText(QStringLiteral("选择新 Access (.accdb / .mdb) 文件保存位置"))
                    : kind == quesail::DatabaseKind::DuckDb
                    ? quesail::trText(QStringLiteral("选择新 DuckDB 文件保存位置"))
                    : quesail::trText(QStringLiteral("选择新 SQLite 数据库文件保存位置")));
        } else if (kind == quesail::DatabaseKind::SQLite) {
            pathEdit->setPlaceholderText(
                remoteOrHttp ? quesail::trText(QStringLiteral("填写 SSH 服务器上的绝对路径"))
                             : quesail::trText(QStringLiteral("选择现有 SQLite 数据库文件")));
        }
    }
    updatePathPreview(pathEdit ? pathEdit->text() : QString{});
}

void LocalDatabaseCreatePanel::showPreflightFeedback(
    const quesail::ConnectionProfile& profile,
    const std::function<void(const QString&, const QString&)>& setResult) const {
    const auto opts = buildOptions(profile);
    const auto check = quesail::preflightLocalDatabaseCreate(opts);
    const auto& c = quesail::activeThemeSpec().colors;
    setResult(check.message, check.ok ? c.success : c.danger);
}

void LocalDatabaseCreatePanel::beginCreateSave(
    QWidget* host,
    const quesail::ConnectionProfile& profile,
    const quesail::Cancellation& cancel,
    const std::function<void(bool)>& setBusy,
    const std::function<void(const QString&, const QString&)>& setResult,
    const std::function<void(const QString&)>& onCreated) const {
    auto opts = buildOptions(profile);
    auto check = quesail::preflightLocalDatabaseCreate(opts);
    const auto& c = quesail::activeThemeSpec().colors;
    if (!check.ok) {
        if (!check.normalizedPath.isEmpty() && QFileInfo(check.normalizedPath).isFile()) {
            const auto choice = quesail::ui::MessageDialog::question(
                host,
                quesail::trText(QStringLiteral("覆盖已有文件")),
                quesail::trText(QStringLiteral("文件已存在：\n%1\n是否覆盖并创建新的空数据库？")).arg(check.normalizedPath),
                QMessageBox::Yes | QMessageBox::No,
                QMessageBox::No);
            if (choice != QMessageBox::Yes)
                return;
            opts.overwriteExisting = true;
            check = quesail::preflightLocalDatabaseCreate(opts);
            if (!check.ok) {
                setResult(check.message, c.danger);
                return;
            }
        } else {
            setResult(check.message, c.danger);
            return;
        }
    }
    setBusy(true);
    setResult(quesail::trText(QStringLiteral("正在创建空数据库")), {});
    runCreateAsync(host, opts, cancel, [setBusy, setResult, onCreated, danger = c.danger](
                                           const quesail::LocalDatabaseCreateResult& res) {
        setBusy(false);
        if (!res.ok) {
            setResult(res.message, danger);
            return;
        }
        onCreated(res.normalizedPath);
    });
}

void LocalDatabaseCreatePanel::runCreateAsync(
    QWidget* host,
    const quesail::LocalDatabaseCreateOptions& options,
    const quesail::Cancellation& cancel,
    std::function<void(const quesail::LocalDatabaseCreateResult&)> onDone) {
    QPointer<QWidget> target(host);
    std::thread([target, options, cancel, onDone = std::move(onDone)]() mutable {
        quesail::LocalDatabaseCreateResult result;
        try {
            result = quesail::createLocalDatabase(options, cancel);
        } catch (const std::exception& error) {
            result = {false, options.targetPath, QString::fromUtf8(error.what())};
        } catch (...) {
            result = {false, options.targetPath, quesail::trText(QStringLiteral("创建本地数据库时发生未知错误。"))};
        }
        if (!target)
            return;
        QMetaObject::invokeMethod(
            target.data(),
            [target, result = std::move(result), onDone = std::move(onDone)]() mutable {
                if (!target)
                    return;
                if (onDone)
                    onDone(result);
            },
            Qt::QueuedConnection);
    }).detach();
}
