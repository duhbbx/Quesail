// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/schema_registry.hpp"
#include "quesail/types.hpp"
#include "workspace_pane.hpp"

#include <QStringList>
#include <QVector>

class QEvent;
class QFrame;
class QLabel;
class QPlainTextEdit;
class QTableWidget;
class QTabWidget;

namespace quesail::ui {
class Button;
class Select;
class SingleLineStatusLabel;
class TextInput;
} // namespace quesail::ui

class SchemaRegistryPane final : public WorkspacePane {
    Q_OBJECT

public:
    explicit SchemaRegistryPane(const quesail::ConnectionProfile &profile,
                                QWidget *parent = nullptr);
    ~SchemaRegistryPane() override = default;

    void refreshSubjects();
    QJsonObject sessionState() const override;

protected:
    void changeEvent(QEvent *event) override;

private:
    enum class CompatBannerState {
        Idle,
        Compatible,
        Incompatible,
        Error
    };

    void setupUi();
    void applyTheme();
    void applySubjectFilter();
    void updateActionStates();
    void setStatusMessage(const QString &message, const QString &tone = {});
    void setCompatibilityBadge(const QString &level);
    void setCompatBanner(CompatBannerState state, const QString &text, const QStringList &details = {});

    void onSubjectSelectionChanged();
    void loadSubjectMetadata(const QString &subject, int preferredVersion = 0);
    void loadSelectedVersion();
    void loadCompareDiff();
    void renderDiffLines();
    void formatSchemaEditor();
    void registerNewVersion();
    void deleteCurrentVersion();
    void runCompatibilityCheck();

    quesail::ConnectionProfile profile_;
    QStringList allSubjects_;
    QString activeSubject_;
    QVector<int> activeVersions_;
    int activeVersion_ = 0;
    int compareVersion_ = 0;
    quesail::SchemaVersionRecord currentRecord_;
    quesail::SchemaVersionRecord compareRecord_;
    QVector<quesail::SchemaDiffLine> cachedDiffLines_;
    CompatBannerState compatBannerState_ = CompatBannerState::Idle;
    bool busy_ = false;
    bool populatingSelectors_ = false;

    quint64 subjectsGeneration_ = 0;
    quint64 versionsGeneration_ = 0;
    quint64 schemaGeneration_ = 0;
    quint64 diffGeneration_ = 0;

    // Left sidebar
    quesail::ui::TextInput *subjectSearchInput_ = nullptr;
    quesail::ui::Button *refreshBtn_ = nullptr;
    QLabel *subjectCountLabel_ = nullptr;
    QTableWidget *subjectTable_ = nullptr;

    // Right header
    QFrame *headerCard_ = nullptr;
    QLabel *subjectTitleLabel_ = nullptr;
    QLabel *compatLevelBadge_ = nullptr;
    quesail::ui::Select *versionSelect_ = nullptr;
    quesail::ui::Select *compareSelect_ = nullptr;
    quesail::ui::Button *deleteVersionBtn_ = nullptr;

    // Tabs
    QTabWidget *tabs_ = nullptr;

    // Tab 1: Schema 定义
    quesail::ui::Select *schemaTypeSelect_ = nullptr;
    QLabel *schemaIdLabel_ = nullptr;
    quesail::ui::Button *formatBtn_ = nullptr;
    quesail::ui::Button *registerBtn_ = nullptr;
    QPlainTextEdit *schemaEditor_ = nullptr;

    // Tab 2: 版本对比
    QLabel *diffSummaryLabel_ = nullptr;
    QPlainTextEdit *diffView_ = nullptr;

    // Tab 3: 兼容性检测
    quesail::ui::Select *compatTargetSelect_ = nullptr;
    quesail::ui::Button *checkCompatBtn_ = nullptr;
    QFrame *compatBanner_ = nullptr;
    QLabel *compatBannerLabel_ = nullptr;
    QPlainTextEdit *compatEditor_ = nullptr;
    QPlainTextEdit *compatDetailsView_ = nullptr;

    // Status bar
    quesail::ui::SingleLineStatusLabel *statusLabel_ = nullptr;
};
