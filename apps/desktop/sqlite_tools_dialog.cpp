// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "sqlite_tools_dialog.hpp"

#include "components.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sqlite_ops.hpp"

#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPointer>
#include <QTabWidget>
#include <QThread>
#include <QVBoxLayout>
#include <limits>
#include <stdexcept>

namespace {

QString formatBytes(qint64 bytes) {
    if (bytes >= 1024 * 1024)
        return QString::number(double(bytes) / (1024.0 * 1024.0), 'f', 2) + QStringLiteral(" MiB");
    if (bytes >= 1024)
        return QString::number(double(bytes) / 1024.0, 'f', 1) + QStringLiteral(" KiB");
    return QString::number(bytes) + QStringLiteral(" B");
}

} // namespace

SqliteToolsDialog::SqliteToolsDialog(quesail::ConnectionProfile profile, QWidget *parent)
    : QDialog(parent), profile_(std::move(profile)) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setWindowTitle(quesail::trText(QStringLiteral("SQLite 运维与诊断工具 · %1")).arg(profile_.name));
    resize(780, 560);
    buildUi();
    loadPragmas();
}

SqliteToolsDialog::~SqliteToolsDialog() {
    if (cancel_)
        cancel_->store(true);
}

void SqliteToolsDialog::buildUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(14, 14, 14, 12);
    root->setSpacing(10);

    tabs_ = new QTabWidget(this);
    root->addWidget(tabs_);

    // Tab 1: PRAGMA 配置
    auto *pragmaPage = new QWidget(tabs_);
    auto *pragmaForm = new QFormLayout(pragmaPage);
    pragmaForm->setContentsMargins(12, 12, 12, 12);
    pragmaForm->setSpacing(8);

    journalMode_ = new quesail::ui::Select(pragmaPage);
    journalMode_->addItems(QStringList{
        QStringLiteral("DELETE"), QStringLiteral("TRUNCATE"), QStringLiteral("PERSIST"),
        QStringLiteral("MEMORY"), QStringLiteral("WAL"), QStringLiteral("OFF")
    });
    syncMode_ = new quesail::ui::Select(pragmaPage);
    syncMode_->addItems(QStringList{
        QStringLiteral("OFF"), QStringLiteral("NORMAL"), QStringLiteral("FULL"), QStringLiteral("EXTRA")
    });
    tempStore_ = new quesail::ui::Select(pragmaPage);
    tempStore_->addItems(QStringList{
        QStringLiteral("DEFAULT"), QStringLiteral("FILE"), QStringLiteral("MEMORY")
    });
    autoVacuum_ = new quesail::ui::Select(pragmaPage);
    autoVacuum_->addItems(QStringList{
        QStringLiteral("NONE"), QStringLiteral("FULL"), QStringLiteral("INCREMENTAL")
    });
    foreignKeys_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("启用外键约束 (foreign_keys)")), pragmaPage);
    busyTimeout_ = new quesail::ui::NumberInput(pragmaPage);
    busyTimeout_->setRange(0, 600000);
    busyTimeout_->setValue(5000);
    cacheSize_ = new quesail::ui::NumberInput(pragmaPage);
    cacheSize_->setRange(-1048576, 1048576);
    cacheSize_->setValue(-2000);
    userVersion_ = new quesail::ui::NumberInput(pragmaPage);
    userVersion_->setRange(0, std::numeric_limits<int>::max());
    applicationId_ = new quesail::ui::NumberInput(pragmaPage);
    applicationId_->setRange(std::numeric_limits<int>::min(), std::numeric_limits<int>::max());

    pragmaForm->addRow(quesail::trText(QStringLiteral("日志模式 (journal_mode)")), journalMode_);
    pragmaForm->addRow(quesail::trText(QStringLiteral("同步策略 (synchronous)")), syncMode_);
    pragmaForm->addRow(quesail::trText(QStringLiteral("临时存储 (temp_store)")), tempStore_);
    pragmaForm->addRow(quesail::trText(QStringLiteral("自动回收 (auto_vacuum)")), autoVacuum_);
    pragmaForm->addRow(QString(), foreignKeys_);
    pragmaForm->addRow(quesail::trText(QStringLiteral("锁等待超时 (ms)")), busyTimeout_);
    pragmaForm->addRow(quesail::trText(QStringLiteral("页缓存 (cache_size)")), cacheSize_);
    pragmaForm->addRow(quesail::trText(QStringLiteral("用户版本 (user_version)")), userVersion_);
    pragmaForm->addRow(quesail::trText(QStringLiteral("应用标识 (application_id)")), applicationId_);

    auto *pragmaBtns = new QHBoxLayout();
    auto *readPragmaBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("刷新读取")), pragmaPage);
    auto *applyPragmaBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("应用配置")), pragmaPage);
    applyPragmaBtn->setDefault(true);
    pragmaBtns->addStretch();
    pragmaBtns->addWidget(readPragmaBtn);
    pragmaBtns->addWidget(applyPragmaBtn);
    pragmaForm->addRow(pragmaBtns);
    connect(readPragmaBtn, &QPushButton::clicked, this, [this] { loadPragmas(); });
    connect(applyPragmaBtn, &QPushButton::clicked, this, [this] {
        quesail::SqlitePragmaConfig desired;
        desired.journalMode = journalMode_->currentText();
        desired.synchronous = syncMode_->currentText();
        desired.tempStore = tempStore_->currentText();
        desired.autoVacuum = autoVacuum_->currentText();
        desired.foreignKeys = foreignKeys_->isChecked();
        desired.busyTimeoutMs = busyTimeout_->value();
        desired.cacheSize = cacheSize_->value();
        desired.userVersion = userVersion_->value();
        desired.applicationId = applicationId_->value();
        auto copy = profile_;
        runTask(quesail::trText(QStringLiteral("正在应用 SQLite PRAGMA")), [copy, desired](const quesail::Cancellation &c) {
            return quesail::applySqlitePragmaConfig(copy, desired, c);
        });
    });
    tabs_->addTab(pragmaPage, quesail::trText(QStringLiteral("PRAGMA 配置")));

    // Tab 2: 维护与诊断
    auto *maintPage = new QWidget(tabs_);
    auto *maintLayout = new QVBoxLayout(maintPage);
    maintLayout->setContentsMargins(12, 12, 12, 12);
    maintLayout->setSpacing(10);

    auto *opRow = new QHBoxLayout();
    auto addOpBtn = [&](const QString &label, quesail::SqliteMaintenanceOp op) {
        auto *btn = new quesail::ui::PushButton(label, maintPage);
        opRow->addWidget(btn);
        connect(btn, &QPushButton::clicked, this, [this, label, op] {
            auto copy = profile_;
            runTask(label, [copy, op](const quesail::Cancellation &c) {
                return quesail::runSqliteMaintenanceOp(copy, op, c);
            });
        });
    };
    addOpBtn(QStringLiteral("VACUUM"), quesail::SqliteMaintenanceOp::Vacuum);
    addOpBtn(QStringLiteral("REINDEX"), quesail::SqliteMaintenanceOp::Reindex);
    addOpBtn(QStringLiteral("ANALYZE"), quesail::SqliteMaintenanceOp::Analyze);
    addOpBtn(QStringLiteral("OPTIMIZE"), quesail::SqliteMaintenanceOp::Optimize);
    addOpBtn(quesail::trText(QStringLiteral("增量回收")), quesail::SqliteMaintenanceOp::IncrementalVacuum);
    maintLayout->addLayout(opRow);

    auto *checkRow = new QHBoxLayout();
    auto addCheckBtn = [&](const QString &label, quesail::SqliteMaintenanceOp op) {
        auto *btn = new quesail::ui::PushButton(label, maintPage);
        checkRow->addWidget(btn);
        connect(btn, &QPushButton::clicked, this, [this, label, op] {
            auto copy = profile_;
            runTask(label, [copy, op](const quesail::Cancellation &c) {
                return quesail::runSqliteMaintenanceOp(copy, op, c);
            });
        });
    };
    addCheckBtn(quesail::trText(QStringLiteral("完整性检查")), quesail::SqliteMaintenanceOp::IntegrityCheck);
    addCheckBtn(quesail::trText(QStringLiteral("快速检查")), quesail::SqliteMaintenanceOp::QuickCheck);
    addCheckBtn(quesail::trText(QStringLiteral("外键一致性检查")), quesail::SqliteMaintenanceOp::ForeignKeyCheck);
    addCheckBtn(quesail::trText(QStringLiteral("无效对象检查")), quesail::SqliteMaintenanceOp::InvalidObjectsCheck);
    walMode_ = new quesail::ui::Select(maintPage);
    walMode_->addItems(QStringList{
        QStringLiteral("PASSIVE"), QStringLiteral("FULL"), QStringLiteral("RESTART"), QStringLiteral("TRUNCATE")
    });
    auto *walBtn = new quesail::ui::PushButton(QStringLiteral("WAL Checkpoint"), maintPage);
    checkRow->addWidget(walMode_);
    checkRow->addWidget(walBtn);
    connect(walBtn, &QPushButton::clicked, this, [this] {
        const int idx = walMode_->currentIndex();
        const quesail::SqliteMaintenanceOp op =
            idx == 1 ? quesail::SqliteMaintenanceOp::WalCheckpointFull :
            idx == 2 ? quesail::SqliteMaintenanceOp::WalCheckpointRestart :
            idx == 3 ? quesail::SqliteMaintenanceOp::WalCheckpointTruncate :
                       quesail::SqliteMaintenanceOp::WalCheckpointPassive;
        auto copy = profile_;
        runTask(QStringLiteral("WAL Checkpoint"), [copy, op](const quesail::Cancellation &c) {
            return quesail::runSqliteMaintenanceOp(copy, op, c);
        });
    });
    maintLayout->addLayout(checkRow);

    auto *vacRow = new QHBoxLayout();
    vacuumIntoPath_ = new quesail::ui::TextInput(maintPage);
    vacuumIntoPath_->setPlaceholderText(quesail::trText(QStringLiteral("VACUUM INTO 目标压缩热备文件路径")));
    auto *vacBrowse = new quesail::ui::PushButton(quesail::trText(QStringLiteral("浏览")), maintPage);
    auto *vacRun = new quesail::ui::PushButton(quesail::trText(QStringLiteral("执行 VACUUM INTO")), maintPage);
    vacRow->addWidget(vacuumIntoPath_, 1);
    vacRow->addWidget(vacBrowse);
    vacRow->addWidget(vacRun);
    maintLayout->addLayout(vacRow);
    connect(vacBrowse, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getSaveFileName(
            this, quesail::trText(QStringLiteral("保存 VACUUM INTO 备份")),
            vacuumIntoPath_->text(), QStringLiteral("SQLite (*.db *.sqlite *.sqlite3)"));
        if (!path.isEmpty())
            vacuumIntoPath_->setText(path);
    });
    connect(vacRun, &QPushButton::clicked, this, [this] {
        const QString dest = vacuumIntoPath_->text().trimmed();
        auto copy = profile_;
        runTask(QStringLiteral("VACUUM INTO"), [copy, dest](const quesail::Cancellation &c) {
            return quesail::sqliteVacuumInto(copy, dest, c);
        });
    });

    auto *ftsRow = new QHBoxLayout();
    fts5Table_ = new quesail::ui::TextInput(maintPage);
    fts5Table_->setPlaceholderText(quesail::trText(QStringLiteral("FTS5 虚拟表名称")));
    auto *ftsRebuild = new quesail::ui::PushButton(quesail::trText(QStringLiteral("FTS5 重建")), maintPage);
    auto *ftsOpt = new quesail::ui::PushButton(quesail::trText(QStringLiteral("FTS5 优化")), maintPage);
    auto *ftsChk = new quesail::ui::PushButton(quesail::trText(QStringLiteral("FTS5 校验")), maintPage);
    ftsRow->addWidget(fts5Table_, 1);
    ftsRow->addWidget(ftsRebuild);
    ftsRow->addWidget(ftsOpt);
    ftsRow->addWidget(ftsChk);
    maintLayout->addLayout(ftsRow);
    auto wireFts = [this](quesail::ui::PushButton *btn, const QString &cmd) {
        connect(btn, &QPushButton::clicked, this, [this, cmd] {
            const QString tbl = fts5Table_->text().trimmed();
            auto copy = profile_;
            runTask(QStringLiteral("FTS5 ") + cmd, [copy, tbl, cmd](const quesail::Cancellation &c) {
                return quesail::runSqliteFts5Command(copy, QStringLiteral("main"), tbl, cmd, c);
            });
        });
    };
    wireFts(ftsRebuild, QStringLiteral("rebuild"));
    wireFts(ftsOpt, QStringLiteral("optimize"));
    wireFts(ftsChk, QStringLiteral("integrity-check"));

    if (profile_.sqlite.sqlCipherEnabled) {
        auto *rekeyRow = new QHBoxLayout();
        rekeyInput_ = new quesail::ui::TextInput(maintPage);
        rekeyInput_->setEchoMode(QLineEdit::Password);
        rekeyInput_->setPlaceholderText(quesail::trText(QStringLiteral("输入新的 SQLCipher 密钥（不写入配置文件）")));
        auto *rekeyBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("修改加密密钥")), maintPage);
        rekeyRow->addWidget(rekeyInput_, 1);
        rekeyRow->addWidget(rekeyBtn);
        maintLayout->addLayout(rekeyRow);
        connect(rekeyBtn, &QPushButton::clicked, this, [this] {
            const QString nextKey = rekeyInput_->text();
            rekeyInput_->clear();
            auto copy = profile_;
            runTask(quesail::trText(QStringLiteral("正在修改 SQLCipher 密钥")), [copy, nextKey](const quesail::Cancellation &c) {
                return quesail::sqliteRekeyDatabase(copy, nextKey, c);
            });
        });
    }
    maintLayout->addStretch();
    tabs_->addTab(maintPage, quesail::trText(QStringLiteral("维护与诊断")));

    // Tab 3: 空间与编译特性
    auto *statPage = new QWidget(tabs_);
    auto *statLayout = new QVBoxLayout(statPage);
    statLayout->setContentsMargins(12, 12, 12, 12);
    auto *statBtns = new QHBoxLayout();
    auto *dbstatBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("空间统计 (dbstat)")), statPage);
    auto *compileBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("编译选项 (compile_options)")), statPage);
    auto *seqBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("自增序列 (sqlite_sequence)")), statPage);
    statBtns->addWidget(dbstatBtn);
    statBtns->addWidget(compileBtn);
    statBtns->addWidget(seqBtn);
    statBtns->addStretch();
    statLayout->addLayout(statBtns);
    auto *explainRow = new QHBoxLayout();
    explainSql_ = new quesail::ui::TextInput(statPage);
    explainSql_->setPlaceholderText(quesail::trText(QStringLiteral("输入 SQL 查看 VDBE 字节码 (EXPLAIN)")));
    auto *explainBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("查看字节码")), statPage);
    explainRow->addWidget(explainSql_, 1);
    explainRow->addWidget(explainBtn);
    statLayout->addLayout(explainRow);
    statLayout->addStretch();
    connect(seqBtn, &QPushButton::clicked, this, [this] {
        auto copy = profile_;
        runTask(quesail::trText(QStringLiteral("正在读取 sqlite_sequence")), [copy](const quesail::Cancellation &c) {
            const auto seqs = quesail::readSqliteSequences(copy, QStringLiteral("main"), c);
            if (seqs.isEmpty())
                return quesail::trText(QStringLiteral("当前数据库无 sqlite_sequence 记录。"));
            QStringList lines;
            for (int i = 0; i < int(seqs.size()); ++i)
                lines << QStringLiteral("%1 | seq = %2").arg(seqs.at(i).tableName).arg(seqs.at(i).seq);
            return lines.join(QLatin1Char('\n'));
        });
    });
    connect(explainBtn, &QPushButton::clicked, this, [this] {
        const QString sql = explainSql_->text().trimmed();
        auto copy = profile_;
        runTask(QStringLiteral("EXPLAIN"), [copy, sql](const quesail::Cancellation &c) {
            return quesail::explainSqliteBytecode(copy, sql, c);
        });
    });
    connect(dbstatBtn, &QPushButton::clicked, this, [this] {
        auto copy = profile_;
        runTask(quesail::trText(QStringLiteral("正在读取空间统计")), [copy](const quesail::Cancellation &c) {
            const auto rep = quesail::readSqliteStorageStats(copy, c);
            QStringList lines;
            lines << quesail::trText(QStringLiteral("总体积：%1 · 空闲页体积：%2"))
                         .arg(formatBytes(rep.totalBytes), formatBytes(rep.freelistBytes));
            if (!rep.note.isEmpty())
                lines << rep.note;
            for (int i = 0; i < int(rep.entries.size()); ++i) {
                const auto &e = rep.entries.at(i);
                if (rep.usedDbstat) {
                    lines << QStringLiteral("%1 | pages=%2 | size=%3 | unused=%4")
                                 .arg(e.name).arg(e.pages).arg(formatBytes(e.bytes), formatBytes(e.unusedBytes));
                } else {
                    lines << e.name;
                }
            }
            return lines.join(QLatin1Char('\n'));
        });
    });
    connect(compileBtn, &QPushButton::clicked, this, [this] {
        auto copy = profile_;
        runTask(quesail::trText(QStringLiteral("正在读取 compile_options")), [copy](const quesail::Cancellation &c) {
            return quesail::readSqliteCompileOptions(copy, c).join(QLatin1Char('\n'));
        });
    });
    tabs_->addTab(statPage, quesail::trText(QStringLiteral("空间与编译特性")));

    // Tab 4: 附加库与扩展
    auto *attachPage = new QWidget(tabs_);
    auto *attachLayout = new QVBoxLayout(attachPage);
    attachLayout->setContentsMargins(12, 12, 12, 12);
    auto *listBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("查看附加库与扩展")), attachPage);
    attachLayout->addWidget(listBtn, 0, Qt::AlignLeft);
    attachLayout->addStretch();
    connect(listBtn, &QPushButton::clicked, this, [this] {
        auto copy = profile_;
        runTask(quesail::trText(QStringLiteral("正在读取附加数据库")), [copy](const quesail::Cancellation &c) {
            QStringList lines;
            const auto dbs = quesail::listSqliteAttachedDatabases(copy, c);
            lines << quesail::trText(QStringLiteral("[当前会话数据库]"));
            for (int i = 0; i < int(dbs.size()); ++i) {
                const auto &d = dbs.at(i);
                lines << QStringLiteral("%1. %2 -> %3").arg(d.seq).arg(d.alias, d.filePath);
            }
            lines << quesail::trText(QStringLiteral("\n[已配置动态扩展]"));
            if (copy.sqlite.extensionPaths.isEmpty())
                lines << quesail::trText(QStringLiteral("（无）"));
            else
                lines << copy.sqlite.extensionPaths;
            if (copy.sqlite.sqlCipherEnabled) {
                const QString lib = quesail::sqliteCipherProbeLibrary(copy.sqlite.sqlCipherLibraryPath);
                lines << quesail::trText(QStringLiteral("\n[SQLCipher 动态库] %1"))
                             .arg(lib.isEmpty() ? quesail::trText(QStringLiteral("未检测到")) : lib);
            }
            return lines.join(QLatin1Char('\n'));
        });
    });
    tabs_->addTab(attachPage, quesail::trText(QStringLiteral("附加库与扩展")));

    output_ = new QPlainTextEdit(this);
    output_->setReadOnly(true);
    output_->setProperty("i18nSkip", true);
    output_->setMinimumHeight(210);
    root->addWidget(output_, 1);

    auto *footer = new QHBoxLayout();
    statusLabel_ = new QLabel(quesail::trText(QStringLiteral("就绪")), this);
    cancelBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("停止")), this);
    cancelBtn_->setEnabled(false);
    closeBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("关闭")), this);
    footer->addWidget(statusLabel_, 1);
    footer->addWidget(cancelBtn_);
    footer->addWidget(closeBtn_);
    root->addLayout(footer);

    connect(cancelBtn_, &QPushButton::clicked, this, [this] {
        if (cancel_) cancel_->store(true);
    });
    connect(closeBtn_, &QPushButton::clicked, this, &QDialog::close);
}

void SqliteToolsDialog::setBusy(bool busy, const QString &statusText) {
    running_.store(busy);
    tabs_->setEnabled(!busy);
    cancelBtn_->setEnabled(busy);
    if (!statusText.isEmpty())
        statusLabel_->setText(statusText);
}

void SqliteToolsDialog::appendLog(const QString &text) {
    output_->appendPlainText(text);
}

void SqliteToolsDialog::loadPragmas() {
    if (running_.load())
        return;
    cancel_ = quesail::cancellation();
    const auto token = cancel_;
    setBusy(true, quesail::trText(QStringLiteral("正在读取 SQLite PRAGMA")));
    output_->clear();
    QPointer<SqliteToolsDialog> self(this);
    auto copy = profile_;
    auto *thread = QThread::create([self, copy, token] {
        quesail::SqlitePragmaConfig cfg;
        QString err;
        try {
            cfg = quesail::readSqlitePragmaConfig(copy, token);
        } catch (const std::exception &e) {
            err = QString::fromUtf8(e.what());
        } catch (...) {
            err = quesail::trText(QStringLiteral("后台任务遇到未知错误"));
        }
        QMetaObject::invokeMethod(self, [self, cfg, err] {
            if (!self) return;
            if (!err.isEmpty()) {
                self->setBusy(false, quesail::trText(QStringLiteral("失败")));
                self->appendLog(err);
                return;
            }
            const auto setCombo = [](quesail::ui::Select *box, const QString &val) {
                const int idx = box->findText(val, Qt::MatchFixedString);
                if (idx >= 0) box->setCurrentIndex(idx);
            };
            setCombo(self->journalMode_, cfg.journalMode);
            setCombo(self->syncMode_, cfg.synchronous);
            setCombo(self->tempStore_, cfg.tempStore);
            setCombo(self->autoVacuum_, cfg.autoVacuum);
            self->foreignKeys_->setChecked(cfg.foreignKeys);
            self->busyTimeout_->setValue(cfg.busyTimeoutMs);
            self->cacheSize_->setValue(cfg.cacheSize);
            self->userVersion_->setValue(cfg.userVersion);
            self->applicationId_->setValue(cfg.applicationId);
            self->setBusy(false, quesail::trText(QStringLiteral("就绪")));
            self->appendLog(
                quesail::trText(QStringLiteral("SQLite %1 · 编码 %2 · 页大小 %3 · 总页数 %4 · 空闲页 %5"))
                    .arg(cfg.sqliteVersion, cfg.encoding)
                    .arg(cfg.pageSize)
                    .arg(cfg.pageCount)
                    .arg(cfg.freelistCount));
        }, Qt::QueuedConnection);
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void SqliteToolsDialog::runTask(const QString &label, std::function<QString(const quesail::Cancellation &)> work) {
    if (running_.load())
        return;
    cancel_ = quesail::cancellation();
    const auto token = cancel_;
    setBusy(true, label);
    output_->clear();
    QPointer<SqliteToolsDialog> self(this);
    auto *thread = QThread::create([self, token, work = std::move(work)] {
        QString text;
        bool ok = true;
        try {
            text = work(token);
        } catch (const std::exception &e) {
            ok = false;
            text = QString::fromUtf8(e.what());
        } catch (...) {
            ok = false;
            text = quesail::trText(QStringLiteral("后台任务遇到未知错误"));
        }
        QMetaObject::invokeMethod(self, [self, ok, text] {
            if (!self) return;
            self->setBusy(false, ok ? quesail::trText(QStringLiteral("完成")) : quesail::trText(QStringLiteral("失败")));
            self->appendLog(text);
        }, Qt::QueuedConnection);
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}
