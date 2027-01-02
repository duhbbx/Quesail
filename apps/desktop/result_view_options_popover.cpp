// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "result_view_options_popover.hpp"

#include "application_settings.hpp"
#include "components.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"

#include <QButtonGroup>
#include <QComboBox>
#include <QEvent>
#include <QFontDatabase>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPointer>
#include <QScreen>
#include <QSet>
#include <QSignalBlocker>
#include <QToolButton>
#include <QVBoxLayout>

namespace quesail::ui {
namespace {

constexpr const char *kPresetTabular = "preset:tabular";
constexpr const char *kPresetMonospace = "preset:monospace";
constexpr const char *kPresetSystem = "preset:system";
constexpr const char *kCustomPrefix = "custom:";

QString fontChoiceData(const ResultGridAppearance &a) {
    if (a.fontPreset == GridFontPreset::Monospace)
        return QString::fromLatin1(kPresetMonospace);
    if (a.fontPreset == GridFontPreset::SystemUi)
        return QString::fromLatin1(kPresetSystem);
    if (a.fontPreset == GridFontPreset::Custom && !a.customFontFamily.trimmed().isEmpty())
        return QString::fromLatin1(kCustomPrefix) + a.customFontFamily.trimmed();
    return QString::fromLatin1(kPresetTabular);
}

void applyFontChoiceData(const QString &data, ResultGridAppearance &a) {
    if (data == QLatin1String(kPresetMonospace)) {
        a.fontPreset = GridFontPreset::Monospace;
    } else if (data == QLatin1String(kPresetSystem)) {
        a.fontPreset = GridFontPreset::SystemUi;
    } else if (data.startsWith(QLatin1String(kCustomPrefix))) {
        a.fontPreset = GridFontPreset::Custom;
        a.customFontFamily = data.mid(int(QLatin1String(kCustomPrefix).size())).trimmed();
    } else {
        a.fontPreset = GridFontPreset::TabularSans;
    }
}

void populateSharedFontCombo(Select *combo) {
    if (!combo)
        return;
    const QString prev = combo->currentData().toString();
    const QSignalBlocker block(combo);
    combo->clear();
    combo->addItem(quesail::trText(QStringLiteral("等宽数字（Inter，推荐）")), QString::fromLatin1(kPresetTabular));
    combo->addItem(quesail::trText(QStringLiteral("开发等宽（Monospace）")), QString::fromLatin1(kPresetMonospace));
    combo->addItem(quesail::trText(QStringLiteral("跟随界面字体")), QString::fromLatin1(kPresetSystem));

    QSet<QString> seen;
    const QStringList monos = detectedSystemMonospaceFamilies();
    for (int i = 0; i < int(monos.size()); ++i) {
        const QString &fam = monos.at(i);
        if (seen.contains(fam.toLower()))
            continue;
        seen.insert(fam.toLower());
        combo->addItem(quesail::trText(QStringLiteral("%1 [等宽]")).arg(fam),
                       QString::fromLatin1(kCustomPrefix) + fam);
    }
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    const QStringList allFams = QFontDatabase::families();
#else
    QFontDatabase fdb;
    const QStringList allFams = fdb.families();
#endif
    for (int i = 0; i < int(allFams.size()); ++i) {
        const QString &fam = allFams.at(i);
        if (fam.startsWith(QLatin1Char('.')) || seen.contains(fam.toLower()))
            continue;
        seen.insert(fam.toLower());
        combo->addItem(fam, QString::fromLatin1(kCustomPrefix) + fam);
    }
    const int idx = combo->findData(prev);
    combo->setCurrentIndex(idx >= 0 ? idx : 0);
}

QFrame *makeDivider(QWidget *parent) {
    auto *line = new QFrame(parent);
    line->setFrameShape(QFrame::HLine);
    line->setFixedHeight(1);
    line->setObjectName(QStringLiteral("resultViewDivider"));
    return line;
}

Button *makeSegmentButton(const QString &label, const QString &objName, QWidget *parent) {
    auto *btn = new Button(label, objName, parent);
    btn->setCheckable(true);
    btn->setToolButtonStyle(Qt::ToolButtonTextOnly);
    btn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    btn->setProperty("segmented", true);
    btn->setCursor(Qt::PointingHandCursor);
    return btn;
}

} // namespace

ResultViewOptionsPopover::ResultViewOptionsPopover(QWidget *parent)
    : PopupSurface(parent, Qt::Popup) {
    setObjectName(QStringLiteral("resultViewOptionsPopover"));
    setMinimumWidth(340);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(14, 12, 14, 12);
    root->setSpacing(9);

    // Header
    auto *header = new QHBoxLayout;
    header->setSpacing(8);
    titleLabel_ = new QLabel(quesail::trText(QStringLiteral("视图选项")), this);
    titleLabel_->setObjectName(QStringLiteral("resultViewOptionsTitle"));
    QFont titleFont = titleLabel_->font();
    titleFont.setBold(true);
    titleLabel_->setFont(titleFont);

    resetBtn_ = new Button(quesail::trText(QStringLiteral("恢复默认")),
                           QStringLiteral("resultViewOptionsResetBtn"), this);
    resetBtn_->setToolButtonStyle(Qt::ToolButtonTextOnly);
    resetBtn_->setCursor(Qt::PointingHandCursor);
    header->addWidget(titleLabel_);
    header->addStretch(1);
    header->addWidget(resetBtn_);
    root->addLayout(header);
    root->addWidget(makeDivider(this));

    auto *grid = new QGridLayout;
    grid->setHorizontalSpacing(10);
    grid->setVerticalSpacing(8);
    grid->setColumnStretch(1, 1);

    // Row 0: Font family
    auto *fontLabel = new QLabel(quesail::trText(QStringLiteral("表格字体")), this);
    fontSelect_ = new Select(this);
    fontSelect_->setObjectName(QStringLiteral("resultViewFontSelect"));
    fontSelect_->enableTextFilter();
    fontSelect_->setSearchMode(Select::SearchMode::Always);
    fontSelect_->setProperty("elideCurrentText", true);
    populateFontSelect();
    grid->addWidget(fontLabel, 0, 0);
    grid->addWidget(fontSelect_, 0, 1);

    // Row 1: Font size stepper
    auto *sizeLabel = new QLabel(quesail::trText(QStringLiteral("表格字号")), this);
    auto *sizeRow = new QHBoxLayout;
    sizeRow->setSpacing(6);
    fontDecBtn_ = new Button(QStringLiteral("-"), QStringLiteral("resultViewFontSizeDec"), this);
    fontDecBtn_->setToolButtonStyle(Qt::ToolButtonTextOnly);
    fontDecBtn_->setFixedWidth(30);
    fontSizeLabel_ = new QLabel(this);
    fontSizeLabel_->setObjectName(QStringLiteral("resultViewFontSizeLabel"));
    fontSizeLabel_->setAlignment(Qt::AlignCenter);
    fontSizeLabel_->setMinimumWidth(48);
    fontSizeLabel_->setProperty("i18nSkip", true);
    fontIncBtn_ = new Button(QStringLiteral("+"), QStringLiteral("resultViewFontSizeInc"), this);
    fontIncBtn_->setToolButtonStyle(Qt::ToolButtonTextOnly);
    fontIncBtn_->setFixedWidth(30);
    sizeRow->addWidget(fontDecBtn_);
    sizeRow->addWidget(fontSizeLabel_, 1);
    sizeRow->addWidget(fontIncBtn_);
    grid->addWidget(sizeLabel, 1, 0);
    grid->addLayout(sizeRow, 1, 1);

    // Row 2: Numeric column alignment
    auto *alignLabel = new QLabel(quesail::trText(QStringLiteral("数值列对齐")), this);
    auto *alignRow = new QHBoxLayout;
    alignRow->setSpacing(4);
    alignGroup_ = new QButtonGroup(this);
    alignGroup_->setExclusive(true);
    alignLeftBtn_ = makeSegmentButton(quesail::trText(QStringLiteral("左对齐")),
                                      QStringLiteral("resultViewAlignLeft"), this);
    alignRightBtn_ = makeSegmentButton(quesail::trText(QStringLiteral("右对齐")),
                                       QStringLiteral("resultViewAlignRight"), this);
    alignGroup_->addButton(alignLeftBtn_, int(GridNumericAlign::Left));
    alignGroup_->addButton(alignRightBtn_, int(GridNumericAlign::Right));
    alignRow->addWidget(alignLeftBtn_);
    alignRow->addWidget(alignRightBtn_);
    grid->addWidget(alignLabel, 2, 0);
    grid->addLayout(alignRow, 2, 1);

    // Row 3: Row density
    auto *densityLabel = new QLabel(quesail::trText(QStringLiteral("行高密度")), this);
    auto *densityRow = new QHBoxLayout;
    densityRow->setSpacing(4);
    densityGroup_ = new QButtonGroup(this);
    densityGroup_->setExclusive(true);
    densityCompactBtn_ = makeSegmentButton(quesail::trText(QStringLiteral("紧凑")),
                                           QStringLiteral("resultViewDensityCompact"), this);
    densityStandardBtn_ = makeSegmentButton(quesail::trText(QStringLiteral("标准")),
                                            QStringLiteral("resultViewDensityStandard"), this);
    densityComfortableBtn_ = makeSegmentButton(quesail::trText(QStringLiteral("宽松")),
                                               QStringLiteral("resultViewDensityComfortable"), this);
    densityGroup_->addButton(densityCompactBtn_, int(GridRowDensity::Compact));
    densityGroup_->addButton(densityStandardBtn_, int(GridRowDensity::Standard));
    densityGroup_->addButton(densityComfortableBtn_, int(GridRowDensity::Comfortable));
    densityRow->addWidget(densityCompactBtn_);
    densityRow->addWidget(densityStandardBtn_);
    densityRow->addWidget(densityComfortableBtn_);
    grid->addWidget(densityLabel, 3, 0);
    grid->addLayout(densityRow, 3, 1);

    // Row 4: Max column width
    auto *maxWidthLabel = new QLabel(quesail::trText(QStringLiteral("最大列宽")), this);
    maxColWidthSelect_ = new Select(this);
    maxColWidthSelect_->setObjectName(QStringLiteral("resultViewMaxColWidth"));
    for (int px : {240, 360, 520, 800})
        maxColWidthSelect_->addItem(QStringLiteral("%1 px").arg(px), px);
    grid->addWidget(maxWidthLabel, 4, 0);
    grid->addWidget(maxColWidthSelect_, 4, 1);

    root->addLayout(grid);
    root->addWidget(makeDivider(this));

    // Toggle options
    tabularCheck_ = new CheckBox(quesail::trText(QStringLiteral("启用等宽数字（tnum）")), this);
    tabularCheck_->setObjectName(QStringLiteral("resultViewTabularCheck"));
    typeColorCheck_ = new CheckBox(quesail::trText(QStringLiteral("数据类型着色")), this);
    typeColorCheck_->setObjectName(QStringLiteral("resultViewTypeColorCheck"));
    highlightMatchCheck_ = new CheckBox(quesail::trText(QStringLiteral("高亮相同值")), this);
    highlightMatchCheck_->setObjectName(QStringLiteral("resultViewHighlightMatchCheck"));
    invisibleCharsCheck_ = new CheckBox(quesail::trText(QStringLiteral("显示不可见字符")), this);
    invisibleCharsCheck_->setObjectName(QStringLiteral("resultViewInvisibleCharsCheck"));
    columnCommentsCheck_ = new CheckBox(quesail::trText(QStringLiteral("列头显示字段注释")), this);
    columnCommentsCheck_->setObjectName(QStringLiteral("resultViewColumnCommentsCheck"));
    freezeTransposedCheck_ = new CheckBox(quesail::trText(QStringLiteral("行转列冻结字段列")), this);
    freezeTransposedCheck_->setObjectName(QStringLiteral("resultViewFreezeTransposedCheck"));

    root->addWidget(tabularCheck_);
    root->addWidget(typeColorCheck_);
    root->addWidget(highlightMatchCheck_);
    root->addWidget(invisibleCharsCheck_);
    root->addWidget(columnCommentsCheck_);
    root->addWidget(freezeTransposedCheck_);

    connect(fontSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        applyCurrentUiToBus();
    });
    connect(fontDecBtn_, &QToolButton::clicked, this, [this] {
        if (fontSize_ > 9) {
            --fontSize_;
            updateFontSizeLabel();
            applyCurrentUiToBus();
        }
    });
    connect(fontIncBtn_, &QToolButton::clicked, this, [this] {
        if (fontSize_ < 20) {
            ++fontSize_;
            updateFontSizeLabel();
            applyCurrentUiToBus();
        }
    });
    connect(alignGroup_, &QButtonGroup::idClicked, this, [this](int) { applyCurrentUiToBus(); });
    connect(densityGroup_, &QButtonGroup::idClicked, this, [this](int) { applyCurrentUiToBus(); });
    connect(maxColWidthSelect_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        applyCurrentUiToBus();
    });
    for (CheckBox *chk : {tabularCheck_, typeColorCheck_, highlightMatchCheck_,
                          invisibleCharsCheck_, columnCommentsCheck_, freezeTransposedCheck_}) {
        connect(chk, &QCheckBox::toggled, this, [this](bool) { applyCurrentUiToBus(); });
    }
    connect(resetBtn_, &QToolButton::clicked, this, [this] {
        ResultGridAppearance defaults;
        ResultGridAppearanceBus::instance().updateAndPersist(defaults);
        syncFromCurrent();
    });

    refreshTheme();
    syncFromCurrent();
}

void ResultViewOptionsPopover::populateFontSelect() {
    populateSharedFontCombo(fontSelect_);
}

void ResultViewOptionsPopover::updateFontSizeLabel() {
    if (fontSizeLabel_)
        fontSizeLabel_->setText(QStringLiteral("%1 px").arg(fontSize_));
}

void ResultViewOptionsPopover::syncFromCurrent() {
    syncing_ = true;
    const ResultGridAppearance cur = ResultGridAppearanceBus::instance().current();
    fontSize_ = qBound(9, cur.fontSize, 20);
    updateFontSizeLabel();
    const QString key = fontChoiceData(cur);
    int fIdx = fontSelect_->findData(key);
    if (fIdx < 0 && cur.fontPreset == GridFontPreset::Custom && !cur.customFontFamily.isEmpty()) {
        fontSelect_->addItem(cur.customFontFamily, key);
        fIdx = fontSelect_->count() - 1;
    }
    fontSelect_->setCurrentIndex(fIdx >= 0 ? fIdx : 0);

    alignLeftBtn_->setChecked(cur.numericAlign == GridNumericAlign::Left);
    alignRightBtn_->setChecked(cur.numericAlign == GridNumericAlign::Right);
    densityCompactBtn_->setChecked(cur.rowDensity == GridRowDensity::Compact);
    densityStandardBtn_->setChecked(cur.rowDensity == GridRowDensity::Standard);
    densityComfortableBtn_->setChecked(cur.rowDensity == GridRowDensity::Comfortable);

    int bestWidthIdx = maxColWidthSelect_->findData(cur.maxGridColumnWidth);
    if (bestWidthIdx < 0) {
        maxColWidthSelect_->addItem(QStringLiteral("%1 px").arg(cur.maxGridColumnWidth), cur.maxGridColumnWidth);
        bestWidthIdx = maxColWidthSelect_->count() - 1;
    }
    maxColWidthSelect_->setCurrentIndex(bestWidthIdx);

    tabularCheck_->setChecked(cur.tabularNumbers);
    tabularCheck_->setEnabled(cur.fontPreset != GridFontPreset::Monospace);
    typeColorCheck_->setChecked(cur.typeColorCoding);
    highlightMatchCheck_->setChecked(cur.highlightMatchingValues);
    invisibleCharsCheck_->setChecked(cur.showInvisibleChars);
    columnCommentsCheck_->setChecked(cur.showColumnComments);
    freezeTransposedCheck_->setChecked(cur.freezeTransposedFieldColumns);
    syncing_ = false;
}

void ResultViewOptionsPopover::applyCurrentUiToBus() {
    if (syncing_)
        return;
    ResultGridAppearance next = ResultGridAppearanceBus::instance().current();
    applyFontChoiceData(fontSelect_->currentData().toString(), next);
    next.fontSize = qBound(9, fontSize_, 20);
    next.numericAlign = alignLeftBtn_->isChecked() ? GridNumericAlign::Left : GridNumericAlign::Right;
    if (densityCompactBtn_->isChecked())
        next.rowDensity = GridRowDensity::Compact;
    else if (densityComfortableBtn_->isChecked())
        next.rowDensity = GridRowDensity::Comfortable;
    else
        next.rowDensity = GridRowDensity::Standard;
    next.maxGridColumnWidth = qBound(120, maxColWidthSelect_->currentData().toInt(), 1200);
    next.tabularNumbers = tabularCheck_->isChecked();
    tabularCheck_->setEnabled(next.fontPreset != GridFontPreset::Monospace);
    next.typeColorCoding = typeColorCheck_->isChecked();
    next.highlightMatchingValues = highlightMatchCheck_->isChecked();
    next.showInvisibleChars = invisibleCharsCheck_->isChecked();
    next.showColumnComments = columnCommentsCheck_->isChecked();
    next.freezeTransposedFieldColumns = freezeTransposedCheck_->isChecked();
    ResultGridAppearanceBus::instance().updateAndPersist(next);
}

void ResultViewOptionsPopover::refreshTheme() {
    const auto &c = quesail::activeThemeSpec().colors;
    quesail::ui::applyTheme(this, quesail::activeThemeSpec());
    const auto dividers = findChildren<QFrame *>(QStringLiteral("resultViewDivider"));
    for (int i = 0; i < int(dividers.size()); ++i)
        dividers.at(i)->setStyleSheet(QStringLiteral("background:%1; border:0;").arg(c.borderSubtle));
    const QString segCss = QStringLiteral(
        "QToolButton[segmented=\"true\"] { background:%1; color:%2; border:1px solid %3; border-radius:4px; padding:4px 8px; }"
        "QToolButton[segmented=\"true\"]:hover { background:%4; }"
        "QToolButton[segmented=\"true\"]:checked { background:%5; color:%6; border:1px solid %7; }")
        .arg(c.bgSurface, c.textPrimary, c.borderSubtle, c.bgHover, c.accentSoft, c.accentText, c.accentBorder);
    for (Button *b : {alignLeftBtn_, alignRightBtn_, densityCompactBtn_, densityStandardBtn_, densityComfortableBtn_}) {
        if (b)
            b->setStyleSheet(segCss);
    }
    if (titleLabel_)
        titleLabel_->setStyleSheet(QStringLiteral("color:%1;").arg(c.textPrimary));
    if (fontSizeLabel_)
        fontSizeLabel_->setStyleSheet(QStringLiteral("color:%1; font-weight:600;").arg(c.textPrimary));
}

void ResultViewOptionsPopover::changeEvent(QEvent *event) {
    PopupSurface::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange)
        refreshTheme();
}

void ResultViewOptionsPopover::showAt(QWidget *anchor) {
    if (!anchor)
        return;
    refreshTheme();
    syncFromCurrent();
    adjustSize();
    const QSize sz = sizeHint();
    QPoint pos = anchor->mapToGlobal(QPoint(anchor->width() - sz.width(), anchor->height() + 4));
    if (QScreen *scr = anchor->screen()) {
        const QRect avail = scr->availableGeometry();
        if (pos.x() < avail.left() + 6)
            pos.setX(avail.left() + 6);
        if (pos.x() + sz.width() > avail.right() - 6)
            pos.setX(avail.right() - sz.width() - 6);
        if (pos.y() + sz.height() > avail.bottom() - 6)
            pos.setY(anchor->mapToGlobal(QPoint(0, -sz.height() - 4)).y());
    }
    move(pos);
    show();
    raise();
}

QToolButton *attachResultViewOptionsButton(QWidget *siblingInToolbar) {
    if (!siblingInToolbar)
        return nullptr;
    QWidget *parent = siblingInToolbar->parentWidget();
    if (!parent)
        return nullptr;
    if (auto *existing = parent->findChild<QToolButton *>(QStringLiteral("resultViewOptionsBtn"),
                                                          Qt::FindDirectChildrenOnly)) {
        return existing;
    }
    auto *btn = new Button(quesail::trText(QStringLiteral("视图选项")),
                           QStringLiteral("resultViewOptionsBtn"),
                           QuickActionIcon::Settings, parent);
    btn->setToolTip(quesail::trText(QStringLiteral("调整结果集字体、字号、数值对齐与显示选项")));
    btn->setCursor(Qt::PointingHandCursor);
    auto *popover = new ResultViewOptionsPopover(btn);
    QObject::connect(btn, &QToolButton::clicked, btn, [btn, popover] {
        if (popover->isVisible())
            popover->hide();
        else
            popover->showAt(btn);
    });
    if (auto *layout = qobject_cast<QHBoxLayout *>(parent->layout())) {
        const int idx = layout->indexOf(siblingInToolbar);
        if (idx >= 0)
            layout->insertWidget(idx + 1, btn);
        else
            layout->addWidget(btn);
    }
    return btn;
}

GridAppearanceSettingsControls appendGridAppearanceSettingsRows(
    QWidget *page,
    const std::function<void(const QString &, QWidget *, const QString &)> &addRow,
    const ApplicationSettings &settings) {
    GridAppearanceSettingsControls c;
    c.fontSelect = new Select(page);
    c.fontSelect->setObjectName(QStringLiteral("settingsGridFontSelect"));
    c.fontSelect->enableTextFilter();
    c.fontSelect->setSearchMode(Select::SearchMode::Always);
    populateSharedFontCombo(c.fontSelect);
    const ResultGridAppearance cur = extractGridAppearance(settings);
    const QString key = fontChoiceData(cur);
    const int fIdx = c.fontSelect->findData(key);
    c.fontSelect->setCurrentIndex(fIdx >= 0 ? fIdx : 0);
    addRow(quesail::trText(QStringLiteral("结果表格字体")), c.fontSelect,
           quesail::trText(QStringLiteral("默认使用 Inter 等宽数字，也可选开发等宽或任意系统字体。")));

    c.fontSizeSelect = new Select(page);
    c.fontSizeSelect->setObjectName(QStringLiteral("settingsGridFontSize"));
    for (int px = 9; px <= 20; ++px)
        c.fontSizeSelect->addItem(QStringLiteral("%1 px").arg(px), px);
    c.fontSizeSelect->setCurrentIndex(qMax(0, c.fontSizeSelect->findData(cur.fontSize)));
    addRow(quesail::trText(QStringLiteral("结果表格字号")), c.fontSizeSelect, QString{});

    c.tabularCheck = new CheckBox(quesail::trText(QStringLiteral("启用等宽数字（tnum）")), page);
    c.tabularCheck->setObjectName(QStringLiteral("settingsGridTabularNumbers"));
    c.tabularCheck->setChecked(cur.tabularNumbers);
    addRow(QString{}, c.tabularCheck,
           quesail::trText(QStringLiteral("开启后数字 0–9 等宽对齐，适合长整数 ID 与时间戳列。")));

    c.alignSelect = new Select(page);
    c.alignSelect->setObjectName(QStringLiteral("settingsGridNumericAlign"));
    c.alignSelect->addItem(quesail::trText(QStringLiteral("右对齐")), QStringLiteral("right"));
    c.alignSelect->addItem(quesail::trText(QStringLiteral("左对齐")), QStringLiteral("left"));
    c.alignSelect->setCurrentIndex(qMax(0, c.alignSelect->findData(gridNumericAlignKey(cur.numericAlign))));
    addRow(quesail::trText(QStringLiteral("数值列对齐")), c.alignSelect, QString{});

    c.densitySelect = new Select(page);
    c.densitySelect->setObjectName(QStringLiteral("settingsGridRowDensity"));
    c.densitySelect->addItem(quesail::trText(QStringLiteral("紧凑")), QStringLiteral("compact"));
    c.densitySelect->addItem(quesail::trText(QStringLiteral("标准")), QStringLiteral("standard"));
    c.densitySelect->addItem(quesail::trText(QStringLiteral("宽松")), QStringLiteral("comfortable"));
    c.densitySelect->setCurrentIndex(qMax(0, c.densitySelect->findData(gridRowDensityKey(cur.rowDensity))));
    addRow(quesail::trText(QStringLiteral("表格行高密度")), c.densitySelect, QString{});
    return c;
}

void applyGridAppearanceSettingsControls(
    const GridAppearanceSettingsControls &controls,
    ApplicationSettings &settings) {
    ResultGridAppearance next = extractGridAppearance(settings);
    if (controls.fontSelect)
        applyFontChoiceData(controls.fontSelect->currentData().toString(), next);
    if (controls.fontSizeSelect)
        next.fontSize = qBound(9, controls.fontSizeSelect->currentData().toInt(), 20);
    if (controls.tabularCheck)
        next.tabularNumbers = controls.tabularCheck->isChecked();
    if (controls.alignSelect)
        next.numericAlign = parseGridNumericAlign(controls.alignSelect->currentData().toString());
    if (controls.densitySelect)
        next.rowDensity = parseGridRowDensity(controls.densitySelect->currentData().toString());
    applyGridAppearanceToSettings(settings, next);
}

} // namespace quesail::ui
