// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "sqlite_connection_panel.hpp"

#include "components.hpp"
#include "quesail/driver_packages.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sqlite_ops.hpp"
#include "sqlcipher_installer.hpp"

#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QVBoxLayout>

SqliteConnectionPanel::SqliteConnectionPanel(QWidget *parent) : QWidget(parent) {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(6);

    auto *form = new QFormLayout();
    form->setContentsMargins(0, 0, 0, 0);
    form->setSpacing(6);

    inMemory_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("内存数据库 (:memory:)")), this);
    immutable_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("只读不可变模式 (immutable=1)")), this);
    foreignKeys_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("启用外键约束 (PRAGMA foreign_keys)")), this);
    foreignKeys_->setChecked(true);

    busyTimeoutMs_ = new quesail::ui::NumberInput(this);
    busyTimeoutMs_->setRange(0, 600000);
    busyTimeoutMs_->setValue(5000);

    journalMode_ = new quesail::ui::Select(this);
    journalMode_->addItem(quesail::trText(QStringLiteral("保持默认")), QString());
    for (const QString &m : {QStringLiteral("WAL"), QStringLiteral("DELETE"),
                             QStringLiteral("TRUNCATE"), QStringLiteral("PERSIST"),
                             QStringLiteral("MEMORY")}) {
        journalMode_->addItem(m, m);
    }

    attachedDbs_ = new QPlainTextEdit(this);
    attachedDbs_->setMaximumHeight(64);
    attachedDbs_->setPlaceholderText(quesail::trText(QStringLiteral("每行一个：alias=/path/to/extra.db")));
    extensions_ = new QPlainTextEdit(this);
    extensions_->setMaximumHeight(64);
    extensions_->setPlaceholderText(quesail::trText(QStringLiteral("每行一个扩展库路径（.dylib / .so / .dll）")));

    form->addRow(QString(), inMemory_);
    form->addRow(QString(), immutable_);
    form->addRow(QString(), foreignKeys_);
    form->addRow(quesail::trText(QStringLiteral("锁等待超时 (ms)")), busyTimeoutMs_);
    form->addRow(quesail::trText(QStringLiteral("会话日志模式")), journalMode_);
    form->addRow(quesail::trText(QStringLiteral("附加数据库 (ATTACH)")), attachedDbs_);
    form->addRow(quesail::trText(QStringLiteral("动态扩展库")), extensions_);
    root->addLayout(form);

    sqlCipherEnabled_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("启用 SQLCipher 加密（密钥在常规页填写）")), this);
    root->addWidget(sqlCipherEnabled_);

    cipherBox_ = new QWidget(this);
    auto *cipherForm = new QFormLayout(cipherBox_);
    cipherForm->setContentsMargins(16, 2, 0, 0);
    cipherForm->setSpacing(6);

    cipherCompat_ = new quesail::ui::Select(cipherBox_);
    for (int v : {4, 3, 2, 1})
        cipherCompat_->addItem(QStringLiteral("SQLCipher %1").arg(v), v);
    cipherKdfIter_ = new quesail::ui::NumberInput(cipherBox_);
    cipherKdfIter_->setRange(0, 2000000);
    cipherKdfIter_->setSpecialValueText(quesail::trText(QStringLiteral("默认")));
    cipherPageSize_ = new quesail::ui::Select(cipherBox_);
    cipherPageSize_->addItem(quesail::trText(QStringLiteral("默认")), 0);
    for (int ps : {4096, 1024, 2048, 8192, 16384, 32768, 65536})
        cipherPageSize_->addItem(QString::number(ps), ps);

    auto *libRow = new QHBoxLayout();
    cipherLibraryPath_ = new quesail::ui::TextInput(cipherBox_);
    cipherLibraryPath_->setPlaceholderText(quesail::trText(QStringLiteral("留空自动探测 libsqlcipher")));
    cipherBrowse_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("浏览")), cipherBox_);
    libRow->addWidget(cipherLibraryPath_, 1);
    libRow->addWidget(cipherBrowse_);

    cipherForm->addRow(quesail::trText(QStringLiteral("兼容版本")), cipherCompat_);
    cipherForm->addRow(quesail::trText(QStringLiteral("KDF 迭代次数")), cipherKdfIter_);
    cipherForm->addRow(quesail::trText(QStringLiteral("加密页大小")), cipherPageSize_);
    cipherForm->addRow(quesail::trText(QStringLiteral("libsqlcipher 路径")), libRow);

    auto *cipherStatusRow = new QHBoxLayout();
    cipherStatusRow->setContentsMargins(0, 0, 0, 0);
    cipherStatusRow->setSpacing(8);
    cipherStatusLabel_ = new QLabel(cipherBox_);
    cipherStatusLabel_->setObjectName(QStringLiteral("sqliteSqlCipherStatusLabel"));
    cipherStatusLabel_->setWordWrap(true);
    cipherDownloadBtn_ = new quesail::ui::PushButton(
        quesail::trText(QStringLiteral("下载 SQLCipher 驱动")), cipherBox_);
    cipherDownloadBtn_->setObjectName(QStringLiteral("sqliteDownloadSqlCipherBtn"));
    cipherDownloadBtn_->setProperty("primary", true);
    cipherCancelBtn_ = new quesail::ui::PushButton(
        quesail::trText(QStringLiteral("取消下载")), cipherBox_);
    cipherCancelBtn_->setObjectName(QStringLiteral("sqliteCancelSqlCipherBtn"));
    cipherStatusRow->addWidget(cipherStatusLabel_, 1, Qt::AlignVCenter);
    cipherStatusRow->addWidget(cipherDownloadBtn_, 0, Qt::AlignVCenter);
    cipherStatusRow->addWidget(cipherCancelBtn_, 0, Qt::AlignVCenter);
    cipherForm->addRow(QString(), cipherStatusRow);
    cipherDownloadProgress_ = new QProgressBar(cipherBox_);
    cipherDownloadProgress_->setObjectName(QStringLiteral("sqliteSqlCipherDownloadProgress"));
    cipherDownloadProgress_->setTextVisible(false);
    cipherDownloadProgress_->setFixedHeight(6);
    cipherDownloadProgress_->setRange(0, 100);
    cipherDownloadProgress_->hide();
    cipherForm->addRow(QString(), cipherDownloadProgress_);
    cipherDownloadBtn_->hide();
    cipherCancelBtn_->hide();
    root->addWidget(cipherBox_);
    cipherBox_->setVisible(false);

    auto *sshHint = new QLabel(
        quesail::trText(QStringLiteral("通过 SSH 访问远端 SQLite 时，优先使用 quesail-sqlite-worker；若未安装，将自动回退到远端 python3（标准库 sqlite3）。")),
        this);
    sshHint->setWordWrap(true);
    sshHint->setObjectName(QStringLiteral("connectionHint"));
    root->addWidget(sshHint);

    auto notify = [this] { if (onChanged) onChanged(); };
    connect(inMemory_, &QCheckBox::toggled, this, [this, notify] { notify(); });
    connect(immutable_, &QCheckBox::toggled, this, [notify] { notify(); });
    connect(foreignKeys_, &QCheckBox::toggled, this, [notify] { notify(); });
    connect(busyTimeoutMs_, QOverload<int>::of(&QSpinBox::valueChanged), this, [notify] { notify(); });
    connect(journalMode_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [notify] { notify(); });
    connect(attachedDbs_, &QPlainTextEdit::textChanged, this, [notify] { notify(); });
    connect(extensions_, &QPlainTextEdit::textChanged, this, [notify] { notify(); });
    connect(sqlCipherEnabled_, &QCheckBox::toggled, this, [this, notify] {
        updateCipherVisibility();
        notify();
    });
    connect(cipherCompat_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [notify] { notify(); });
    connect(cipherKdfIter_, QOverload<int>::of(&QSpinBox::valueChanged), this, [notify] { notify(); });
    connect(cipherPageSize_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [notify] { notify(); });
    connect(cipherLibraryPath_, &QLineEdit::textChanged, this, [this, notify] {
        refreshSqlCipherStatus();
        notify();
    });
    connect(cipherDownloadBtn_, &QPushButton::clicked, this, [this] {
        startSqlCipherDownload();
    });
    connect(cipherCancelBtn_, &QPushButton::clicked, this, [this] {
        if (cipherInstaller_)
            cipherInstaller_->cancel();
    });
    connect(cipherBrowse_, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(
            this, quesail::trText(QStringLiteral("选择 SQLCipher 动态库")),
            cipherLibraryPath_->text(), QStringLiteral("Dynamic Library (*.dylib *.so* *.dll);;*"));
        if (!path.isEmpty())
            cipherLibraryPath_->setText(path);
    });
}

void SqliteConnectionPanel::load(const quesail::SqliteConnectionOptions &opt) {
    inMemory_->setChecked(opt.inMemory);
    immutable_->setChecked(opt.immutable);
    foreignKeys_->setChecked(opt.foreignKeys);
    busyTimeoutMs_->setValue(opt.busyTimeoutMs > 0 ? opt.busyTimeoutMs : 5000);
    const int jmIdx = journalMode_->findData(opt.journalMode.trimmed().toUpper());
    journalMode_->setCurrentIndex(jmIdx >= 0 ? jmIdx : 0);

    QStringList attachLines;
    for (int i = 0; i < int(opt.attachedDatabases.size()); ++i)
        attachLines << (opt.attachedDatabases.at(i).first + QLatin1Char('=') + opt.attachedDatabases.at(i).second);
    attachedDbs_->setPlainText(attachLines.join(QLatin1Char('\n')));
    extensions_->setPlainText(opt.extensionPaths.join(QLatin1Char('\n')));

    sqlCipherEnabled_->setChecked(opt.sqlCipherEnabled);
    const int cIdx = cipherCompat_->findData(opt.sqlCipherCompatibility);
    cipherCompat_->setCurrentIndex(cIdx >= 0 ? cIdx : 0);
    cipherKdfIter_->setValue(opt.sqlCipherKdfIter);
    const int psIdx = cipherPageSize_->findData(opt.sqlCipherPageSize);
    cipherPageSize_->setCurrentIndex(psIdx >= 0 ? psIdx : 0);
    cipherLibraryPath_->setText(opt.sqlCipherLibraryPath);
    updateCipherVisibility();
}

void SqliteConnectionPanel::apply(quesail::SqliteConnectionOptions &opt) const {
    opt.inMemory = inMemory_->isChecked();
    opt.immutable = immutable_->isChecked();
    opt.foreignKeys = foreignKeys_->isChecked();
    opt.busyTimeoutMs = busyTimeoutMs_->value();
    opt.journalMode = journalMode_->currentData().toString();

    opt.attachedDatabases.clear();
    const QStringList attachLines = attachedDbs_->toPlainText().split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (int i = 0; i < int(attachLines.size()) && int(opt.attachedDatabases.size()) < 16; ++i) {
        const QString line = attachLines.at(i).trimmed();
        const int eq = line.indexOf(QLatin1Char('='));
        if (eq > 0) {
            const QString alias = line.left(eq).trimmed();
            const QString path = line.mid(eq + 1).trimmed();
            if (!alias.isEmpty() && !path.isEmpty())
                opt.attachedDatabases.push_back(qMakePair(alias, path));
        }
    }

    opt.extensionPaths.clear();
    const QStringList extLines = extensions_->toPlainText().split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (int i = 0; i < int(extLines.size()) && int(opt.extensionPaths.size()) < 16; ++i) {
        const QString p = extLines.at(i).trimmed();
        if (!p.isEmpty())
            opt.extensionPaths.push_back(p);
    }

    opt.sqlCipherEnabled = sqlCipherEnabled_->isChecked();
    opt.sqlCipherCompatibility = cipherCompat_->currentData().toInt();
    opt.sqlCipherKdfIter = cipherKdfIter_->value();
    opt.sqlCipherPageSize = cipherPageSize_->currentData().toInt();
    opt.sqlCipherLibraryPath = cipherLibraryPath_->text().trimmed();
}

bool SqliteConnectionPanel::sqlCipherEnabled() const {
    return sqlCipherEnabled_ && sqlCipherEnabled_->isChecked();
}

bool SqliteConnectionPanel::inMemory() const {
    return inMemory_ && inMemory_->isChecked();
}

void SqliteConnectionPanel::updateCipherVisibility() {
    if (cipherBox_)
        cipherBox_->setVisible(sqlCipherEnabled_->isChecked());
    if (sqlCipherEnabled_->isChecked())
        refreshSqlCipherStatus();
}

SqliteConnectionPanel::~SqliteConnectionPanel() {
    if (cipherInstaller_ && cipherInstaller_->isRunning())
        cipherInstaller_->cancel();
}

void SqliteConnectionPanel::refreshSqlCipherStatus() {
    if (!cipherStatusLabel_ || !cipherDownloadBtn_ || !cipherCancelBtn_ || !cipherDownloadProgress_)
        return;
    const bool downloading = cipherInstaller_ && cipherInstaller_->isRunning();
    const QString customPath = cipherLibraryPath_ ? cipherLibraryPath_->text().trimmed() : QString{};
    const QString detected = quesail::sqliteCipherProbeLibrary(customPath);
    const bool ready = !detected.isEmpty();
    const bool canAutoDownload = !quesail::driverDownload(quesail::DriverPackage::SqlCipher).asset.isEmpty();
    if (!downloading) {
        cipherStatusLabel_->setText(
            ready ? quesail::trText(QStringLiteral("已检测到 SQLCipher 动态库：%1")).arg(detected)
                  : quesail::trText(QStringLiteral("未检测到 SQLCipher 动态库，可点击右侧按钮下载或手动指定路径。")));
    }
    cipherDownloadBtn_->setVisible(!downloading && !ready && canAutoDownload);
    cipherCancelBtn_->setVisible(downloading);
    cipherDownloadProgress_->setVisible(downloading);
}

void SqliteConnectionPanel::startSqlCipherDownload() {
    if (cipherInstaller_ && cipherInstaller_->isRunning())
        return;
    if (!cipherInstaller_) {
        cipherInstaller_ = new quesail::ui::SqlCipherInstaller(this);
        connect(cipherInstaller_, &quesail::ui::SqlCipherInstaller::progressChanged, this,
                [this](int percent, const QString &statusText) {
                    if (cipherStatusLabel_)
                        cipherStatusLabel_->setText(statusText);
                    if (cipherDownloadProgress_) {
                        if (percent < 0) {
                            cipherDownloadProgress_->setRange(0, 0);
                        } else {
                            cipherDownloadProgress_->setRange(0, 100);
                            cipherDownloadProgress_->setValue(percent);
                        }
                    }
                });
        connect(cipherInstaller_, &quesail::ui::SqlCipherInstaller::finished, this,
                [this](bool ok, const QString &libPath, const QString &message) {
                    if (ok && !libPath.isEmpty() && cipherLibraryPath_)
                        cipherLibraryPath_->clear();
                    refreshSqlCipherStatus();
                    if (cipherStatusLabel_)
                        cipherStatusLabel_->setText(message);
                    if (onChanged)
                        onChanged();
                });
    }
    if (cipherDownloadProgress_) {
        cipherDownloadProgress_->setRange(0, 100);
        cipherDownloadProgress_->setValue(0);
        cipherDownloadProgress_->show();
    }
    if (cipherDownloadBtn_)
        cipherDownloadBtn_->hide();
    if (cipherCancelBtn_)
        cipherCancelBtn_->show();
    cipherInstaller_->start();
}
