#pragma once

#include "application_settings.hpp"

#include <functional>

class QDialog;

namespace quesail::ui {
class PreferenceForm;
}

struct SqlSafetySettingsSectionHandle {
    std::function<void(const ApplicationSettings &)> load;
    std::function<void(ApplicationSettings &)> commit;
};

SqlSafetySettingsSectionHandle buildSqlSafetySettingsSection(
    quesail::ui::PreferenceForm *safety,
    QDialog *dialog,
    const ApplicationSettings &settings);
