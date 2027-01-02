#include "migration_copilot_panel.hpp"
#include "quesail/i18n.hpp"
#include "components.hpp"
#include "export_paths.hpp"
#include "message_dialog.hpp"
#include "result_grid.hpp"

#include <QAbstractTableModel>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTabWidget>
#include <QTableView>
#include <QVBoxLayout>

namespace {

void applyCopilotBadgeStyle(QLabel *label, const QString &text, const QString &kind) {
    if (!label)
        return;
    const auto p = quesail::ui::themePalette(quesail::ui::currentThemeMode());
    QString bg = p.bgSubtle, fg = p.textSecondary, border = p.border;
    if (kind == QLatin1String("prod") || kind == QLatin1String("danger")) {
        bg = p.badgeProdBg;
        fg = p.badgeProdFg;
        border = fg;
    } else if (kind == QLatin1String("staging")) {
        bg = p.badgeStagingBg;
        fg = p.badgeStagingFg;
        border = fg;
    } else if (kind == QLatin1String("test") || kind == QLatin1String("warning")) {
        bg = p.badgeTestBg;
        fg = p.badgeTestFg;
        border = fg;
    } else if (kind == QLatin1String("dev") || kind == QLatin1String("success")) {
        bg = p.badgeDevBg;
        fg = p.badgeDevFg;
        border = fg;
    }
    label->setText(text);
    label->setProperty("badgeKind", kind);
    label->setStyleSheet(QStringLiteral("QLabel { background:%1; color:%2; border:1px solid %3; "
                                        "border-radius:2px; padding:1px 8px; font-size:11px; font-weight:600; }")
                             .arg(bg, fg, border));
}

int countMemoryEntries(const quesail::MigrationTaskMemory &mem) {
    int attempts = 0;
    for (auto it = mem.l3Attempts.cbegin(); it != mem.l3Attempts.cend(); ++it)
        attempts += static_cast<int>(it.value().size());
    return static_cast<int>(mem.l1Facts.confirmedDecisions.size() + mem.l2VerifiedRules.size() + attempts);
}

class DecisionsTableModel final : public QAbstractTableModel {
public:
    explicit DecisionsTableModel(quesail::MigrationTaskMemory *mem, QObject *parent = nullptr)
        : QAbstractTableModel(parent), memory_(mem) {}

    void refresh() {
        beginResetModel();
        endResetModel();
    }

    int rowCount(const QModelIndex &p = QModelIndex()) const override {
        return (!p.isValid() && memory_) ? static_cast<int>(memory_->l1Facts.confirmedDecisions.size()) : 0;
    }

    int columnCount(const QModelIndex &p = QModelIndex()) const override {
        return p.isValid() ? 0 : 4;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0: return quesail::trText(QStringLiteral("决策 ID"));
        case 1: return quesail::trText(QStringLiteral("作用域"));
        case 2: return quesail::trText(QStringLiteral("决策内容"));
        case 3: return quesail::trText(QStringLiteral("依据说明"));
        default: return {};
        }
    }

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override {
        if (!memory_ || !index.isValid() || index.row() < 0 ||
            index.row() >= memory_->l1Facts.confirmedDecisions.size()) {
            return {};
        }
        const auto &d = memory_->l1Facts.confirmedDecisions.at(index.row());
        if (role == Qt::DisplayRole || role == Qt::ToolTipRole) {
            switch (index.column()) {
            case 0: return d.id;
            case 1: return d.scope;
            case 2: return d.decision;
            case 3: return d.rationale;
            default: return {};
            }
        }
        return {};
    }

private:
    quesail::MigrationTaskMemory *memory_ = nullptr;
};

class VerifiedRulesTableModel final : public QAbstractTableModel {
public:
    explicit VerifiedRulesTableModel(quesail::MigrationTaskMemory *mem, QObject *parent = nullptr)
        : QAbstractTableModel(parent), memory_(mem) {}

    void refresh() {
        beginResetModel();
        endResetModel();
    }

    int rowCount(const QModelIndex &p = QModelIndex()) const override {
        return (!p.isValid() && memory_) ? static_cast<int>(memory_->l2VerifiedRules.size()) : 0;
    }

    int columnCount(const QModelIndex &p = QModelIndex()) const override {
        return p.isValid() ? 0 : 5;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0: return quesail::trText(QStringLiteral("规则 ID"));
        case 1: return quesail::trText(QStringLiteral("状态 / 命中"));
        case 2: return quesail::trText(QStringLiteral("错误特征"));
        case 3: return quesail::trText(QStringLiteral("源模式"));
        case 4: return quesail::trText(QStringLiteral("目标替换"));
        default: return {};
        }
    }

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override {
        if (!memory_ || !index.isValid() || index.row() < 0 ||
            index.row() >= memory_->l2VerifiedRules.size()) {
            return {};
        }
        const auto &r = memory_->l2VerifiedRules.at(index.row());
        if (role == Qt::DisplayRole || role == Qt::ToolTipRole) {
            switch (index.column()) {
            case 0: return r.ruleId;
            case 1: return quesail::trText(QStringLiteral("%1 · %2 次")).arg(quesail::trText(r.enabled ? QStringLiteral("启用") : QStringLiteral("停用"))).arg(r.hitCount);
            case 2: return r.errorCode.isEmpty() ? r.phase : r.errorCode;
            case 3: return r.sourcePattern;
            case 4: return r.targetPattern;
            default: return {};
            }
        }
        return {};
    }

private:
    quesail::MigrationTaskMemory *memory_ = nullptr;
};

struct FlatAttemptRow {
    QString objectKey;
    quesail::MigrationAttemptEntry entry;
};

class AttemptsTableModel final : public QAbstractTableModel {
public:
    explicit AttemptsTableModel(quesail::MigrationTaskMemory *mem, QObject *parent = nullptr)
        : QAbstractTableModel(parent), memory_(mem) {
        reload();
    }

    void reload() {
        beginResetModel();
        rows_.clear();
        if (memory_) {
            for (auto it = memory_->l3Attempts.cbegin(); it != memory_->l3Attempts.cend(); ++it) {
                for (const auto &entry : it.value())
                    rows_.push_back({it.key(), entry});
            }
        }
        endResetModel();
    }

    int rowCount(const QModelIndex &p = QModelIndex()) const override {
        return p.isValid() ? 0 : static_cast<int>(rows_.size());
    }

    int columnCount(const QModelIndex &p = QModelIndex()) const override {
        return p.isValid() ? 0 : 5;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0: return quesail::trText(QStringLiteral("对象 Key"));
        case 1: return quesail::trText(QStringLiteral("轮次"));
        case 2: return quesail::trText(QStringLiteral("结果"));
        case 3: return quesail::trText(QStringLiteral("错误信息 / 排除方向"));
        case 4: return quesail::trText(QStringLiteral("候选 SQL 摘要"));
        default: return {};
        }
    }

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override {
        if (!index.isValid() || index.row() < 0 || index.row() >= rows_.size())
            return {};
        const auto &r = rows_.at(index.row());
        if (role == Qt::DisplayRole || role == Qt::ToolTipRole) {
            switch (index.column()) {
            case 0: return r.objectKey;
            case 1: return QStringLiteral("#%1 (%2)").arg(r.entry.attempt).arg(r.entry.stepId);
            case 2: return r.entry.outcome;
            case 3: return r.entry.rejectedHypothesis.isEmpty() ? r.entry.errorMessage : r.entry.rejectedHypothesis;
            case 4: return r.entry.triedSqlPreview;
            default: return {};
            }
        }
        return {};
    }

private:
    quesail::MigrationTaskMemory *memory_ = nullptr;
    QVector<FlatAttemptRow> rows_;
};

class KbRulesTableModel final : public QAbstractTableModel {
public:
    explicit KbRulesTableModel(quesail::MigrationDialectKnowledgeBase *kb, QObject *parent = nullptr)
        : QAbstractTableModel(parent), kb_(kb) {}

    void refresh() {
        beginResetModel();
        endResetModel();
    }

    int rowCount(const QModelIndex &p = QModelIndex()) const override {
        return (!p.isValid() && kb_) ? static_cast<int>(kb_->rules.size()) : 0;
    }

    int columnCount(const QModelIndex &p = QModelIndex()) const override {
        return p.isValid() ? 0 : 6;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        switch (section) {
        case 0: return quesail::trText(QStringLiteral("规则 ID"));
        case 1: return quesail::trText(QStringLiteral("方言路由"));
        case 2: return quesail::trText(QStringLiteral("状态 / 验证"));
        case 3: return quesail::trText(QStringLiteral("源模式（脱敏）"));
        case 4: return quesail::trText(QStringLiteral("目标替换（脱敏）"));
        case 5: return quesail::trText(QStringLiteral("经验说明"));
        default: return {};
        }
    }

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override {
        if (!kb_ || !index.isValid() || index.row() < 0 || index.row() >= kb_->rules.size())
            return {};
        const auto &r = kb_->rules.at(index.row());
        if (role == Qt::DisplayRole || role == Qt::ToolTipRole) {
            switch (index.column()) {
            case 0: return r.kbRuleId;
            case 1: return QStringLiteral("%1 -> %2").arg(quesail::databaseKindName(r.sourceDriver),
                                                          quesail::databaseKindName(r.targetDriver));
            case 2: return quesail::trText(QStringLiteral("%1 · %2 次")).arg(quesail::trText(r.enabled ? QStringLiteral("启用") : QStringLiteral("停用"))).arg(r.verifiedCount);
            case 3: return r.sourcePattern;
            case 4: return r.targetPattern;
            case 5: return r.rationale;
            default: return {};
            }
        }
        return {};
    }

private:
    quesail::MigrationDialectKnowledgeBase *kb_ = nullptr;
};

} // namespace

MigrationCopilotPanel::MigrationCopilotPanel(QWidget *parent)
    : QFrame(parent) {
    setObjectName(QStringLiteral("migrationCopilotPanel"));
    quesail::ui::styleCardPanel(this);
    setMinimumWidth(300);
    setMaximumWidth(520);
    setupUi();
    refreshDisplay();
    updateActionStates();
}

void MigrationCopilotPanel::setupUi() {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(10, 8, 10, 8);
    root->setSpacing(8);

    // Header row
    auto *header = new QHBoxLayout;
    titleLabel_ = new QLabel(QStringLiteral("迁移 AI 副驾驶"), this);
    titleLabel_->setStyleSheet(QStringLiteral("font-weight:600; font-size:13px;"));
    stageBadge_ = quesail::ui::makeBadgeLabel(currentStageLabel_, QStringLiteral("neutral"), this);
    stageBadge_->setObjectName(QStringLiteral("copilotStageBadge"));
    closeButton_ = new quesail::ui::Button(QStringLiteral("收起"), QStringLiteral("copilotCloseBtn"),
                                           quesail::ui::QuickActionIcon::Close, this);
    header->addWidget(titleLabel_);
    header->addWidget(stageBadge_);
    header->addStretch();
    header->addWidget(closeButton_);
    root->addLayout(header);

    // Autonomy & rounds control card
    auto *ctrlBox = new QFrame(this);
    ctrlBox->setObjectName(QStringLiteral("copilotControlCard"));
    quesail::ui::styleCardPanel(ctrlBox);
    auto *ctrlLayout = new QVBoxLayout(ctrlBox);
    ctrlLayout->setContentsMargins(10, 8, 10, 8);
    ctrlLayout->setSpacing(6);

    auto *modeRow = new QHBoxLayout;
    auto *modeLbl = new QLabel(QStringLiteral("介入模式"), ctrlBox);
    modeSelect_ = new quesail::ui::Select(ctrlBox);
    modeSelect_->setObjectName(QStringLiteral("copilotAutonomyModeSelect"));
    modeSelect_->addItem(quesail::migrationAiAutonomyModeLabel(quesail::MigrationAiAutonomyMode::GuardedAutoHeal),
                         static_cast<int>(quesail::MigrationAiAutonomyMode::GuardedAutoHeal));
    modeSelect_->addItem(quesail::migrationAiAutonomyModeLabel(quesail::MigrationAiAutonomyMode::Copilot),
                         static_cast<int>(quesail::MigrationAiAutonomyMode::Copilot));
    modeSelect_->addItem(quesail::migrationAiAutonomyModeLabel(quesail::MigrationAiAutonomyMode::Advisory),
                         static_cast<int>(quesail::MigrationAiAutonomyMode::Advisory));
    modeRow->addWidget(modeLbl);
    modeRow->addWidget(modeSelect_, 1);
    ctrlLayout->addLayout(modeRow);

    auto *roundRow = new QHBoxLayout;
    auto *roundsLbl = new QLabel(QStringLiteral("自愈上限轮次"), ctrlBox);
    maxRoundsSpin_ = new quesail::ui::NumberInput(ctrlBox);
    maxRoundsSpin_->setObjectName(QStringLiteral("copilotMaxRoundsSpin"));
    maxRoundsSpin_->setRange(1, 3);
    maxRoundsSpin_->setValue(2);
    maxRoundsSpin_->setSuffix(quesail::trText(QStringLiteral(" 轮")));
    maxRoundsSpin_->setMinimumWidth(78);
    auto *parallelLbl = new QLabel(QStringLiteral("多 Agent 并发"), ctrlBox);
    parallelAgentsSpin_ = new quesail::ui::NumberInput(ctrlBox);
    parallelAgentsSpin_->setObjectName(QStringLiteral("copilotParallelAgentsSpin"));
    parallelAgentsSpin_->setRange(1, 6);
    parallelAgentsSpin_->setValue(3);
    parallelAgentsSpin_->setSuffix(quesail::trText(QStringLiteral(" 个")));
    parallelAgentsSpin_->setMinimumWidth(78);
    roundRow->addWidget(roundsLbl);
    roundRow->addWidget(maxRoundsSpin_);
    roundRow->addSpacing(8);
    roundRow->addWidget(parallelLbl);
    roundRow->addWidget(parallelAgentsSpin_);
    roundRow->addStretch();
    ctrlLayout->addLayout(roundRow);

    auto *memoryRow = new QHBoxLayout;
    memoryInspectorButton_ = new quesail::ui::Button(QStringLiteral("任务记忆 0 条"),
                                                     QStringLiteral("copilotMemoryInspectorBtn"),
                                                     quesail::ui::QuickActionIcon::Info,
                                                     ctrlBox);
    memoryRow->addWidget(memoryInspectorButton_);
    memoryRow->addStretch();
    ctrlLayout->addLayout(memoryRow);

    adversarialCriticCheck_ = new quesail::ui::CheckBox(
        QStringLiteral("复杂例程/包启用转换-审查对抗精修"), ctrlBox);
    adversarialCriticCheck_->setObjectName(QStringLiteral("copilotAdversarialCheck"));
    adversarialCriticCheck_->setChecked(true);
    ctrlLayout->addWidget(adversarialCriticCheck_);

    sampleInspectCheck_ = new quesail::ui::CheckBox(
        QStringLiteral("允许排障时读取脱敏样本（最多 5 行）"), ctrlBox);
    sampleInspectCheck_->setObjectName(QStringLiteral("copilotSampleInspectCheck"));
    ctrlLayout->addWidget(sampleInspectCheck_);

    auto *actionRow = new QHBoxLayout;
    errorClusterBadge_ = quesail::ui::makeBadgeLabel(QStringLiteral("待修复 0 项 · 0 簇"),
                                                     QStringLiteral("neutral"), ctrlBox);
    batchHealButton_ = new quesail::ui::Button(QStringLiteral("AI 批量聚类修复"),
                                               QStringLiteral("copilotBatchAutoHealBtn"),
                                               quesail::ui::QuickActionIcon::Repair,
                                               ctrlBox);
    batchHealButton_->setProperty("primary", true);
    actionRow->addWidget(errorClusterBadge_);
    actionRow->addStretch();
    actionRow->addWidget(batchHealButton_);
    ctrlLayout->addLayout(actionRow);

    root->addWidget(ctrlBox);

    quesail::ui::bindThemeRefresh(this, [this, ctrlBox]() {
        quesail::ui::styleCardPanel(this);
        quesail::ui::styleCardPanel(ctrlBox);
        if (stageBadge_) {
            const QString kind = stageBadge_->property("badgeKind").toString();
            applyCopilotBadgeStyle(stageBadge_, stageBadge_->text(),
                                   kind.isEmpty() ? QStringLiteral("dev") : kind);
        }
        if (errorClusterBadge_) {
            const QString kind = errorClusterBadge_->property("badgeKind").toString();
            applyCopilotBadgeStyle(errorClusterBadge_, errorClusterBadge_->text(),
                                   kind.isEmpty() ? QStringLiteral("neutral") : kind);
        }
    });

    // Conversation & status feed
    feedView_ = new QPlainTextEdit(this);
    feedView_->setObjectName(QStringLiteral("copilotFeedView"));
    feedView_->setReadOnly(true);
    feedView_->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    feedView_->setPlaceholderText(QStringLiteral("迁移 AI 副驾驶会持续记录本任务的 L1 全局决策、L2 已验证改写与 L3 失败轨迹；断点暂停或重启任务后仍保留共享记忆。"));
    root->addWidget(feedView_, 1);

    // Bottom ask bar
    auto *askRow = new QHBoxLayout;
    questionInput_ = new quesail::ui::TextInput(this);
    questionInput_->setObjectName(QStringLiteral("copilotQuestionInput"));
    questionInput_->setPlaceholderText(QStringLiteral("围绕当前任务与记忆自由提问"));
    sendQuestionButton_ = new quesail::ui::Button(QStringLiteral("发送"),
                                                  QStringLiteral("copilotSendQuestionBtn"),
                                                  quesail::ui::QuickActionIcon::Message,
                                                  this);
    clearHistoryButton_ = new quesail::ui::Button(QStringLiteral("清空"),
                                                  QStringLiteral("copilotClearHistoryBtn"),
                                                  quesail::ui::QuickActionIcon::Erase,
                                                  this);
    askRow->addWidget(questionInput_, 1);
    askRow->addWidget(sendQuestionButton_);
    askRow->addWidget(clearHistoryButton_);
    root->addLayout(askRow);

    connect(closeButton_, &QToolButton::clicked, this, &MigrationCopilotPanel::closeRequested);
    connect(modeSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (idx < 0 || memory_.archivedReadOnly)
            return;
        const auto mode = static_cast<quesail::MigrationAiAutonomyMode>(modeSelect_->itemData(idx).toInt());
        memory_.autonomyMode = mode;
        emit autonomyModeChanged(mode);
        updateActionStates();
    });
    connect(maxRoundsSpin_, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int val) {
        if (memory_.archivedReadOnly)
            return;
        memory_.maxAutoRetryRounds = qBound(1, val, 3);
        emit maxAutoRetryRoundsChanged(memory_.maxAutoRetryRounds);
    });
    connect(parallelAgentsSpin_, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int val) {
        emit parallelAgentCountChanged(qBound(1, val, 6));
    });
    connect(adversarialCriticCheck_, &QCheckBox::toggled, this, [this](bool checked) {
        emit adversarialCriticEnabledChanged(checked);
    });
    connect(sampleInspectCheck_, &QCheckBox::toggled, this, [this](bool checked) {
        if (memory_.archivedReadOnly)
            return;
        memory_.allowSampleInspect = checked;
        emit allowSampleInspectChanged(checked);
    });
    connect(memoryInspectorButton_, &QToolButton::clicked, this, &MigrationCopilotPanel::openMemoryInspector);
    connect(batchHealButton_, &QToolButton::clicked, this, &MigrationCopilotPanel::batchAutoHealRequested);
    connect(sendQuestionButton_, &QToolButton::clicked, this, &MigrationCopilotPanel::submitQuestion);
    connect(questionInput_, &QLineEdit::returnPressed, this, &MigrationCopilotPanel::submitQuestion);
    connect(clearHistoryButton_, &QToolButton::clicked, this, &MigrationCopilotPanel::clearConversationHistory);
}

void MigrationCopilotPanel::setMemory(const quesail::MigrationTaskMemory &memory) {
    memory_ = memory;
    refreshDisplay();
    updateActionStates();
}

void MigrationCopilotPanel::setKnowledgeBase(const quesail::MigrationDialectKnowledgeBase &kb) {
    knowledgeBase_ = kb;
    refreshDisplay();
}

int MigrationCopilotPanel::parallelAgentCount() const {
    return parallelAgentsSpin_ ? qBound(1, parallelAgentsSpin_->value(), 6) : 3;
}

bool MigrationCopilotPanel::adversarialCriticEnabled() const {
    return !adversarialCriticCheck_ || adversarialCriticCheck_->isChecked();
}

void MigrationCopilotPanel::setCurrentStage(const QString &stageLabel, const QString &objectKey) {
    currentStageLabel_ = stageLabel.trimmed().isEmpty() ? QStringLiteral("通用") : stageLabel.trimmed();
    activeObjectKey_ = objectKey.trimmed();
    if (stageBadge_) {
        const QString trStage = quesail::trText(currentStageLabel_);
        const QString badgeText = activeObjectKey_.isEmpty()
                                      ? trStage
                                      : QStringLiteral("%1 · %2").arg(trStage, activeObjectKey_.section(QLatin1Char(':'), -1));
        applyCopilotBadgeStyle(stageBadge_, badgeText, QStringLiteral("dev"));
    }
}

void MigrationCopilotPanel::setBusy(bool busy) {
    busy_ = busy;
    updateActionStates();
}

void MigrationCopilotPanel::setErrorSummary(int unresolvedErrorCount, int clusterCount) {
    unresolvedErrorCount_ = qMax(0, unresolvedErrorCount);
    clusterCount_ = qMax(0, clusterCount);
    if (errorClusterBadge_) {
        const QString kind = unresolvedErrorCount_ > 0 ? QStringLiteral("warning") : QStringLiteral("success");
        applyCopilotBadgeStyle(
            errorClusterBadge_,
            quesail::trText(QStringLiteral("待修复 %1 项 · %2 簇")).arg(unresolvedErrorCount_).arg(clusterCount_),
            kind);
    }
    updateActionStates();
}

void MigrationCopilotPanel::appendActivityLine(const QString &line) {
    if (!feedView_ || line.trimmed().isEmpty())
        return;
    const QString ts = QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss"));
    feedView_->appendPlainText(QStringLiteral("[%1] %2").arg(ts, line.trimmed()));
}

void MigrationCopilotPanel::refreshDisplay() {
    {
        QSignalBlocker bMode(modeSelect_);
        const int idx = modeSelect_->findData(static_cast<int>(memory_.autonomyMode));
        modeSelect_->setCurrentIndex(idx >= 0 ? idx : 0);
    }
    {
        QSignalBlocker bSpin(maxRoundsSpin_);
        maxRoundsSpin_->setValue(qBound(1, memory_.maxAutoRetryRounds, 3));
    }
    {
        QSignalBlocker bSample(sampleInspectCheck_);
        sampleInspectCheck_->setChecked(memory_.allowSampleInspect);
    }
    if (memoryInspectorButton_) {
        memoryInspectorButton_->setText(
            quesail::trText(QStringLiteral("任务记忆 %1 条 · 知识库 %2 条"))
                .arg(countMemoryEntries(memory_))
                .arg(knowledgeBase_.rules.size()));
    }

    if (feedView_) {
        QStringList blocks;
        if (!memory_.l1Facts.schemaMappings.isEmpty()) {
            QStringList pairs;
            for (auto it = memory_.l1Facts.schemaMappings.cbegin(); it != memory_.l1Facts.schemaMappings.cend(); ++it)
                pairs << QStringLiteral("%1 -> %2").arg(it.key(), it.value());
            blocks << quesail::trText(QStringLiteral("[任务上下文] %1 -> %2 | Schema: %3 | L1决策 %4 · L2规则 %5 · L3对象 %6"))
                          .arg(quesail::trText(quesail::databaseKindName(memory_.l1Facts.sourceDriver)),
                               quesail::trText(quesail::databaseKindName(memory_.l1Facts.targetDriver)),
                               pairs.join(QStringLiteral(", ")))
                          .arg(memory_.l1Facts.confirmedDecisions.size())
                          .arg(memory_.l2VerifiedRules.size())
                          .arg(memory_.l3Attempts.size());
        }
        for (const auto &msg : memory_.chatHistory) {
            const QString prefix = quesail::trText((msg.role == QLatin1String("user")) ? QStringLiteral("你") : QStringLiteral("AI 副驾驶"));
            blocks << QStringLiteral("%1: %2").arg(prefix, msg.text);
        }
        feedView_->setPlainText(blocks.join(QStringLiteral("\n\n")));
    }
}

void MigrationCopilotPanel::updateActionStates() {
    const bool editable = !busy_ && !memory_.archivedReadOnly;
    if (modeSelect_)
        modeSelect_->setEnabled(editable);
    if (maxRoundsSpin_)
        maxRoundsSpin_->setEnabled(editable);
    if (parallelAgentsSpin_)
        parallelAgentsSpin_->setEnabled(editable);
    if (adversarialCriticCheck_)
        adversarialCriticCheck_->setEnabled(editable);
    if (sampleInspectCheck_)
        sampleInspectCheck_->setEnabled(editable);
    if (batchHealButton_)
        batchHealButton_->setEnabled(!busy_ && !memory_.archivedReadOnly && unresolvedErrorCount_ > 0);
    if (questionInput_)
        questionInput_->setEnabled(!busy_);
    if (sendQuestionButton_)
        sendQuestionButton_->setEnabled(!busy_);
    if (clearHistoryButton_)
        clearHistoryButton_->setEnabled(editable && !memory_.chatHistory.isEmpty());
}

void MigrationCopilotPanel::submitQuestion() {
    if (busy_ || !questionInput_)
        return;
    const QString text = questionInput_->text().trimmed();
    if (text.isEmpty())
        return;
    questionInput_->clear();
    emit questionSubmitted(text);
}

void MigrationCopilotPanel::clearConversationHistory() {
    if (busy_ || memory_.archivedReadOnly)
        return;
    memory_.chatHistory.clear();
    refreshDisplay();
    updateActionStates();
    emit memoryEdited(memory_);
}

void MigrationCopilotPanel::openMemoryInspector() {
    quesail::ui::Dialog dlg(this);
    dlg.setWindowTitle(QStringLiteral("任务共享记忆检查器"));
    dlg.resize(840, 520);

    auto *root = new QVBoxLayout(&dlg);
    auto *summary = new QLabel(
        quesail::trText(QStringLiteral("任务 %1 · L1 决策 %2 条 · L2 已验证规则 %3 条 · L3 失败轨迹对象 %4 个 · L4 跨任务知识库 %5 条%6"))
            .arg(memory_.taskId)
            .arg(memory_.l1Facts.confirmedDecisions.size())
            .arg(memory_.l2VerifiedRules.size())
            .arg(memory_.l3Attempts.size())
            .arg(knowledgeBase_.rules.size())
            .arg(memory_.archivedReadOnly ? quesail::trText(QStringLiteral("（已归档只读）")) : QString{}),
        &dlg);
    root->addWidget(summary);

    auto *tabs = new QTabWidget(&dlg);
    root->addWidget(tabs, 1);

    // Tab 1: L1 Decisions
    auto *l1Page = new QWidget(tabs);
    auto *l1Layout = new QVBoxLayout(l1Page);
    auto *l1Model = new DecisionsTableModel(&memory_, l1Page);
    auto *l1Table = new QTableView(l1Page);
    l1Table->setModel(l1Model);
    l1Table->setSelectionBehavior(QAbstractItemView::SelectRows);
    l1Table->setSelectionMode(QAbstractItemView::SingleSelection);
    quesail::ui::installAdaptiveGridColumns(l1Table, 380, 56, 120);
    l1Layout->addWidget(l1Table, 1);

    auto *l1Btns = new QHBoxLayout;
    auto *addDecBtn = new quesail::ui::Button(QStringLiteral("新增 L1 决策"), QStringLiteral("memAddL1Btn"),
                                              quesail::ui::QuickActionIcon::Add, l1Page);
    auto *delDecBtn = new quesail::ui::Button(QStringLiteral("删除选中决策"), QStringLiteral("memDelL1Btn"),
                                              quesail::ui::QuickActionIcon::Remove, l1Page);
    addDecBtn->setEnabled(!memory_.archivedReadOnly);
    delDecBtn->setEnabled(!memory_.archivedReadOnly);
    l1Btns->addWidget(addDecBtn);
    l1Btns->addWidget(delDecBtn);
    l1Btns->addStretch();
    l1Layout->addLayout(l1Btns);
    tabs->addTab(l1Page, QStringLiteral("L1 任务事实与决策"));

    // Tab 2: L2 Verified Rules
    auto *l2Page = new QWidget(tabs);
    auto *l2Layout = new QVBoxLayout(l2Page);
    auto *l2Model = new VerifiedRulesTableModel(&memory_, l2Page);
    auto *l2Table = new QTableView(l2Page);
    l2Table->setModel(l2Model);
    l2Table->setSelectionBehavior(QAbstractItemView::SelectRows);
    l2Table->setSelectionMode(QAbstractItemView::SingleSelection);
    quesail::ui::installAdaptiveGridColumns(l2Table, 380, 56, 120);
    l2Layout->addWidget(l2Table, 1);

    auto *l2Btns = new QHBoxLayout;
    auto *promoteL2Btn = new quesail::ui::Button(QStringLiteral("沉淀至 L4 知识库"), QStringLiteral("memPromoteL2ToL4Btn"),
                                                 quesail::ui::QuickActionIcon::Add, l2Page);
    auto *toggleRuleBtn = new quesail::ui::Button(QStringLiteral("切换启用状态"), QStringLiteral("memToggleL2Btn"),
                                                  quesail::ui::QuickActionIcon::Disable, l2Page);
    auto *delRuleBtn = new quesail::ui::Button(QStringLiteral("删除选中规则"), QStringLiteral("memDelL2Btn"),
                                               quesail::ui::QuickActionIcon::Remove, l2Page);
    promoteL2Btn->setEnabled(!memory_.l2VerifiedRules.isEmpty());
    toggleRuleBtn->setEnabled(!memory_.archivedReadOnly);
    delRuleBtn->setEnabled(!memory_.archivedReadOnly);
    l2Btns->addWidget(promoteL2Btn);
    l2Btns->addWidget(toggleRuleBtn);
    l2Btns->addWidget(delRuleBtn);
    l2Btns->addStretch();
    l2Layout->addLayout(l2Btns);
    tabs->addTab(l2Page, QStringLiteral("L2 已验证改写规则"));

    // Tab 3: L3 Attempts
    auto *l3Page = new QWidget(tabs);
    auto *l3Layout = new QVBoxLayout(l3Page);
    auto *l3Model = new AttemptsTableModel(&memory_, l3Page);
    auto *l3Table = new QTableView(l3Page);
    l3Table->setModel(l3Model);
    l3Table->setSelectionBehavior(QAbstractItemView::SelectRows);
    quesail::ui::installAdaptiveGridColumns(l3Table, 380, 56, 120);
    l3Layout->addWidget(l3Table, 1);

    auto *l3Btns = new QHBoxLayout;
    auto *clearL3Btn = new quesail::ui::Button(QStringLiteral("清空 L3 失败轨迹"), QStringLiteral("memClearL3Btn"),
                                               quesail::ui::QuickActionIcon::Erase, l3Page);
    clearL3Btn->setEnabled(!memory_.archivedReadOnly && !memory_.l3Attempts.isEmpty());
    l3Btns->addWidget(clearL3Btn);
    l3Btns->addStretch();
    l3Layout->addLayout(l3Btns);
    tabs->addTab(l3Page, QStringLiteral("L3 失败与重试轨迹"));

    // Tab 4: L4 Cross-Task Dialect Knowledge Base
    auto *l4Page = new QWidget(tabs);
    auto *l4Layout = new QVBoxLayout(l4Page);
    auto *l4Model = new KbRulesTableModel(&knowledgeBase_, l4Page);
    auto *l4Table = new QTableView(l4Page);
    l4Table->setObjectName(QStringLiteral("copilotL4KbTable"));
    l4Table->setModel(l4Model);
    l4Table->setSelectionBehavior(QAbstractItemView::SelectRows);
    l4Table->setSelectionMode(QAbstractItemView::SingleSelection);
    quesail::ui::installAdaptiveGridColumns(l4Table, 380, 56, 120);
    l4Layout->addWidget(l4Table, 1);

    auto *l4Btns = new QHBoxLayout;
    auto *kbToggleBtn = new quesail::ui::Button(QStringLiteral("切换启用状态"), QStringLiteral("kbToggleRuleBtn"),
                                                quesail::ui::QuickActionIcon::Disable, l4Page);
    auto *kbDeleteBtn = new quesail::ui::Button(QStringLiteral("删除选中规则"), QStringLiteral("kbDeleteRuleBtn"),
                                                quesail::ui::QuickActionIcon::Remove, l4Page);
    auto *kbImportBtn = new quesail::ui::Button(QStringLiteral("导入知识库 JSON"), QStringLiteral("kbImportBtn"),
                                                quesail::ui::QuickActionIcon::Import, l4Page);
    auto *kbExportBtn = new quesail::ui::Button(QStringLiteral("导出知识库 JSON"), QStringLiteral("kbExportBtn"),
                                                quesail::ui::QuickActionIcon::Export, l4Page);
    l4Btns->addWidget(kbToggleBtn);
    l4Btns->addWidget(kbDeleteBtn);
    l4Btns->addStretch();
    l4Btns->addWidget(kbImportBtn);
    l4Btns->addWidget(kbExportBtn);
    l4Layout->addLayout(l4Btns);
    tabs->addTab(l4Page, QStringLiteral("L4 跨任务方言知识库"));

    bool mutated = false;
    bool kbMutated = false;

    connect(addDecBtn, &QToolButton::clicked, &dlg, [&] {
        quesail::ui::Dialog addDlg(&dlg);
        addDlg.setWindowTitle(QStringLiteral("新增 L1 任务决策"));
        auto *vbox = new QVBoxLayout(&addDlg);
        auto *form = new QFormLayout;
        auto *scopeIn = new quesail::ui::TextInput(&addDlg);
        scopeIn->setPlaceholderText(QStringLiteral("例如 global 或 index:columnstore"));
        auto *decIn = new quesail::ui::TextInput(&addDlg);
        decIn->setPlaceholderText(QStringLiteral("例如 skip_with_warning"));
        auto *ratIn = new quesail::ui::TextInput(&addDlg);
        ratIn->setPlaceholderText(QStringLiteral("决策理由说明"));
        form->addRow(QStringLiteral("作用域"), scopeIn);
        form->addRow(QStringLiteral("决策标识"), decIn);
        form->addRow(QStringLiteral("依据说明"), ratIn);
        vbox->addLayout(form);
        auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &addDlg);
        bb->button(QDialogButtonBox::Ok)->setText(QStringLiteral("确定"));
        bb->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("取消"));
        vbox->addWidget(bb);
        connect(bb, &QDialogButtonBox::accepted, &addDlg, &QDialog::accept);
        connect(bb, &QDialogButtonBox::rejected, &addDlg, &QDialog::reject);
        if (addDlg.exec() != QDialog::Accepted || decIn->text().trimmed().isEmpty())
            return;

        quesail::MigrationMemoryDecision d;
        d.scope = scopeIn->text().trimmed().isEmpty() ? QStringLiteral("global") : scopeIn->text().trimmed();
        d.decision = decIn->text().trimmed();
        d.rationale = ratIn->text().trimmed();
        d.pinned = true;
        quesail::upsertMemoryDecision(memory_, d);
        l1Model->refresh();
        mutated = true;
    });

    connect(delDecBtn, &QToolButton::clicked, &dlg, [&] {
        const auto idx = l1Table->currentIndex();
        if (!idx.isValid() || idx.row() >= memory_.l1Facts.confirmedDecisions.size())
            return;
        const QString id = memory_.l1Facts.confirmedDecisions.at(idx.row()).id;
        if (quesail::removeMemoryDecision(memory_, id)) {
            l1Model->refresh();
            mutated = true;
        }
    });

    connect(toggleRuleBtn, &QToolButton::clicked, &dlg, [&] {
        const auto idx = l2Table->currentIndex();
        if (!idx.isValid() || idx.row() >= memory_.l2VerifiedRules.size())
            return;
        const auto &r = memory_.l2VerifiedRules.at(idx.row());
        if (quesail::setVerifiedRuleEnabled(memory_, r.ruleId, !r.enabled)) {
            l2Model->refresh();
            mutated = true;
        }
    });

    connect(delRuleBtn, &QToolButton::clicked, &dlg, [&] {
        const auto idx = l2Table->currentIndex();
        if (!idx.isValid() || idx.row() >= memory_.l2VerifiedRules.size())
            return;
        const QString id = memory_.l2VerifiedRules.at(idx.row()).ruleId;
        if (quesail::removeVerifiedRule(memory_, id)) {
            l2Model->refresh();
            mutated = true;
        }
    });

    connect(clearL3Btn, &QToolButton::clicked, &dlg, [&] {
        memory_.l3Attempts.clear();
        l3Model->reload();
        clearL3Btn->setEnabled(false);
        mutated = true;
    });

    connect(promoteL2Btn, &QToolButton::clicked, &dlg, [&] {
        const auto idx = l2Table->currentIndex();
        if (!idx.isValid() || idx.row() >= memory_.l2VerifiedRules.size()) {
            quesail::ui::MessageDialog::information(&dlg, QStringLiteral("未选择规则"), QStringLiteral("请先在列表中选中一条 L2 已验证改写规则。"));
            return;
        }
        const auto &l2 = memory_.l2VerifiedRules.at(idx.row());
        QStringList knownSchemas;
        for (auto it = memory_.l1Facts.schemaMappings.cbegin(); it != memory_.l1Facts.schemaMappings.cend(); ++it) {
            knownSchemas << it.key() << it.value();
        }
        quesail::MigrationDialectKbRule draft = quesail::abstractL2RuleToL4KbRule(
            l2, memory_.l1Facts.sourceDriver, memory_.l1Facts.targetDriver, knownSchemas, {});

        quesail::ui::Dialog reviewDlg(&dlg);
        reviewDlg.setWindowTitle(QStringLiteral("审核并沉淀至 L4 方言知识库"));
        reviewDlg.resize(560, 320);
        auto *vbox = new QVBoxLayout(&reviewDlg);
        auto *hint = new QLabel(
            quesail::trText(QStringLiteral("方言路由：%1 -> %2\n已自动剥离业务 Schema、表名、字面量与凭证，请审核无误后保存至跨任务 L4 知识库："))
                .arg(quesail::databaseKindName(draft.sourceDriver),
                     quesail::databaseKindName(draft.targetDriver)),
            &reviewDlg);
        hint->setWordWrap(true);
        vbox->addWidget(hint);

        auto *form = new QFormLayout;
        auto *srcIn = new quesail::ui::TextInput(&reviewDlg);
        srcIn->setText(draft.sourcePattern);
        auto *dstIn = new quesail::ui::TextInput(&reviewDlg);
        dstIn->setText(draft.targetPattern);
        auto *ratIn = new quesail::ui::TextInput(&reviewDlg);
        ratIn->setText(draft.rationale);
        form->addRow(QStringLiteral("源模式（脱敏）"), srcIn);
        form->addRow(QStringLiteral("目标替换（脱敏）"), dstIn);
        form->addRow(QStringLiteral("规则说明"), ratIn);
        vbox->addLayout(form);

        auto *bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &reviewDlg);
        bb->button(QDialogButtonBox::Ok)->setText(QStringLiteral("确认沉淀"));
        bb->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("取消"));
        vbox->addWidget(bb);
        connect(bb, &QDialogButtonBox::accepted, &reviewDlg, &QDialog::accept);
        connect(bb, &QDialogButtonBox::rejected, &reviewDlg, &QDialog::reject);
        if (reviewDlg.exec() != QDialog::Accepted || srcIn->text().trimmed().isEmpty())
            return;

        draft.sourcePattern = quesail::desensitizeTextForL4Rule(srcIn->text(), knownSchemas);
        draft.targetPattern = quesail::desensitizeTextForL4Rule(dstIn->text(), knownSchemas);
        draft.rationale = quesail::desensitizeTextForL4Rule(ratIn->text(), knownSchemas);
        quesail::upsertKnowledgeBaseRule(knowledgeBase_, draft);
        l4Model->refresh();
        tabs->setCurrentWidget(l4Page);
        kbMutated = true;
    });

    connect(kbToggleBtn, &QToolButton::clicked, &dlg, [&] {
        const auto idx = l4Table->currentIndex();
        if (!idx.isValid() || idx.row() >= knowledgeBase_.rules.size())
            return;
        const auto &r = knowledgeBase_.rules.at(idx.row());
        if (quesail::setKnowledgeBaseRuleEnabled(knowledgeBase_, r.kbRuleId, !r.enabled)) {
            l4Model->refresh();
            kbMutated = true;
        }
    });

    connect(kbDeleteBtn, &QToolButton::clicked, &dlg, [&] {
        const auto idx = l4Table->currentIndex();
        if (!idx.isValid() || idx.row() >= knowledgeBase_.rules.size())
            return;
        const QString id = knowledgeBase_.rules.at(idx.row()).kbRuleId;
        if (quesail::removeKnowledgeBaseRule(knowledgeBase_, id)) {
            l4Model->refresh();
            kbMutated = true;
        }
    });

    connect(kbImportBtn, &QToolButton::clicked, &dlg, [&] {
        const QString path = QFileDialog::getOpenFileName(
            &dlg, QStringLiteral("导入 L4 方言知识库 JSON"), quesail::ui::defaultOpenDirectory(&dlg),
            QStringLiteral("JSON 文件 (*.json)"));
        if (path.isEmpty())
            return;
        int importedCount = 0;
        QString err;
        if (!quesail::importMigrationKnowledgeBaseFromFile(path, knowledgeBase_, &importedCount, &err)) {
            quesail::ui::MessageDialog::warning(&dlg, QStringLiteral("导入知识库失败"), err);
            return;
        }
        l4Model->refresh();
        kbMutated = true;
        quesail::ui::MessageDialog::information(
            &dlg, QStringLiteral("导入知识库成功"),
            quesail::trText(QStringLiteral("已脱敏合并 %1 条 L4 方言改写规则。")).arg(importedCount));
    });

    connect(kbExportBtn, &QToolButton::clicked, &dlg, [&] {
        const QString path = QFileDialog::getSaveFileName(
            &dlg, QStringLiteral("导出 L4 方言知识库 JSON"),
            quesail::ui::defaultSaveFilePath(&dlg, QStringLiteral("migration_kb.json")),
            QStringLiteral("JSON 文件 (*.json)"));
        if (path.isEmpty())
            return;
        QString err;
        if (!quesail::exportMigrationKnowledgeBaseToFile(path, knowledgeBase_, &err)) {
            quesail::ui::MessageDialog::warning(&dlg, QStringLiteral("导出知识库失败"), err);
            return;
        }
        quesail::ui::MessageDialog::information(
            &dlg, QStringLiteral("导出知识库成功"),
            quesail::trText(QStringLiteral("L4 方言知识库已脱敏导出至：\n%1")).arg(path));
    });

    auto *footer = new QDialogButtonBox(QDialogButtonBox::Close, &dlg);
    footer->button(QDialogButtonBox::Close)->setText(QStringLiteral("关闭"));
    connect(footer, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    connect(footer, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    root->addWidget(footer);

    dlg.exec();

    if (mutated) {
        refreshDisplay();
        updateActionStates();
        emit memoryEdited(memory_);
    }
    if (kbMutated) {
        refreshDisplay();
        emit knowledgeBaseEdited(knowledgeBase_);
    }
}
