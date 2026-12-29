// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "application_settings.hpp"

#include <functional>

class QCheckBox;
class QDialog;

namespace quesail::ui {
class PreferenceForm;
class PreferenceSwitch;
}

struct EditorBehaviorSettingsSectionHandle {
    std::function<void(const ApplicationSettings &)> load;
    std::function<void(ApplicationSettings &)> commit;
};

EditorBehaviorSettingsSectionHandle buildEditorBehaviorSettingsSection(
    quesail::ui::PreferenceForm *editor,
    QDialog *dialog,
    const ApplicationSettings &settings,
    quesail::ui::PreferenceSwitch *minimalQuotingSwitch,
    QCheckBox *formatOnSaveCheck);
