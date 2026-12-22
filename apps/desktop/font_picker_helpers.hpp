// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QFont>
#include <QString>
#include <QStringList>

namespace quesail::ui {

class Select;

enum class FontPickerKind {
    Ui,
    Editor
};

QStringList curatedMonospaceFontFamilies();
bool isMonospaceFontFamily(const QString &family);
QStringList availableMonospaceFontFamilies(bool forceRefresh = false);

void setActiveEditorFont(const QString &family, int sizePt);
QString currentEditorFontFamily();
int currentEditorFontSizePt();

QFont resolveEditorSqlFont(const QString &family, int size);

void populateFontSelect(Select *combo, FontPickerKind kind,
                        const QString &selectedFamily,
                        bool forceRefresh = false);

} // namespace quesail::ui
