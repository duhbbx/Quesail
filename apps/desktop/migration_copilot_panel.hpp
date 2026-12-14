#pragma once

#include "quesail/migration_memory.hpp"

#include <QFrame>
#include <QString>

class QLabel;
class QPlainTextEdit;

namespace quesail::ui {
class Button;
class CheckBox;
class NumberInput;
class Select;
class TextInput;
} // namespace quesail::ui

class MigrationCopilotPanel final : public QFrame {
    Q_OBJECT

public:
    explicit MigrationCopilotPanel(QWidget *parent = nullptr);

    void setMemory(const quesail::MigrationTaskMemory &memory);
    const quesail::MigrationTaskMemory &memory() const { return memory_; }

    void setKnowledgeBase(const quesail::MigrationDialectKnowledgeBase &kb);
    const quesail::MigrationDialectKnowledgeBase &knowledgeBase() const { return knowledgeBase_; }

    int parallelAgentCount() const;
    bool adversarialCriticEnabled() const;

    void setCurrentStage(const QString &stageLabel, const QString &objectKey = {});
    void setBusy(bool busy);
    void setErrorSummary(int unresolvedErrorCount, int clusterCount);
    void appendActivityLine(const QString &line);
    void openMemoryInspector();

signals:
    void autonomyModeChanged(quesail::MigrationAiAutonomyMode mode);
    void maxAutoRetryRoundsChanged(int rounds);
    void parallelAgentCountChanged(int count);
    void adversarialCriticEnabledChanged(bool enabled);
    void allowSampleInspectChanged(bool allowed);
    void memoryEdited(const quesail::MigrationTaskMemory &updatedMemory);
    void knowledgeBaseEdited(const quesail::MigrationDialectKnowledgeBase &updatedKb);
    void questionSubmitted(const QString &question);
    void batchAutoHealRequested();
    void closeRequested();

private:
    void setupUi();
    void refreshDisplay();
    void updateActionStates();
    void submitQuestion();
    void clearConversationHistory();

    quesail::MigrationTaskMemory memory_;
    quesail::MigrationDialectKnowledgeBase knowledgeBase_;
    QString currentStageLabel_ = QStringLiteral("连接与评估");
    QString activeObjectKey_;
    bool busy_ = false;
    int unresolvedErrorCount_ = 0;
    int clusterCount_ = 0;

    QLabel *titleLabel_ = nullptr;
    QLabel *stageBadge_ = nullptr;
    QLabel *errorClusterBadge_ = nullptr;
    quesail::ui::Button *closeButton_ = nullptr;
    quesail::ui::Select *modeSelect_ = nullptr;
    quesail::ui::NumberInput *maxRoundsSpin_ = nullptr;
    quesail::ui::NumberInput *parallelAgentsSpin_ = nullptr;
    quesail::ui::CheckBox *adversarialCriticCheck_ = nullptr;
    quesail::ui::CheckBox *sampleInspectCheck_ = nullptr;
    quesail::ui::Button *memoryInspectorButton_ = nullptr;
    quesail::ui::Button *batchHealButton_ = nullptr;
    QPlainTextEdit *feedView_ = nullptr;
    quesail::ui::TextInput *questionInput_ = nullptr;
    quesail::ui::Button *sendQuestionButton_ = nullptr;
    quesail::ui::Button *clearHistoryButton_ = nullptr;
};
