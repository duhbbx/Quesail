// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QFont>
#include <QObject>
#include <QString>
#include <QStringList>
#include <functional>

class QJsonObject;
class QTableView;
struct ApplicationSettings;

namespace quesail::ui {

enum class GridFontPreset { TabularSans = 0, Monospace = 1, SystemUi = 2, Custom = 3 };
enum class GridNumericAlign { Right = 0, Left = 1 };
enum class GridRowDensity { Compact = 0, Standard = 1, Comfortable = 2 };

struct ResultGridAppearance {
    GridFontPreset fontPreset = GridFontPreset::TabularSans;
    QString customFontFamily;
    int fontSize = 12;
    bool tabularNumbers = true;
    GridNumericAlign numericAlign = GridNumericAlign::Right;
    GridRowDensity rowDensity = GridRowDensity::Standard;
    bool typeColorCoding = false;
    bool highlightMatchingValues = false;
    bool showInvisibleChars = false;
    bool showColumnComments = true;
    bool freezeTransposedFieldColumns = true;
    int maxGridColumnWidth = 360;

    bool operator==(const ResultGridAppearance &o) const;
    bool operator!=(const ResultGridAppearance &o) const { return !(*this == o); }
};

QString gridFontPresetKey(GridFontPreset preset);
GridFontPreset parseGridFontPreset(const QString &key);
QString gridNumericAlignKey(GridNumericAlign align);
GridNumericAlign parseGridNumericAlign(const QString &key);
QString gridRowDensityKey(GridRowDensity density);
GridRowDensity parseGridRowDensity(const QString &key);

QStringList preferredMonospaceFamilies();
QStringList detectedSystemMonospaceFamilies();
QFont resolveResultGridFont(const ResultGridAppearance &appearance);
int resultGridRowHeightPx(const ResultGridAppearance &appearance);

bool isNumericSqlColumnType(const QString &typeName);
int computeResultCellAlignment(const QVariant &value,
                               bool columnIsNumeric,
                               bool formattedAsNonNumeric,
                               bool numericRightAligned);

ResultGridAppearance extractGridAppearance(const ApplicationSettings &s);
void applyGridAppearanceToSettings(ApplicationSettings &s, const ResultGridAppearance &a);
void loadGridAppearanceSettings(const QJsonObject &root, ApplicationSettings &s);
void writeGridAppearanceSettings(QJsonObject &obj, const ApplicationSettings &s);
void importGridAppearanceJson(const QJsonObject &obj, ApplicationSettings &target);

void applyAppearanceToResultGrid(QTableView *grid, const ResultGridAppearance &appearance);
void bindResultGridAppearance(QTableView *grid);

class ResultGridAppearanceBus final : public QObject {
    Q_OBJECT
public:
    static ResultGridAppearanceBus &instance();

    ResultGridAppearance current() const { return current_; }
    void setFromSettings(const ResultGridAppearance &appearance);
    void updateAndPersist(const ResultGridAppearance &appearance);
    void setPersistCallback(std::function<void(const ResultGridAppearance &)> cb);

signals:
    void appearanceChanged(const quesail::ui::ResultGridAppearance &appearance);

private:
    explicit ResultGridAppearanceBus(QObject *parent = nullptr) : QObject(parent) {}

    ResultGridAppearance current_;
    std::function<void(const ResultGridAppearance &)> persistCallback_;
};

} // namespace quesail::ui
