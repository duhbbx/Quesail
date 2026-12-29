// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "git_file_history_dialog.hpp"

#include "components.hpp"
#include "message_dialog.hpp"
#include "quesail/i18n.hpp"
#include "sql_diff_view.hpp"

#include <QAbstractTableModel>
#include <QCoreApplication>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QMetaObject>
#include <QPointer>
#include <QPushButton>
#include <QSplitter>
#include <QTableView>
#include <QThreadPool>
#include <QRunnable>
#include <QVBoxLayout>
#include <algorithm>

class GitFileHistoryDialog::HistoryModel final : public QAbstractTableModel {
public:
    explicit HistoryModel(QObject *parent = nullptr) : QAbstractTableModel(parent) {}

    void setEntries(QVector<quesail::GitCommitEntry> entries) {
        beginResetModel();
        entries_ = std::move(entries);
        endResetModel();
    }

    const quesail::GitCommitEntry *at(int row) const {
        if (row < 0 || row >= int(entries_.size()))
            return nullptr;
        return &entries_.at(row);
    }

    int rowCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : int(entries_.size());
    }

    int columnCount(const QModelIndex &parent = QModelIndex()) const override {
        return parent.isValid() ? 0 : 4;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0: return quesail::trText(QStringLiteral("提交"));
        case 1: return quesail::trText(QStringLiteral("作者"));
        case 2: return quesail::trText(QStringLiteral("时间"));
        case 3: return quesail::trText(QStringLiteral("提交说明"));
        default: return {};
        }
    }

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override {
        if (!index.isValid() || index.row() < 0 || index.row() >= int(entries_.size()))
            return {};
        const auto &e = entries_.at(index.row());
        if (role == Qt::DisplayRole) {
            switch (index.column()) {
            case 0: return e.shortHash;
            case 1: return e.author;
            case 2: return e.dateIso;
            case 3: return e.subject;
            default: return {};
            }
        }
        if (role == Qt::FontRole && index.column() == 0)
            return QFontDatabase::systemFont(QFontDatabase::FixedFont);
        return {};
    }

private:
    QVector<quesail::GitCommitEntry> entries_;
};

GitFileHistoryDialog::GitFileHistoryDialog(const QString &repoRoot,
                                           const QString &relativePath,
                                           quesail::DatabaseKind dialect,
                                           QWidget *parent)
    : QDialog(parent), repoRoot_(repoRoot), relativePath_(relativePath), dialect_(dialect) {
    setObjectName(QStringLiteral("gitFileHistoryDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("文件历史 · %1")).arg(relativePath));
    resize(1020, 680);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 10, 10, 10);
    root->setSpacing(8);

    auto *hint = new QLabel(quesail::trText(QStringLiteral("单击提交对比其父版本；按住 Ctrl / Command 选择两条提交可对比任意两版本。")), this);
    hint->setObjectName(QStringLiteral("muted"));
    root->addWidget(hint);

    auto *splitter = new QSplitter(Qt::Vertical, this);
    model_ = new HistoryModel(this);
    table_ = new QTableView(splitter);
    table_->setModel(model_);
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    table_->setAlternatingRowColors(true);
    table_->verticalHeader()->hide();
    table_->verticalHeader()->setDefaultSectionSize(24);
    table_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    table_->setColumnWidth(0, 88);
    table_->setColumnWidth(1, 130);
    table_->setColumnWidth(2, 175);

    diffView_ = new SqlDiffView(splitter);
    splitter->addWidget(table_);
    splitter->addWidget(diffView_);
    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 2);
    root->addWidget(splitter, 1);

    auto *footer = new QHBoxLayout;
    statusLabel_ = new QLabel(quesail::trText(QStringLiteral("正在读取文件提交历史")), this);
    statusLabel_->setObjectName(QStringLiteral("muted"));
    openBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("在新查询页打开此版本")), this);
    restoreBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("恢复文件到此版本")), this);
    auto *closeBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("关闭")), this);
    openBtn_->setEnabled(false);
    restoreBtn_->setEnabled(false);

    footer->addWidget(statusLabel_, 1);
    footer->addWidget(openBtn_);
    footer->addWidget(restoreBtn_);
    footer->addWidget(closeBtn);
    root->addLayout(footer);

    connect(table_->selectionModel(), &QItemSelectionModel::selectionChanged,
            this, [this] { loadDiffForSelection(); });
    connect(openBtn_, &QPushButton::clicked, this, &GitFileHistoryDialog::openSelectedRevision);
    connect(restoreBtn_, &QPushButton::clicked, this, &GitFileHistoryDialog::restoreSelectedRevision);
    connect(closeBtn, &QPushButton::clicked, this, &QDialog::accept);

    loadHistory();
}

GitFileHistoryDialog::~GitFileHistoryDialog() {
    if (cancel_)
        cancel_->store(true);
}

void GitFileHistoryDialog::loadHistory() {
    if (cancel_)
        cancel_->store(true);
    const auto cancel = quesail::cancellation();
    cancel_ = cancel;
    const quint64 gen = ++generation_;
    const QString root = repoRoot_;
    const QString rel = relativePath_;
    QPointer<GitFileHistoryDialog> self(this);
    QThreadPool::globalInstance()->start(QRunnable::create([self, gen, root, rel, cancel] {
        const auto entries = quesail::listGitFileHistory(root, rel, 100, cancel);
        if (auto *app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(app, [self, gen, entries] {
                if (!self || gen != self->generation_)
                    return;
                self->model_->setEntries(entries);
                self->statusLabel_->setText(
                    entries.isEmpty()
                        ? quesail::trText(QStringLiteral("暂无提交历史"))
                        : quesail::trText(QStringLiteral("共 %1 条历史提交（含重命名追踪）")).arg(int(entries.size())));
                if (!entries.isEmpty())
                    self->table_->selectRow(0);
            }, Qt::QueuedConnection);
        }
    }));
}

void GitFileHistoryDialog::loadDiffForSelection() {
    QModelIndexList rows = table_->selectionModel()->selectedRows();
    std::sort(rows.begin(), rows.end(), [](const QModelIndex &a, const QModelIndex &b) {
        return a.row() < b.row();
    });
    const bool hasOne = int(rows.size()) == 1;
    openBtn_->setEnabled(hasOne);
    restoreBtn_->setEnabled(hasOne);

    if (rows.isEmpty()) {
        diffView_->clearView(quesail::trText(QStringLiteral("请选择提交以查看差异")));
        return;
    }

    QString leftRev;
    QString rightRev;
    QString leftLabel;
    QString rightLabel;
    if (int(rows.size()) >= 2) {
        const auto *newer = model_->at(rows.first().row());
        const auto *older = model_->at(rows.last().row());
        if (!newer || !older)
            return;
        leftRev = older->hash;
        rightRev = newer->hash;
        leftLabel = older->shortHash;
        rightLabel = newer->shortHash;
    } else {
        const auto *cur = model_->at(rows.first().row());
        if (!cur)
            return;
        leftRev = cur->hash + QStringLiteral("~1");
        rightRev = cur->hash;
        leftLabel = cur->shortHash + QStringLiteral("~1");
        rightLabel = cur->shortHash;
    }

    const quint64 gen = ++generation_;
    const QString root = repoRoot_;
    const QString rel = relativePath_;
    const auto dialect = dialect_;
    QPointer<GitFileHistoryDialog> self(this);
    QThreadPool::globalInstance()->start(QRunnable::create([self, gen, root, rel, leftRev, rightRev, leftLabel, rightLabel, dialect] {
        bool leftOk = false;
        const QString leftText = quesail::readGitFileAtRevision(root, rel, leftRev, 1048576, quesail::cancellation(), &leftOk);
        const QString rightText = quesail::readGitFileAtRevision(root, rel, rightRev, 1048576);
        if (auto *app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(app, [self, gen, leftOk, leftText, rightText, leftLabel, rightLabel, dialect, rel] {
                if (!self || gen != self->generation_)
                    return;
                self->diffView_->setDiffTexts(leftOk ? leftLabel : quesail::trText(QStringLiteral("（无父版本）")),
                                              leftText, rightLabel, rightText, dialect, rel);
            }, Qt::QueuedConnection);
        }
    }));
}

void GitFileHistoryDialog::openSelectedRevision() {
    const QModelIndexList rows = table_->selectionModel()->selectedRows();
    if (int(rows.size()) != 1)
        return;
    const auto *entry = model_->at(rows.first().row());
    if (!entry)
        return;
    const QString content = quesail::readGitFileAtRevision(repoRoot_, relativePath_, entry->hash, 2 * 1024 * 1024);
    if (openRevisionRequested) {
        openRevisionRequested(content, QStringLiteral("%1 @ %2").arg(relativePath_, entry->shortHash));
    }
}

void GitFileHistoryDialog::restoreSelectedRevision() {
    const QModelIndexList rows = table_->selectionModel()->selectedRows();
    if (int(rows.size()) != 1)
        return;
    const auto *entry = model_->at(rows.first().row());
    if (!entry)
        return;
    const auto answer = quesail::ui::MessageDialog::question(
        this,
        quesail::trText(QStringLiteral("恢复历史版本")),
        quesail::trText(QStringLiteral("确定将 %1 恢复到提交 %2（%3）？当前工作区修改会被覆盖。"))
            .arg(relativePath_, entry->shortHash, entry->subject),
        QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
    if (answer != QMessageBox::Yes)
        return;
    const auto res = quesail::restoreGitFileFromRevision(repoRoot_, relativePath_, entry->hash);
    if (!res.ok) {
        quesail::ui::MessageDialog::warning(this, quesail::trText(QStringLiteral("恢复失败")), res.error);
        return;
    }
    if (fileRestored)
        fileRestored();
    statusLabel_->setText(quesail::trText(QStringLiteral("已恢复到版本 %1")).arg(entry->shortHash));
}
