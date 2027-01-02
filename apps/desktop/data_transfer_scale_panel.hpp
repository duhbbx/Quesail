// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/migration_scale.hpp"

#include <QFrame>

class QLabel;
class QWidget;

namespace quesail::ui {
class CheckBox;
class NumberInput;
class PushButton;
class Select;
class TextInput;
} // namespace quesail::ui

namespace quesail::desktop {

class DataTransferScalePanel : public QFrame {
    Q_OBJECT
public:
    explicit DataTransferScalePanel(QWidget *parent = nullptr);

    quesail::ScaleMigrationOptions options() const;
    void setOptions(const quesail::ScaleMigrationOptions &opts);
    void setEditable(bool editable);
    void updateCutoverStatus(const QString &statusText, qint64 lagMs, bool ready);

signals:
    void optionsChanged();
    void cutoverRequested();

private:
    void syncConditionalVisibility();

    quesail::ui::Select *availabilitySelect_ = nullptr;
    quesail::ui::Select *topologySelect_ = nullptr;
    quesail::ui::Select *writeTierSelect_ = nullptr;
    quesail::ui::Select *verifyModeSelect_ = nullptr;
    quesail::ui::Select *rowCountModeSelect_ = nullptr;
    quesail::ui::NumberInput *chunkRowsInput_ = nullptr;
    quesail::ui::NumberInput *maxChunksInput_ = nullptr;
    quesail::ui::CheckBox *enableScaleCheck_ = nullptr;
    quesail::ui::CheckBox *truncateFastCheck_ = nullptr;
    quesail::ui::CheckBox *walCheckpointCheck_ = nullptr;
    quesail::ui::CheckBox *adaptiveGuardCheck_ = nullptr;

    QWidget *cdcRow_ = nullptr;
    quesail::ui::Select *cdcEngineSelect_ = nullptr;
    quesail::ui::TextInput *watermarkColInput_ = nullptr;
    quesail::ui::NumberInput *replayParallelInput_ = nullptr;
    quesail::ui::CheckBox *autoAdvanceSeqCheck_ = nullptr;
    quesail::ui::CheckBox *reverseSyncCheck_ = nullptr;
    QLabel *cutoverStatusLabel_ = nullptr;
    quesail::ui::PushButton *cutoverButton_ = nullptr;

    QWidget *distributedRow_ = nullptr;
    quesail::ui::TextInput *coordinatorUrlInput_ = nullptr;
    quesail::ui::TextInput *zoneIdInput_ = nullptr;

    QWidget *objectStageRow_ = nullptr;
    quesail::ui::TextInput *bucketInput_ = nullptr;
    quesail::ui::TextInput *prefixInput_ = nullptr;
    quesail::ui::Select *stageFormatSelect_ = nullptr;
};

} // namespace quesail::desktop
