// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "application_settings.hpp"
#include <functional>

class QDialog;

namespace quesail::ui {
class PreferenceForm;
}

struct AppLockSettingsSectionHandle {
    std::function<void(const ApplicationSettings &)> load;
    std::function<void(ApplicationSettings &)> commit;
};

AppLockSettingsSectionHandle buildAppLockSettingsSection(
    quesail::ui::PreferenceForm *safety,
    QDialog *dialog,
    const ApplicationSettings &settings,
    std::function<void()> onLockNowRequested = {});
