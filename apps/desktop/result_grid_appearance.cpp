// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "result_grid_appearance.hpp"

#include "application_settings.hpp"
#include "data_pane.hpp"
#include "result_grid.hpp"
#include "result_model.hpp"
#include "table_auto_fit.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QCoreApplication>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QHeaderView>
#include <QJsonObject>
#include <QMetaType>
#include <QRegularExpression>
#include <QSet>
#include <QTableView>
#include <QVariant>
#include <stdexcept>
#include <tuple>

namespace quesail::ui {
namespace {

QStringList allInstalledFamilies() {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return QFontDatabase::families();
#else
    QFontDatabase db;
    return db.families();
#endif
}

bool isFamilyFixedPitch(const QString &family) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    return QFontDatabase::isFixedPitch(family);
#else
    QFontDatabase db;
    return db.isFixedPitch(family);
#endif
}

QString resolvePlatformCjkFallback() {
    const QString uiFam = currentUiFontFamily().trimmed();
    if (!uiFam.isEmpty())
        return uiFam;
#ifdef Q_OS_WIN
    return QStringLiteral("Microsoft YaHei UI");
#elif defined(Q_OS_MACOS)
    return QStringLiteral("PingFang SC");
#else
    return QStringLiteral("Noto Sans CJK SC");
#endif
}

QString firstInstalledFamily(const QStringList &candidates, const QStringList &installed) {
    for (int i = 0; i < int(candidates.size()); ++i) {
        const QString &cand = candidates.at(i);
        for (int j = 0; j < int(installed.size()); ++j) {
            if (installed.at(j).compare(cand, Qt::CaseInsensitive) == 0)
                return installed.at(j);
        }
    }
    return {};
}

void enableTabularDigitsIfSupported(QFont &font, bool enabled) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)
    if (enabled)
        font.setFeature(QFont::Tag("tnum"), 1);
#else
    Q_UNUSED(font);
    Q_UNUSED(enabled);
#endif
}

void setFontFamiliesCompat(QFont &font, const QStringList &families) {
    if (families.isEmpty())
        return;
#if QT_VERSION >= QT_VERSION_CHECK(5, 13, 0)
    font.setFamilies(families);
#else
    font.setFamily(families.first());
#endif
}

bool isValidGridFontFamily(const QString &family) {
    const QString trimmed = family.trimmed();
    if (trimmed.isEmpty())
        return true;
    return trimmed.size() <= 128 &&
           !trimmed.contains(QLatin1Char('\n')) &&
           !trimmed.contains(QLatin1Char('\r')) &&
           !trimmed.contains(QChar::Null);
}

QString normalizedBaseTypeName(const QString &raw) {
    QString s = raw.trimmed().toUpper();
    if (s.isEmpty())
        return {};
    const int paren = s.indexOf(QLatin1Char('('));
    if (paren >= 0)
        s = s.left(paren).trimmed();
    const int angle = s.indexOf(QLatin1Char('<'));
    if (angle >= 0)
        s = s.left(angle).trimmed();
    static const QRegularExpression kWs(QStringLiteral("\\s+"));
    const QStringList parts = s.split(kWs, Qt::SkipEmptyParts);
    for (int i = 0; i < int(parts.size()); ++i) {
        const QString &tok = parts.at(i);
        if (tok == QLatin1String("UNSIGNED") || tok == QLatin1String("SIGNED") ||
            tok == QLatin1String("ZEROFILL") || tok == QLatin1String("NULLABLE") ||
            tok == QLatin1String("NOT") || tok == QLatin1String("NULL")) {
            continue;
        }
        return tok;
    }
    return s;
}

} // namespace

bool ResultGridAppearance::operator==(const ResultGridAppearance &o) const {
    return std::tie(fontPreset, customFontFamily, fontSize, tabularNumbers,
                    numericAlign, rowDensity, typeColorCoding, highlightMatchingValues,
                    showInvisibleChars, showColumnComments, freezeTransposedFieldColumns,
                    maxGridColumnWidth) ==
           std::tie(o.fontPreset, o.customFontFamily, o.fontSize, o.tabularNumbers,
                    o.numericAlign, o.rowDensity, o.typeColorCoding, o.highlightMatchingValues,
                    o.showInvisibleChars, o.showColumnComments, o.freezeTransposedFieldColumns,
                    o.maxGridColumnWidth);
}

QString gridFontPresetKey(GridFontPreset preset) {
    switch (preset) {
    case GridFontPreset::Monospace: return QStringLiteral("monospace");
    case GridFontPreset::SystemUi: return QStringLiteral("system");
    case GridFontPreset::Custom: return QStringLiteral("custom");
    case GridFontPreset::TabularSans:
    default: return QStringLiteral("tabular");
    }
}

GridFontPreset parseGridFontPreset(const QString &key) {
    const QString k = key.trimmed().toLower();
    if (k == QLatin1String("monospace") || k == QLatin1String("mono"))
        return GridFontPreset::Monospace;
    if (k == QLatin1String("system") || k == QLatin1String("ui"))
        return GridFontPreset::SystemUi;
    if (k == QLatin1String("custom"))
        return GridFontPreset::Custom;
    return GridFontPreset::TabularSans;
}

QString gridNumericAlignKey(GridNumericAlign align) {
    return align == GridNumericAlign::Left ? QStringLiteral("left") : QStringLiteral("right");
}

GridNumericAlign parseGridNumericAlign(const QString &key) {
    return key.trimmed().compare(QLatin1String("left"), Qt::CaseInsensitive) == 0
        ? GridNumericAlign::Left
        : GridNumericAlign::Right;
}

QString gridRowDensityKey(GridRowDensity density) {
    switch (density) {
    case GridRowDensity::Compact: return QStringLiteral("compact");
    case GridRowDensity::Comfortable: return QStringLiteral("comfortable");
    case GridRowDensity::Standard:
    default: return QStringLiteral("standard");
    }
}

GridRowDensity parseGridRowDensity(const QString &key) {
    const QString k = key.trimmed().toLower();
    if (k == QLatin1String("compact"))
        return GridRowDensity::Compact;
    if (k == QLatin1String("comfortable") || k == QLatin1String("relaxed"))
        return GridRowDensity::Comfortable;
    return GridRowDensity::Standard;
}

QStringList preferredMonospaceFamilies() {
#ifdef Q_OS_MACOS
    return QStringList{
        QStringLiteral("JetBrains Mono"),
        QStringLiteral("SF Mono"),
        QStringLiteral("Menlo"),
        QStringLiteral("Monaco"),
        QStringLiteral("Courier New")
    };
#elif defined(Q_OS_WIN)
    return QStringList{
        QStringLiteral("JetBrains Mono"),
        QStringLiteral("Cascadia Mono"),
        QStringLiteral("Consolas"),
        QStringLiteral("Courier New")
    };
#else
    return QStringList{
        QStringLiteral("JetBrains Mono"),
        QStringLiteral("Fira Code"),
        QStringLiteral("Ubuntu Mono"),
        QStringLiteral("DejaVu Sans Mono"),
        QStringLiteral("Liberation Mono")
    };
#endif
}

QStringList detectedSystemMonospaceFamilies() {
    const QStringList installed = allInstalledFamilies();
    QStringList out;
    QSet<QString> seen;
    const QStringList preferred = preferredMonospaceFamilies();
    for (int i = 0; i < int(preferred.size()); ++i) {
        const QString found = firstInstalledFamily(QStringList{preferred.at(i)}, installed);
        if (!found.isEmpty() && !seen.contains(found.toLower())) {
            out.push_back(found);
            seen.insert(found.toLower());
        }
    }
    for (int i = 0; i < int(installed.size()); ++i) {
        const QString &fam = installed.at(i);
        if (seen.contains(fam.toLower()))
            continue;
        if (isFamilyFixedPitch(fam)) {
            out.push_back(fam);
            seen.insert(fam.toLower());
        }
    }
    return out;
}

QFont resolveResultGridFont(const ResultGridAppearance &appearance) {
    registerBundledAndCustomUiFonts();
    const QStringList installed = allInstalledFamilies();
    const QString cjkFallback = resolvePlatformCjkFallback();
    const auto resolveMonoFallback = [&installed]() -> QString {
        const QString hit = firstInstalledFamily(preferredMonospaceFamilies(), installed);
        if (!hit.isEmpty())
            return hit;
        return QFontDatabase::systemFont(QFontDatabase::FixedFont).family();
    };

    QFont font;
    if (auto *app = qobject_cast<QApplication *>(QCoreApplication::instance()))
        font = app->font();

    switch (appearance.fontPreset) {
    case GridFontPreset::TabularSans: {
#if QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)
        const QString inter = firstInstalledFamily(QStringList{QStringLiteral("Inter")}, installed);
        if (!inter.isEmpty()) {
            setFontFamiliesCompat(font, QStringList{inter, cjkFallback});
            enableTabularDigitsIfSupported(font, appearance.tabularNumbers);
        } else {
            setFontFamiliesCompat(font, QStringList{resolveMonoFallback(), cjkFallback});
        }
#else
        setFontFamiliesCompat(font, QStringList{resolveMonoFallback(), cjkFallback});
#endif
        break;
    }
    case GridFontPreset::Monospace: {
        setFontFamiliesCompat(font, QStringList{resolveMonoFallback(), cjkFallback});
        break;
    }
    case GridFontPreset::SystemUi: {
        enableTabularDigitsIfSupported(font, appearance.tabularNumbers);
        break;
    }
    case GridFontPreset::Custom: {
        const QString fam = appearance.customFontFamily.trimmed();
        if (!fam.isEmpty()) {
            setFontFamiliesCompat(font, QStringList{fam, cjkFallback});
            enableTabularDigitsIfSupported(font, appearance.tabularNumbers);
        } else {
            setFontFamiliesCompat(font, QStringList{resolveMonoFallback(), cjkFallback});
        }
        break;
    }
    }
    font.setPixelSize(qBound(9, appearance.fontSize, 20));
    return font;
}

int resultGridRowHeightPx(const ResultGridAppearance &appearance) {
    const QFontMetrics fm(resolveResultGridFont(appearance));
    int pad = 10;
    if (appearance.rowDensity == GridRowDensity::Compact)
        pad = 6;
    else if (appearance.rowDensity == GridRowDensity::Comfortable)
        pad = 14;
    return qMax(22, fm.height() + pad);
}

bool isNumericSqlColumnType(const QString &typeName) {
    const QString base = normalizedBaseTypeName(typeName);
    if (base.isEmpty())
        return false;
    static const QSet<QString> kExact = {
        QStringLiteral("INT"),       QStringLiteral("INTEGER"),   QStringLiteral("BIGINT"),
        QStringLiteral("SMALLINT"),  QStringLiteral("TINYINT"),   QStringLiteral("MEDIUMINT"),
        QStringLiteral("HUGEINT"),   QStringLiteral("INT1"),      QStringLiteral("INT2"),
        QStringLiteral("INT4"),      QStringLiteral("INT8"),      QStringLiteral("INT16"),
        QStringLiteral("INT32"),     QStringLiteral("INT64"),     QStringLiteral("INT128"),
        QStringLiteral("UINT8"),     QStringLiteral("UINT16"),    QStringLiteral("UINT32"),
        QStringLiteral("UINT64"),    QStringLiteral("UINT128"),   QStringLiteral("UHUGEINT"),
        QStringLiteral("DECIMAL"),   QStringLiteral("DEC"),       QStringLiteral("NUMERIC"),
        QStringLiteral("NUMBER"),    QStringLiteral("BIGNUMERIC"),QStringLiteral("FIXED"),
        QStringLiteral("FLOAT"),     QStringLiteral("FLOAT4"),    QStringLiteral("FLOAT8"),
        QStringLiteral("FLOAT32"),   QStringLiteral("FLOAT64"),   QStringLiteral("DOUBLE"),
        QStringLiteral("REAL"),      QStringLiteral("MONEY"),     QStringLiteral("SMALLMONEY"),
        QStringLiteral("SERIAL"),    QStringLiteral("BIGSERIAL"), QStringLiteral("SMALLSERIAL"),
        QStringLiteral("LONG"),      QStringLiteral("SHORT"),     QStringLiteral("BYTE"),
        QStringLiteral("BINARY_FLOAT"), QStringLiteral("BINARY_DOUBLE"),
        QStringLiteral("DECIMAL32"), QStringLiteral("DECIMAL64"), QStringLiteral("DECIMAL128"),
        QStringLiteral("DECIMAL256"),QStringLiteral("VARINT")
    };
    return kExact.contains(base);
}

int computeResultCellAlignment(const QVariant &value,
                               bool columnIsNumeric,
                               bool formattedAsNonNumeric,
                               bool numericRightAligned) {
    if (!value.isValid() || value.isNull() || !numericRightAligned || formattedAsNonNumeric)
        return int(Qt::AlignLeft | Qt::AlignVCenter);
    const int t = value.userType();
    const bool baseNumeric = (t == QMetaType::Int || t == QMetaType::UInt ||
                              t == QMetaType::LongLong || t == QMetaType::ULongLong ||
                              t == QMetaType::Double || t == QMetaType::Float);
    return int(((baseNumeric || columnIsNumeric) ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter);
}

ResultGridAppearance extractGridAppearance(const ApplicationSettings &s) {
    ResultGridAppearance a;
    a.fontPreset = parseGridFontPreset(s.gridFontPreset);
    a.customFontFamily = s.gridFontFamily.trimmed();
    a.fontSize = qBound(9, s.gridFontSize, 20);
    a.tabularNumbers = s.gridTabularNumbers;
    a.numericAlign = parseGridNumericAlign(s.gridNumericAlign);
    a.rowDensity = parseGridRowDensity(s.gridRowDensity);
    a.typeColorCoding = s.gridTypeColorCoding;
    a.highlightMatchingValues = s.gridHighlightMatchingValues;
    a.showInvisibleChars = s.gridShowInvisibleChars;
    a.showColumnComments = s.showGridColumnComments;
    a.freezeTransposedFieldColumns = s.freezeTransposedFieldColumns;
    a.maxGridColumnWidth = qBound(120, s.maxGridColumnWidth, 1200);
    return a;
}

void applyGridAppearanceToSettings(ApplicationSettings &s, const ResultGridAppearance &a) {
    s.gridFontPreset = gridFontPresetKey(a.fontPreset);
    s.gridFontFamily = a.customFontFamily.trimmed();
    s.gridFontSize = qBound(9, a.fontSize, 20);
    s.gridTabularNumbers = a.tabularNumbers;
    s.gridNumericAlign = gridNumericAlignKey(a.numericAlign);
    s.gridRowDensity = gridRowDensityKey(a.rowDensity);
    s.gridTypeColorCoding = a.typeColorCoding;
    s.gridHighlightMatchingValues = a.highlightMatchingValues;
    s.gridShowInvisibleChars = a.showInvisibleChars;
    s.showGridColumnComments = a.showColumnComments;
    s.freezeTransposedFieldColumns = a.freezeTransposedFieldColumns;
    s.maxGridColumnWidth = qBound(120, a.maxGridColumnWidth, 1200);
}

void loadGridAppearanceSettings(const QJsonObject &root, ApplicationSettings &s) {
    const auto gf = root.value(QStringLiteral("gridFontFamily"));
    if (!gf.isUndefined() && (!gf.isString() || !isValidGridFontFamily(gf.toString())))
        throw std::runtime_error("结果网格字体设置无效");
    s.gridFontFamily = gf.toString().trimmed();
    s.gridFontSize = qBound(8, root.value(QStringLiteral("gridFontSize")).toInt(12), 24);
    s.gridFontPreset = gridFontPresetKey(parseGridFontPreset(
        root.value(QStringLiteral("gridFontPreset")).toString(QStringLiteral("tabular"))));
    s.gridTabularNumbers = root.value(QStringLiteral("gridTabularNumbers")).toBool(true);
    s.gridNumericAlign = gridNumericAlignKey(parseGridNumericAlign(
        root.value(QStringLiteral("gridNumericAlign")).toString(QStringLiteral("right"))));
    s.gridRowDensity = gridRowDensityKey(parseGridRowDensity(
        root.value(QStringLiteral("gridRowDensity")).toString(QStringLiteral("standard"))));
    s.gridHighlightMatchingValues = root.value(QStringLiteral("gridHighlightMatchingValues")).toBool(false);
    s.gridShowInvisibleChars = root.value(QStringLiteral("gridShowInvisibleChars")).toBool(false);
}

void writeGridAppearanceSettings(QJsonObject &obj, const ApplicationSettings &s) {
    obj.insert(QStringLiteral("gridFontFamily"), s.gridFontFamily.trimmed());
    obj.insert(QStringLiteral("gridFontSize"), qBound(8, s.gridFontSize, 24));
    obj.insert(QStringLiteral("gridFontPreset"), gridFontPresetKey(parseGridFontPreset(s.gridFontPreset)));
    obj.insert(QStringLiteral("gridTabularNumbers"), s.gridTabularNumbers);
    obj.insert(QStringLiteral("gridNumericAlign"), gridNumericAlignKey(parseGridNumericAlign(s.gridNumericAlign)));
    obj.insert(QStringLiteral("gridRowDensity"), gridRowDensityKey(parseGridRowDensity(s.gridRowDensity)));
    obj.insert(QStringLiteral("gridHighlightMatchingValues"), s.gridHighlightMatchingValues);
    obj.insert(QStringLiteral("gridShowInvisibleChars"), s.gridShowInvisibleChars);
}

void importGridAppearanceJson(const QJsonObject &obj, ApplicationSettings &target) {
    if (obj.contains(QStringLiteral("gridFontFamily"))) {
        const QString gf = obj.value(QStringLiteral("gridFontFamily")).toString().trimmed();
        if (isValidGridFontFamily(gf))
            target.gridFontFamily = gf;
    }
    if (obj.contains(QStringLiteral("gridFontSize")))
        target.gridFontSize = qBound(8, obj.value(QStringLiteral("gridFontSize")).toInt(target.gridFontSize), 24);
    if (obj.contains(QStringLiteral("gridFontPreset")))
        target.gridFontPreset = gridFontPresetKey(parseGridFontPreset(obj.value(QStringLiteral("gridFontPreset")).toString()));
    if (obj.contains(QStringLiteral("gridTabularNumbers")))
        target.gridTabularNumbers = obj.value(QStringLiteral("gridTabularNumbers")).toBool(target.gridTabularNumbers);
    if (obj.contains(QStringLiteral("gridNumericAlign")))
        target.gridNumericAlign = gridNumericAlignKey(parseGridNumericAlign(obj.value(QStringLiteral("gridNumericAlign")).toString()));
    if (obj.contains(QStringLiteral("gridRowDensity")))
        target.gridRowDensity = gridRowDensityKey(parseGridRowDensity(obj.value(QStringLiteral("gridRowDensity")).toString()));
    if (obj.contains(QStringLiteral("gridHighlightMatchingValues")))
        target.gridHighlightMatchingValues = obj.value(QStringLiteral("gridHighlightMatchingValues")).toBool(target.gridHighlightMatchingValues);
    if (obj.contains(QStringLiteral("gridShowInvisibleChars")))
        target.gridShowInvisibleChars = obj.value(QStringLiteral("gridShowInvisibleChars")).toBool(target.gridShowInvisibleChars);
}

void applyAppearanceToResultGrid(QTableView *grid, const ResultGridAppearance &appearance) {
    if (!grid)
        return;
    const QFont font = resolveResultGridFont(appearance);
    grid->setFont(font);
    if (auto *vh = grid->verticalHeader())
        vh->setDefaultSectionSize(resultGridRowHeightPx(appearance));
    const bool rightAlign = (appearance.numericAlign == GridNumericAlign::Right);
    if (auto *rm = dynamic_cast<ResultModel *>(grid->model())) {
        rm->setNumericRightAligned(rightAlign);
        rm->setTypeColorCodingEnabled(appearance.typeColorCoding);
        rm->setHighlightMatchingValues(appearance.highlightMatchingValues);
        rm->setShowInvisibleChars(appearance.showInvisibleChars);
        rm->setShowColumnComments(appearance.showColumnComments);
    } else if (auto *dm = dynamic_cast<DataGridModel *>(grid->model())) {
        dm->setNumericRightAligned(rightAlign);
        dm->setTypeColorCodingEnabled(appearance.typeColorCoding);
        dm->setHighlightMatchingValues(appearance.highlightMatchingValues);
        dm->setShowInvisibleChars(appearance.showInvisibleChars);
        dm->setShowColumnComments(appearance.showColumnComments);
    }
    if (grid->model() && grid->model()->columnCount() > 0)
        autoFitGridColumns(grid, appearance.maxGridColumnWidth);
    if (grid->viewport())
        grid->viewport()->update();
}

void bindResultGridAppearance(QTableView *grid) {
    if (!grid)
        return;
    auto &bus = ResultGridAppearanceBus::instance();
    applyAppearanceToResultGrid(grid, bus.current());
    if (grid->property("_quesailGridAppearanceBound").toBool())
        return;
    grid->setProperty("_quesailGridAppearanceBound", true);
    QObject::connect(&bus, &ResultGridAppearanceBus::appearanceChanged, grid,
                     [grid](const ResultGridAppearance &appearance) {
                         applyAppearanceToResultGrid(grid, appearance);
                     });
}

ResultGridAppearanceBus &ResultGridAppearanceBus::instance() {
    static ResultGridAppearanceBus bus;
    return bus;
}

void ResultGridAppearanceBus::setFromSettings(const ResultGridAppearance &appearance) {
    if (current_ == appearance)
        return;
    current_ = appearance;
    emit appearanceChanged(current_);
}

void ResultGridAppearanceBus::updateAndPersist(const ResultGridAppearance &appearance) {
    if (current_ == appearance)
        return;
    current_ = appearance;
    emit appearanceChanged(current_);
    if (persistCallback_)
        persistCallback_(current_);
}

void ResultGridAppearanceBus::setPersistCallback(std::function<void(const ResultGridAppearance &)> cb) {
    persistCallback_ = std::move(cb);
}

} // namespace quesail::ui
