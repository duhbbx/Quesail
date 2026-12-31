// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "quesail/trigger_metadata.hpp"
#include <QJsonObject>
#include <QWidget>

class QCheckBox;
class QGridLayout;
class QLabel;
class QSpinBox;
class QToolButton;
namespace quesail::ui {
class Button;
class Select;
class TextInput;
} // namespace quesail::ui

class TriggerHeaderBar final : public QWidget {
    Q_OBJECT
public:
    explicit TriggerHeaderBar(QWidget *parent = nullptr);

    void setContext(const quesail::ConnectionProfile &profile,
                    const quesail::SourceDefinition &definition,
                    bool existing);
    void setTriggerName(const QString &name);
    void setReadOnly(bool readOnly, const QString &reason = {});

    bool isBodyMode() const { return bodyMode_; }
    void setBodyMode(bool bodyMode);
    bool isHeaderDirty() const;
    bool isCommentEdited() const { return commentEdited_; }
    bool isActivationModeEdited() const { return activationModeEdited_; }
    bool isBodyEditable() const { return bodyEditable_; }
    QString comment() const;
    QString activationMode() const;
    QString currentBodyText() const { return lastBodyText_; }

    QString composeFullDdl(const QString &editorText) const;
    void updatePreview(const QString &editorText);

    QJsonObject sessionState() const;
    void restoreState(const QJsonObject &state);

signals:
    void headerChanged();
    void editorModeSwitched(bool bodyMode, const QString &newEditorText);

protected:
    void changeEvent(QEvent *event) override;

private:
    quesail::TriggerHeaderSpec currentSpec(const QString &bodyText) const;
    void applyCapabilitiesVisibility();
    void rebuildGridLayout();
    void updateCollapseButtonText();
    void applyThemeStyle();
    void syncControlsFromSpec(const quesail::TriggerHeaderSpec &spec);
    void onHeaderControlEdited();
    void toggleCollapsed();
    void toggleEditorMode();

    quesail::ConnectionProfile profile_;
    quesail::TriggerCapabilities caps_;
    quesail::TriggerHeaderSpec baselineSpec_;
    QString triggerName_;
    QString triggerSchema_;
    QString baselineFullSql_;
    QString lastBodyText_;
    bool existing_ = false;
    bool readOnly_ = false;
    bool collapsed_ = false;
    bool bodyMode_ = false;
    bool bodyEditable_ = false;
    bool commentEdited_ = false;
    bool activationModeEdited_ = false;
    bool syncing_ = false;
    bool applyingThemeStyle_ = false;
    QString readOnlyReason_;

    QWidget *topRow_ = nullptr;
    QWidget *formContainer_ = nullptr;
    QGridLayout *grid_ = nullptr;
    QWidget *tableEventWrap_ = nullptr;
    QWidget *dbEventWrap_ = nullptr;
    QWidget *previewRow_ = nullptr;

    quesail::ui::Button *collapseButton_ = nullptr;
    quesail::ui::Button *modeToggleButton_ = nullptr;
    QLabel *summaryLabel_ = nullptr;
    QLabel *readOnlyLabel_ = nullptr;

    QLabel *scopeLabel_ = nullptr;
    quesail::ui::Select *scopeSelect_ = nullptr;
    QLabel *tableLabel_ = nullptr;
    quesail::ui::TextInput *tableInput_ = nullptr;
    QLabel *timingLabel_ = nullptr;
    quesail::ui::Select *timingSelect_ = nullptr;

    QLabel *eventsLabel_ = nullptr;
    QCheckBox *insertCheck_ = nullptr;
    QCheckBox *updateCheck_ = nullptr;
    QCheckBox *deleteCheck_ = nullptr;
    QCheckBox *truncateCheck_ = nullptr;
    quesail::ui::Select *dbEventSelect_ = nullptr;

    QLabel *orientationLabel_ = nullptr;
    quesail::ui::Select *orientationSelect_ = nullptr;
    QLabel *positionLabel_ = nullptr;
    QSpinBox *positionSpin_ = nullptr;
    QLabel *stateLabel_ = nullptr;
    quesail::ui::Select *stateSelect_ = nullptr;
    QLabel *securityLabel_ = nullptr;
    quesail::ui::Select *securitySelect_ = nullptr;

    QLabel *commentLabel_ = nullptr;
    quesail::ui::TextInput *commentInput_ = nullptr;
    QLabel *previewLabel_ = nullptr;
};
