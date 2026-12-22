// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "application_settings.hpp"
#include <QString>
#include <functional>

class QCheckBox;
class QWidget;

struct AboutSettingsHooks {
    std::function<ApplicationSettings()> currentSettings;
    std::function<void(const ApplicationSettings &)> onSettingsImported;
    std::function<void(bool)> onDebugLogToggled;
    QString dataDirectory;
};

struct AboutSettingsPageHandle {
    QWidget *scrollArea = nullptr;
    QCheckBox *debugLogSwitch = nullptr;
    std::function<void()> refresh;
};

AboutSettingsPageHandle createAboutSettingsPage(const AboutSettingsHooks &hooks);
