// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "query_pane_git_bar.hpp"

#include "components.hpp"
#include "editor.hpp"
#include "editor_git_gutter.hpp"
#include "git_file_history_dialog.hpp"
#include "message_dialog.hpp"
#include "query_pane.hpp"
#include "quesail/git_workspace.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include "sql_diff_view.hpp"

#include <QCoreApplication>
#include <QDialog>
#include <QDir>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QMetaObject>
#include <QPointer>
#include <QRunnable>
#include <QThreadPool>
#include <QToolButton>
#include <QVBoxLayout>

namespace {

class QueryPaneGitController final : public QObject {
public:
    QueryPaneGitController(QueryPane *pane, QueryPaneGitCallbacks callbacks)
        : QObject(pane), pane_(pane), callbacks_(std::move(callbacks)) {
        buildBar();
        if (pane_->editor && pane_->editor->gitGutter()) {
            pane_->editor->gitGutter()->openDiffRequested = [this] { openHeadDiff(); };
        }
        connect(pane_, &QueryPane::documentChanged, this, &QueryPaneGitController::refresh);
        connect(pane_, &QueryPane::scriptLoaded, this, &QueryPaneGitController::refresh);
        refresh();
    }

    void refresh() {
        if (!pane_ || !pane_->editor)
            return;
        const QString filePath = pane_->script.path.trimmed();
        if (filePath.isEmpty()) {
            hideAndClear();
            return;
        }
        const quint64 gen = ++generation_;
        QPointer<QueryPaneGitController> self(this);
        QThreadPool::globalInstance()->start(QRunnable::create([self, gen, filePath] {
            const QString repoRoot = quesail::findGitRepoRoot(filePath);
            if (repoRoot.isEmpty()) {
                dispatch(self, [self, gen] {
                    if (self && gen == self->generation_)
                        self->hideAndClear();
                });
                return;
            }
            const QString rel = QDir::fromNativeSeparators(QDir(repoRoot).relativeFilePath(filePath));
            const auto summary = quesail::inspectGitWorkspace(repoRoot);
            bool existsInHead = false;
            const QString headText = quesail::readGitFileAtRevision(
                repoRoot, rel, QStringLiteral("HEAD"), 1048576, quesail::cancellation(), &existsInHead);
            quesail::GitFileStatus matched;
            bool dirty = false;
            for (const auto &f : summary.files) {
                if (QDir::fromNativeSeparators(f.path) == rel) {
                    matched = f;
                    dirty = true;
                    break;
                }
            }
            dispatch(self, [self, gen, repoRoot, rel, branch = summary.branch, headText, existsInHead, matched, dirty] {
                if (!self || gen != self->generation_ || !self->pane_ || !self->pane_->editor)
                    return;
                self->repoRoot_ = repoRoot;
                self->relativePath_ = rel;
                self->branch_ = branch;
                self->fileStatus_ = matched;
                self->isDirtyInGit_ = dirty;
                self->headText_ = headText;
                self->existsInHead_ = existsInHead;
                self->updateBarUi();
                if (auto *gutter = self->pane_->editor->gitGutter())
                    gutter->setBaselineText(repoRoot, rel, headText, existsInHead);
            });
        }));
    }

private:
    static void dispatch(QPointer<QueryPaneGitController> self, std::function<void()> fn) {
        if (auto *app = QCoreApplication::instance()) {
            QMetaObject::invokeMethod(app, [self, fn = std::move(fn)]() mutable {
                if (self)
                    fn();
            }, Qt::QueuedConnection);
        }
    }

    void hideAndClear() {
        repoRoot_.clear();
        relativePath_.clear();
        bar_->setVisible(false);
        if (pane_ && pane_->editor && pane_->editor->gitGutter()) {
            pane_->editor->gitGutter()->clearBaseline();
            pane_->editor->gitGutter()->clearBlame();
        }
        blameBtn_->setChecked(false);
    }

    void buildBar() {
        bar_ = new QWidget(pane_);
        bar_->setObjectName(QStringLiteral("queryPaneGitBar"));
        auto *layout = new QHBoxLayout(bar_);
        layout->setContentsMargins(8, 3, 8, 3);
        layout->setSpacing(6);

        branchBadge_ = quesail::ui::makeBadgeLabel(QString(), QStringLiteral("default"), bar_);
        branchBadge_->setProperty("i18nSkip", true);
        statusBadge_ = quesail::ui::makeBadgeLabel(QString(), QStringLiteral("default"), bar_);

        diffBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("对比 HEAD")), QStringLiteral("gitBarDiff"), bar_);
        historyBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("文件历史")), QStringLiteral("gitBarHistory"), bar_);
        blameBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("Blame")), QStringLiteral("gitBarBlame"), bar_);
        blameBtn_->setCheckable(true);
        stageBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("暂存")), QStringLiteral("gitBarStage"), bar_);
        commitBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("提交")), QStringLiteral("gitBarCommit"), bar_);
        discardBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("放弃更改")), QStringLiteral("gitBarDiscard"), bar_);
        workspaceBtn_ = new quesail::ui::Button(quesail::trText(QStringLiteral("Git 工作区")), QStringLiteral("gitBarWorkspace"), bar_);

        layout->addWidget(branchBadge_);
        layout->addWidget(statusBadge_);
        layout->addStretch(1);
        layout->addWidget(diffBtn_);
        layout->addWidget(historyBtn_);
        layout->addWidget(blameBtn_);
        layout->addWidget(stageBtn_);
        layout->addWidget(commitBtn_);
        layout->addWidget(discardBtn_);
        layout->addWidget(workspaceBtn_);

        if (auto *editorLayout = pane_->editor->parentWidget() ? pane_->editor->parentWidget()->layout() : nullptr) {
            if (auto *vbox = qobject_cast<QVBoxLayout *>(editorLayout)) {
                const int idx = vbox->indexOf(pane_->editor);
                vbox->insertWidget(qMax(0, idx), bar_);
            } else {
                editorLayout->addWidget(bar_);
            }
        }
        bar_->setVisible(false);

        connect(diffBtn_, &QToolButton::clicked, this, &QueryPaneGitController::openHeadDiff);
        connect(historyBtn_, &QToolButton::clicked, this, &QueryPaneGitController::openHistory);
        connect(blameBtn_, &QToolButton::toggled, this, &QueryPaneGitController::toggleBlame);
        connect(stageBtn_, &QToolButton::clicked, this, &QueryPaneGitController::stageCurrent);
        connect(commitBtn_, &QToolButton::clicked, this, &QueryPaneGitController::commitCurrent);
        connect(discardBtn_, &QToolButton::clicked, this, &QueryPaneGitController::discardCurrent);
        connect(workspaceBtn_, &QToolButton::clicked, this, [this] {
            if (callbacks_.openGitWorkspace && !repoRoot_.isEmpty())
                callbacks_.openGitWorkspace(repoRoot_);
        });
    }

    void updateBarUi() {
        bar_->setVisible(true);
        branchBadge_->setText(branch_.isEmpty() ? QStringLiteral("HEAD") : branch_);
        if (!isDirtyInGit_) {
            statusBadge_->setText(quesail::trText(QStringLiteral("已同步")));
        } else if (fileStatus_.statusCode == QLatin1String("??")) {
            statusBadge_->setText(quesail::trText(QStringLiteral("未跟踪")));
        } else if (fileStatus_.staged && fileStatus_.unstaged) {
            statusBadge_->setText(quesail::trText(QStringLiteral("已暂存 + 未暂存")));
        } else if (fileStatus_.staged) {
            statusBadge_->setText(quesail::trText(QStringLiteral("已暂存")));
        } else {
            statusBadge_->setText(quesail::trText(QStringLiteral("已修改")));
        }
        stageBtn_->setEnabled(isDirtyInGit_ && fileStatus_.unstaged);
        commitBtn_->setEnabled(isDirtyInGit_);
        discardBtn_->setEnabled(isDirtyInGit_ && fileStatus_.statusCode != QLatin1String("??"));
    }

    void openHeadDiff() {
        if (repoRoot_.isEmpty() || !pane_ || !pane_->editor)
            return;
        QDialog dlg(pane_);
        dlg.setWindowTitle(quesail::trText(QStringLiteral("对比 HEAD · %1")).arg(relativePath_));
        dlg.resize(980, 620);
        auto *layout = new QVBoxLayout(&dlg);
        auto *view = new SqlDiffView(&dlg);
        view->setDiffTexts(existsInHead_ ? QStringLiteral("HEAD") : quesail::trText(QStringLiteral("（新建文件）")),
                           headText_,
                           quesail::trText(QStringLiteral("当前编辑器")),
                           pane_->editor->toPlainText(),
                           pane_->editor->databaseKind(),
                           relativePath_);
        layout->addWidget(view, 1);
        dlg.exec();
    }

    void openHistory() {
        if (repoRoot_.isEmpty() || !pane_)
            return;
        GitFileHistoryDialog dlg(repoRoot_, relativePath_, pane_->editor->databaseKind(), pane_);
        dlg.openRevisionRequested = callbacks_.openRevisionInQuery;
        dlg.fileRestored = [this] {
            if (pane_ && !pane_->script.path.isEmpty())
                pane_->openScriptFile(pane_->script.path);
            refresh();
            if (callbacks_.repoStateChanged)
                callbacks_.repoStateChanged(repoRoot_);
        };
        dlg.exec();
    }

    void toggleBlame(bool checked) {
        if (!pane_ || !pane_->editor || !pane_->editor->gitGutter())
            return;
        if (!checked || repoRoot_.isEmpty() || !existsInHead_) {
            pane_->editor->gitGutter()->clearBlame();
            return;
        }
        const QString root = repoRoot_;
        const QString rel = relativePath_;
        const quint64 gen = generation_;
        QPointer<QueryPaneGitController> self(this);
        QThreadPool::globalInstance()->start(QRunnable::create([self, gen, root, rel] {
            auto lines = quesail::readGitFileBlame(root, rel);
            dispatch(self, [self, gen, lines = std::move(lines)]() mutable {
                if (!self || gen != self->generation_ || !self->blameBtn_->isChecked())
                    return;
                if (self->pane_ && self->pane_->editor && self->pane_->editor->gitGutter())
                    self->pane_->editor->gitGutter()->setBlameLines(std::move(lines));
            });
        }));
    }

    void stageCurrent() {
        if (repoRoot_.isEmpty())
            return;
        const auto res = quesail::stageGitFiles(repoRoot_, QStringList{relativePath_});
        if (!res.ok) {
            quesail::ui::MessageDialog::warning(pane_, quesail::trText(QStringLiteral("暂存失败")), res.error);
            return;
        }
        refresh();
        if (callbacks_.repoStateChanged)
            callbacks_.repoStateChanged(repoRoot_);
    }

    void commitCurrent() {
        if (repoRoot_.isEmpty())
            return;
        bool ok = false;
        const QString msg = QInputDialog::getText(
            pane_, quesail::trText(QStringLiteral("提交 SQL 文件")),
            quesail::trText(QStringLiteral("提交说明（将先暂存 %1）：")).arg(relativePath_),
            QLineEdit::Normal, QString(), &ok).trimmed();
        if (!ok || msg.isEmpty())
            return;
        const auto st = quesail::stageGitFiles(repoRoot_, QStringList{relativePath_});
        if (!st.ok) {
            quesail::ui::MessageDialog::warning(pane_, quesail::trText(QStringLiteral("暂存失败")), st.error);
            return;
        }
        const auto cm = quesail::commitGitChanges(repoRoot_, msg, false);
        if (!cm.ok) {
            quesail::ui::MessageDialog::warning(pane_, quesail::trText(QStringLiteral("提交失败")), cm.error);
            return;
        }
        refresh();
        if (callbacks_.repoStateChanged)
            callbacks_.repoStateChanged(repoRoot_);
    }

    void discardCurrent() {
        if (repoRoot_.isEmpty() || !pane_)
            return;
        const auto answer = quesail::ui::MessageDialog::question(
            pane_, quesail::trText(QStringLiteral("放弃更改")),
            quesail::trText(QStringLiteral("确定放弃 %1 的所有未提交修改并还原到 HEAD？")).arg(relativePath_),
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
        if (answer != QMessageBox::Yes)
            return;
        const auto res = quesail::discardGitFileChanges(repoRoot_, QStringList{relativePath_}, false);
        if (!res.ok) {
            quesail::ui::MessageDialog::warning(pane_, quesail::trText(QStringLiteral("放弃更改失败")), res.error);
            return;
        }
        pane_->openScriptFile(pane_->script.path);
        refresh();
        if (callbacks_.repoStateChanged)
            callbacks_.repoStateChanged(repoRoot_);
    }

    QueryPane *pane_ = nullptr;
    QueryPaneGitCallbacks callbacks_;
    QWidget *bar_ = nullptr;
    QLabel *branchBadge_ = nullptr;
    QLabel *statusBadge_ = nullptr;
    QToolButton *diffBtn_ = nullptr;
    QToolButton *historyBtn_ = nullptr;
    QToolButton *blameBtn_ = nullptr;
    QToolButton *stageBtn_ = nullptr;
    QToolButton *commitBtn_ = nullptr;
    QToolButton *discardBtn_ = nullptr;
    QToolButton *workspaceBtn_ = nullptr;

    QString repoRoot_;
    QString relativePath_;
    QString branch_;
    QString headText_;
    bool existsInHead_ = true;
    bool isDirtyInGit_ = false;
    quesail::GitFileStatus fileStatus_;
    quint64 generation_ = 0;
};

} // namespace

void attachQueryPaneGitBar(QueryPane *pane, const QueryPaneGitCallbacks &callbacks) {
    if (!pane)
        return;
    if (pane->findChild<QObject *>(QStringLiteral("queryPaneGitController"), Qt::FindDirectChildrenOnly))
        return;
    auto *ctrl = new QueryPaneGitController(pane, callbacks);
    ctrl->setObjectName(QStringLiteral("queryPaneGitController"));
}

void refreshQueryPaneGitBar(QueryPane *pane) {
    if (!pane)
        return;
    if (auto *ctrl = static_cast<QueryPaneGitController *>(
            pane->findChild<QObject *>(QStringLiteral("queryPaneGitController"), Qt::FindDirectChildrenOnly))) {
        ctrl->refresh();
    }
}
