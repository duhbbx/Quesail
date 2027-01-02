// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "project_manager_dialog.hpp"

#include "git_repo_registry.hpp"
#include "navigation_project_bar.hpp"
#include "quesail/i18n.hpp"
#include "quesail/project_scope.hpp"

#include <QButtonGroup>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QRadioButton>
#include <QVBoxLayout>

namespace {

class DeleteProjectDialog final : public quesail::ui::Dialog {
public:
    DeleteProjectDialog(const quesail::ConnectionProject &project,
                        int connectionCount,
                        const QVector<quesail::ConnectionProject> &otherProjects,
                        QWidget *parent = nullptr)
        : quesail::ui::Dialog(parent) {
        setObjectName(QStringLiteral("deleteProjectDialog"));
        setWindowTitle(quesail::trText(QStringLiteral("删除项目")));
        setMinimumWidth(420);

        auto *root = new QVBoxLayout(this);
        root->setContentsMargins(16, 14, 16, 14);
        root->setSpacing(10);

        auto *desc = new QLabel(
            connectionCount > 0
                ? quesail::trText(QStringLiteral("项目“%1”中包含 %2 个私有连接，请选择这些连接的处理方式："))
                      .arg(project.name).arg(connectionCount)
                : quesail::trText(QStringLiteral("确定删除空项目“%1”？")).arg(project.name),
            this);
        desc->setWordWrap(true);
        root->addWidget(desc);

        if (connectionCount > 0) {
            group_ = new QButtonGroup(this);
            toGlobalRadio_ = new QRadioButton(quesail::trText(QStringLiteral("将项目内连接转为全局连接（推荐）")), this);
            toGlobalRadio_->setChecked(true);
            group_->addButton(toGlobalRadio_, int(quesail::DeleteProjectMode::MoveToGlobal));
            root->addWidget(toGlobalRadio_);

            if (!otherProjects.isEmpty()) {
                toOtherRadio_ = new QRadioButton(quesail::trText(QStringLiteral("将项目内连接迁移到其他项目")), this);
                group_->addButton(toOtherRadio_, int(quesail::DeleteProjectMode::MoveToAnotherProject));
                root->addWidget(toOtherRadio_);

                targetSelect_ = new quesail::ui::Select(this);
                for (int i = 0; i < int(otherProjects.size()); ++i)
                    targetSelect_->addItem(otherProjects.at(i).name, otherProjects.at(i).id);
                targetSelect_->setEnabled(false);
                auto *targetRow = new QHBoxLayout;
                targetRow->setContentsMargins(24, 0, 0, 0);
                targetRow->addWidget(targetSelect_, 1);
                root->addLayout(targetRow);
                connect(toOtherRadio_, &QRadioButton::toggled, targetSelect_, &QWidget::setEnabled);
            }

            deleteConnsRadio_ = new QRadioButton(
                quesail::trText(QStringLiteral("连同项目内 %1 个连接与已保存密码一起删除")).arg(connectionCount), this);
            group_->addButton(deleteConnsRadio_, int(quesail::DeleteProjectMode::DeleteConnections));
            root->addWidget(deleteConnsRadio_);
        }

        auto *footer = new QHBoxLayout;
        footer->addStretch(1);
        auto *cancelBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("取消")), this);
        auto *okBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("确定删除")), this);
        okBtn->setProperty("primary", true);
        footer->addWidget(cancelBtn);
        footer->addWidget(okBtn);
        root->addLayout(footer);

        connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
        connect(okBtn, &QPushButton::clicked, this, &QDialog::accept);
        quesail::ui::applyTheme(this, quesail::activeThemeSpec());
    }

    quesail::DeleteProjectMode selectedMode() const {
        if (!group_)
            return quesail::DeleteProjectMode::MoveToGlobal;
        return static_cast<quesail::DeleteProjectMode>(group_->checkedId());
    }

    QString targetProjectId() const {
        return targetSelect_ ? targetSelect_->currentData().toString() : QString{};
    }

private:
    QButtonGroup *group_ = nullptr;
    QRadioButton *toGlobalRadio_ = nullptr;
    QRadioButton *toOtherRadio_ = nullptr;
    QRadioButton *deleteConnsRadio_ = nullptr;
    quesail::ui::Select *targetSelect_ = nullptr;
};

} // namespace

ProjectManagerDialog::ProjectManagerDialog(const quesail::WorkspaceProfiles &workspace,
                                           const QString &dataDirectory,
                                           QWidget *parent)
    : quesail::ui::Dialog(parent), workspace_(workspace), dataDirectory_(dataDirectory) {
    setObjectName(QStringLiteral("projectManagerDialog"));
    setWindowTitle(quesail::trText(QStringLiteral("管理连接项目")));
    setMinimumSize(640, 420);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(14, 12, 14, 12);
    root->setSpacing(10);

    auto *body = new QHBoxLayout;
    body->setSpacing(12);

    auto *leftCol = new QVBoxLayout;
    leftCol->setSpacing(6);
    list_ = new QListWidget(this);
    list_->setObjectName(QStringLiteral("projectManagerList"));
    list_->setMinimumWidth(210);
    leftCol->addWidget(list_, 1);

    auto *listBtns = new QHBoxLayout;
    listBtns->setSpacing(6);
    auto *addBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("新建项目")), this);
    addBtn->setObjectName(QStringLiteral("projectManagerAddBtn"));
    deleteBtn_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("删除项目")), this);
    deleteBtn_->setObjectName(QStringLiteral("projectManagerDeleteBtn"));
    listBtns->addWidget(addBtn);
    listBtns->addWidget(deleteBtn_);
    leftCol->addLayout(listBtns);
    body->addLayout(leftCol, 0);

    editorWidget_ = new QWidget(this);
    auto *form = new QFormLayout(editorWidget_);
    form->setContentsMargins(4, 2, 4, 2);
    form->setSpacing(10);

    nameInput_ = new quesail::ui::TextInput(editorWidget_);
    nameInput_->setObjectName(QStringLiteral("projectNameInput"));
    nameInput_->setPlaceholderText(quesail::trText(QStringLiteral("例如：电商核心 / 项目 A")));
    form->addRow(quesail::trText(QStringLiteral("项目名称")), nameInput_);

    descInput_ = new quesail::ui::TextInput(editorWidget_);
    descInput_->setObjectName(QStringLiteral("projectDescInput"));
    descInput_->setPlaceholderText(quesail::trText(QStringLiteral("可选备注")));
    form->addRow(quesail::trText(QStringLiteral("描述")), descInput_);

    colorSelect_ = new quesail::ui::Select(editorWidget_);
    colorSelect_->setObjectName(QStringLiteral("projectColorSelect"));
    const QStringList colorKeys = quesail::availableProjectBadgeColorKeys();
    for (int i = 0; i < int(colorKeys.size()); ++i) {
        const QString &key = colorKeys.at(i);
        colorSelect_->addItem(projectBadgeDotIcon(key, 10), projectBadgeColorDisplayName(key), key);
    }
    form->addRow(quesail::trText(QStringLiteral("标识颜色")), colorSelect_);

    showGlobalCheck_ = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("在项目中同时显示全局连接")), editorWidget_);
    showGlobalCheck_->setObjectName(QStringLiteral("projectShowGlobalCheck"));
    form->addRow(QString{}, showGlobalCheck_);

    defaultReadOnlyCheck_ = new quesail::ui::CheckBox(
        quesail::trText(QStringLiteral("默认只读模式（阻止写操作与数据修改）")), editorWidget_);
    defaultReadOnlyCheck_->setObjectName(QStringLiteral("projectDefaultReadOnlyCheck"));
    form->addRow(QString{}, defaultReadOnlyCheck_);

    lockScopeTransferCheck_ = new quesail::ui::CheckBox(
        quesail::trText(QStringLiteral("锁定连接作用域（禁止移出或拖出此项目，仍允许复制）")), editorWidget_);
    lockScopeTransferCheck_->setObjectName(QStringLiteral("projectLockScopeTransferCheck"));
    form->addRow(QString{}, lockScopeTransferCheck_);

    highlightWindowAccentCheck_ = new quesail::ui::CheckBox(
        quesail::trText(QStringLiteral("启用项目护栏高亮（突出显示项目栏与标题）")), editorWidget_);
    highlightWindowAccentCheck_->setObjectName(QStringLiteral("projectHighlightWindowAccentCheck"));
    form->addRow(QString{}, highlightWindowAccentCheck_);

    repoSelect_ = new quesail::ui::Select(editorWidget_);
    repoSelect_->setObjectName(QStringLiteral("projectRepoSelect"));
    repoSelect_->setEditable(true);
    repoSelect_->addItem(quesail::trText(QStringLiteral("不关联目录")), QString{});
    const auto repos = loadMountedGitRepos(dataDirectory_);
    for (int i = 0; i < int(repos.size()); ++i) {
        const auto &repo = repos.at(i);
        repoSelect_->addItem(repo.label.isEmpty() ? repo.path : repo.label, repo.path);
    }
    auto *repoRow = new QHBoxLayout;
    repoRow->setSpacing(6);
    repoRow->addWidget(repoSelect_, 1);
    auto *browseBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("浏览目录")), editorWidget_);
    browseBtn->setObjectName(QStringLiteral("projectRepoBrowseBtn"));
    repoRow->addWidget(browseBtn);
    form->addRow(quesail::trText(QStringLiteral("关联仓库")), repoRow);

    body->addWidget(editorWidget_, 1);
    root->addLayout(body, 1);

    auto *footer = new QHBoxLayout;
    footer->addStretch(1);
    auto *cancelBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("取消")), this);
    auto *saveBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("保存")), this);
    saveBtn->setProperty("primary", true);
    saveBtn->setObjectName(QStringLiteral("projectManagerSaveBtn"));
    footer->addWidget(cancelBtn);
    footer->addWidget(saveBtn);
    root->addLayout(footer);

    connect(list_, &QListWidget::currentRowChanged, this, [this](int) {
        if (loadingEditor_)
            return;
        commitEditorToCurrentProject();
        loadSelectedIntoEditor();
    });
    connect(addBtn, &QPushButton::clicked, this, &ProjectManagerDialog::handleCreateProject);
    connect(deleteBtn_, &QPushButton::clicked, this, &ProjectManagerDialog::handleDeleteProject);
    connect(browseBtn, &QPushButton::clicked, this, &ProjectManagerDialog::handleBrowseRepo);
    connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
    connect(saveBtn, &QPushButton::clicked, this, [this] {
        commitEditorToCurrentProject();
        accept();
    });
    connect(nameInput_, &QLineEdit::textEdited, this, [this](const QString &text) {
        if (loadingEditor_ || currentProjectId_.isEmpty())
            return;
        if (auto *item = list_->currentItem()) {
            const int cnt = quesail::countConnectionsInProject(workspace_.connections, currentProjectId_);
            item->setText(quesail::trText(QStringLiteral("%1（%2）"))
                              .arg(text.trimmed().isEmpty() ? quesail::trText(QStringLiteral("未命名项目")) : text.trimmed())
                              .arg(cnt));
        }
    });
    connect(colorSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        if (loadingEditor_ || currentProjectId_.isEmpty())
            return;
        if (auto *item = list_->currentItem())
            item->setIcon(projectBadgeDotIcon(colorSelect_->currentData().toString(), 10));
    });

    reloadList(workspace_.activeProjectId);
    quesail::ui::applyTheme(this, quesail::activeThemeSpec());
}

void ProjectManagerDialog::reloadList(const QString &selectProjectId) {
    loadingEditor_ = true;
    list_->clear();
    int selectRow = -1;
    for (int i = 0; i < int(workspace_.projects.size()); ++i) {
        const auto &proj = workspace_.projects.at(i);
        const int cnt = quesail::countConnectionsInProject(workspace_.connections, proj.id);
        auto *item = new QListWidgetItem(
            projectBadgeDotIcon(proj.badgeColorKey, 10),
            quesail::trText(QStringLiteral("%1（%2）")).arg(proj.name).arg(cnt),
            list_);
        item->setData(Qt::UserRole, proj.id);
        if (proj.id == selectProjectId)
            selectRow = i;
    }
    if (selectRow < 0 && list_->count() > 0)
        selectRow = 0;
    if (selectRow >= 0)
        list_->setCurrentRow(selectRow);
    loadingEditor_ = false;
    loadSelectedIntoEditor();
}

void ProjectManagerDialog::loadSelectedIntoEditor() {
    loadingEditor_ = true;
    auto *item = list_->currentItem();
    currentProjectId_ = item ? item->data(Qt::UserRole).toString() : QString{};
    const auto *proj = quesail::findConnectionProject(workspace_.projects, currentProjectId_);
    editorWidget_->setEnabled(proj != nullptr);
    deleteBtn_->setEnabled(proj != nullptr);
    if (proj) {
        nameInput_->setText(proj->name);
        descInput_->setText(proj->description);
        colorSelect_->setCurrentIndex(qMax(0, colorSelect_->findData(proj->badgeColorKey)));
        showGlobalCheck_->setChecked(proj->showGlobalConnections);
        defaultReadOnlyCheck_->setChecked(proj->defaultReadOnly);
        lockScopeTransferCheck_->setChecked(proj->lockScopeTransfer);
        highlightWindowAccentCheck_->setChecked(proj->highlightWindowAccent);
        const int repoIdx = repoSelect_->findData(proj->linkedRepoPath);
        if (repoIdx >= 0)
            repoSelect_->setCurrentIndex(repoIdx);
        else
            repoSelect_->setCurrentText(proj->linkedRepoPath);
    } else {
        nameInput_->clear();
        descInput_->clear();
        colorSelect_->setCurrentIndex(0);
        showGlobalCheck_->setChecked(true);
        defaultReadOnlyCheck_->setChecked(false);
        lockScopeTransferCheck_->setChecked(false);
        highlightWindowAccentCheck_->setChecked(false);
        repoSelect_->setCurrentIndex(0);
    }
    loadingEditor_ = false;
}

void ProjectManagerDialog::commitEditorToCurrentProject() {
    if (currentProjectId_.isEmpty())
        return;
    auto *proj = quesail::findConnectionProjectMutable(workspace_.projects, currentProjectId_);
    if (!proj)
        return;
    const QString name = nameInput_->text().trimmed();
    if (!name.isEmpty())
        proj->name = name;
    proj->description = descInput_->text().trimmed();
    proj->badgeColorKey = colorSelect_->currentData().toString();
    proj->showGlobalConnections = showGlobalCheck_->isChecked();
    proj->defaultReadOnly = defaultReadOnlyCheck_->isChecked();
    proj->lockScopeTransfer = lockScopeTransferCheck_->isChecked();
    proj->highlightWindowAccent = highlightWindowAccentCheck_->isChecked();
    const QString dataPath = repoSelect_->currentData().toString();
    const QString textPath = repoSelect_->currentText().trimmed();
    proj->linkedRepoPath = (!dataPath.isEmpty() && repoSelect_->findText(textPath) >= 0)
        ? dataPath
        : (repoSelect_->currentIndex() == 0 && textPath == repoSelect_->itemText(0) ? QString{} : textPath);
    workspace_.hasProjectMetadata = true;
}

void ProjectManagerDialog::handleCreateProject() {
    commitEditorToCurrentProject();
    const QString base = quesail::trText(QStringLiteral("新项目"));
    QString name = base;
    int suffix = 2;
    while (true) {
        bool dup = false;
        for (int i = 0; i < int(workspace_.projects.size()); ++i) {
            if (workspace_.projects.at(i).name.compare(name, Qt::CaseInsensitive) == 0) {
                dup = true;
                break;
            }
        }
        if (!dup)
            break;
        name = base + QLatin1Char(' ') + QString::number(suffix++);
    }
    const auto created = quesail::createConnectionProject(workspace_, name);
    reloadList(created.id);
    nameInput_->setFocus();
    nameInput_->selectAll();
}

void ProjectManagerDialog::handleDeleteProject() {
    commitEditorToCurrentProject();
    const auto *proj = quesail::findConnectionProject(workspace_.projects, currentProjectId_);
    if (!proj)
        return;
    const int connCount = quesail::countConnectionsInProject(workspace_.connections, proj->id);
    QVector<quesail::ConnectionProject> others;
    for (int i = 0; i < int(workspace_.projects.size()); ++i) {
        if (workspace_.projects.at(i).id != proj->id)
            others.push_back(workspace_.projects.at(i));
    }
    DeleteProjectDialog dlg(*proj, connCount, others, this);
    if (dlg.exec() != QDialog::Accepted)
        return;
    const QStringList removed = quesail::deleteConnectionProject(
        workspace_, proj->id, dlg.selectedMode(), dlg.targetProjectId());
    for (int i = 0; i < int(removed.size()); ++i)
        deletedConnectionIds_.push_back(removed.at(i));
    currentProjectId_.clear();
    reloadList({});
}

void ProjectManagerDialog::handleBrowseRepo() {
    const QString dir = QFileDialog::getExistingDirectory(
        this, quesail::trText(QStringLiteral("选择关联的脚本或 Git 仓库目录")));
    if (dir.isEmpty())
        return;
    int idx = repoSelect_->findData(dir);
    if (idx < 0) {
        repoSelect_->addItem(dir, dir);
        idx = repoSelect_->count() - 1;
    }
    repoSelect_->setCurrentIndex(idx);
}

bool promptQuickCreateProject(QWidget *parent,
                              const QString &dataDirectory,
                              quesail::WorkspaceProfiles &workspace,
                              quesail::ConnectionProject *createdOut) {
    Q_UNUSED(dataDirectory);
    quesail::ui::Dialog dlg(parent);
    dlg.setObjectName(QStringLiteral("quickCreateProjectDialog"));
    dlg.setWindowTitle(quesail::trText(QStringLiteral("新建项目")));
    dlg.setMinimumWidth(360);

    auto *root = new QVBoxLayout(&dlg);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(10);

    auto *form = new QFormLayout;
    form->setSpacing(8);
    auto *nameInput = new quesail::ui::TextInput(&dlg);
    nameInput->setObjectName(QStringLiteral("quickProjectNameInput"));
    nameInput->setPlaceholderText(quesail::trText(QStringLiteral("例如：项目 A / 订单服务")));
    form->addRow(quesail::trText(QStringLiteral("项目名称")), nameInput);

    auto *colorSelect = new quesail::ui::Select(&dlg);
    const QStringList colorKeys = quesail::availableProjectBadgeColorKeys();
    for (int i = 0; i < int(colorKeys.size()); ++i) {
        const QString &key = colorKeys.at(i);
        colorSelect->addItem(projectBadgeDotIcon(key, 10), projectBadgeColorDisplayName(key), key);
    }
    form->addRow(quesail::trText(QStringLiteral("标识颜色")), colorSelect);

    auto *showGlobal = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("在项目中同时显示全局连接")), &dlg);
    showGlobal->setChecked(true);
    form->addRow(QString{}, showGlobal);
    root->addLayout(form);

    auto *footer = new QHBoxLayout;
    footer->addStretch(1);
    auto *cancelBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("取消")), &dlg);
    auto *okBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("创建")), &dlg);
    okBtn->setProperty("primary", true);
    okBtn->setDefault(true);
    footer->addWidget(cancelBtn);
    footer->addWidget(okBtn);
    root->addLayout(footer);

    QObject::connect(cancelBtn, &QPushButton::clicked, &dlg, &QDialog::reject);
    QObject::connect(okBtn, &QPushButton::clicked, &dlg, [&] {
        if (nameInput->text().trimmed().isEmpty()) {
            nameInput->setFocus();
            return;
        }
        dlg.accept();
    });
    QObject::connect(nameInput, &QLineEdit::returnPressed, okBtn, &QPushButton::click);

    quesail::ui::applyTheme(&dlg, quesail::activeThemeSpec());
    nameInput->setFocus();
    if (dlg.exec() != QDialog::Accepted)
        return false;

    const auto created = quesail::createConnectionProject(
        workspace, nameInput->text().trimmed(), {}, colorSelect->currentData().toString(),
        {}, showGlobal->isChecked());
    if (createdOut)
        *createdOut = created;
    return true;
}
