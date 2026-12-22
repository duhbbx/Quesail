#pragma once

#include "components.hpp"
#include <QHBoxLayout>
#include <QHash>
#include <QScrollArea>
#include <QSplitter>
#include <QVBoxLayout>

namespace quesail::ui {

class PreferenceSwitch final : public CheckBox {
public:
    explicit PreferenceSwitch(const QString& title = {}) {
        setText(title);
        setCursor(Qt::PointingHandCursor);
        setFixedSize(38, 24);
    }

protected:
    bool hitButton(const QPoint& point) const override { return rect().contains(point); }

    void paintEvent(QPaintEvent*) override {
        const auto &c = quesail::activeThemeSpec().colors;
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const QRectF track(2, 3, 34, 18);
        if (hasFocus()) {
            painter.setBrush(Qt::NoBrush);
            painter.setPen(QPen(QColor(c.borderFocus), 1.5));
            painter.drawRoundedRect(track.adjusted(-1.5, -1.5, 1.5, 1.5), 11, 11);
        }
        painter.setPen(Qt::NoPen);
        painter.setBrush(isChecked() ? QColor(isEnabled() ? c.accent : c.accentDisabledBg)
                                     : QColor(isEnabled() ? c.border : c.bgDisabled));
        painter.drawRoundedRect(track, 9, 9);
        painter.setBrush(Qt::white);
        painter.drawEllipse(QRectF(isChecked() ? 20 : 4, 5, 14, 14));
    }
};

class PreferenceForm final : public QVBoxLayout {
public:
    explicit PreferenceForm(QWidget* parent) : QVBoxLayout(parent) {
        setContentsMargins(2, 3, 10, 10);
        setSpacing(10);
        addStretch();
    }

    void section(const QString& title = {}) {
        if (!title.isEmpty()) {
            auto* heading = new QLabel(title);
            heading->setObjectName("preferenceSection");
            append(heading);
        }
        auto* group = new QFrame;
        group->setObjectName("preferenceGroup");
        rows_ = new QVBoxLayout(group);
        rows_->setContentsMargins(0, 0, 0, 0);
        rows_->setSpacing(0);
        append(group);
    }

    void addRow(const QString& title, QWidget* field, const QString& detail = {}, bool wide = false) {
        if (!rows_) section();
        auto* row = new QWidget;
        row->setObjectName(rows_->count() ? "preferenceNextRow" : "preferenceFirstRow");
        row->setAttribute(Qt::WA_StyledBackground);
        row->setProperty("preferenceTitle", title);
        row->setProperty("preferenceDetail", detail);
        auto* layout = wide ? static_cast<QBoxLayout*>(new QVBoxLayout(row))
                            : static_cast<QBoxLayout*>(new QHBoxLayout(row));
        layout->setContentsMargins(13, 8, 13, 8);
        layout->setSpacing(wide ? 7 : 16);
        auto* titleText = new QLabel(title);
        titleText->setObjectName("preferenceLabel");
        titleText->setWordWrap(true);
        titleText->setBuddy(field);
        if (field->accessibleName().isEmpty())
            field->setAccessibleName(title);
        const QString tip = !field->toolTip().isEmpty() ? field->toolTip() : detail;
        if (!tip.isEmpty()) {
            row->setToolTip(tip);
            titleText->setToolTip(tip);
            if (field->toolTip().isEmpty())
                field->setToolTip(tip);
        }
        if (auto* toggle = qobject_cast<QCheckBox*>(field))
            toggle->setText({});
        if (detail.isEmpty()) {
            layout->addWidget(titleText, wide ? 0 : 1);
        } else {
            auto* textLayout = new QVBoxLayout;
            textLayout->setSpacing(3);
            textLayout->addWidget(titleText);
            auto* help = new QLabel(detail);
            help->setObjectName("preferenceHelp");
            help->setWordWrap(true);
            textLayout->addWidget(help);
            layout->addLayout(textLayout, wide ? 0 : 1);
        }
        if (qobject_cast<QAbstractSpinBox*>(field)) {
            field->setFixedWidth(qobject_cast<QDoubleSpinBox*>(field) ? 128 : 112);
        } else if (qobject_cast<QComboBox*>(field)) {
            field->setMinimumWidth(144);
            field->setMaximumWidth(220);
        }
        layout->addWidget(field, 0, wide ? Qt::Alignment{} : Qt::AlignVCenter);
        rows_->addWidget(row);
        row->setFocusProxy(field);
    }

    void addRow(QCheckBox* toggle, const QString& detail = {}) { addRow(toggle->text(), toggle, detail); }

    void addNote(QLabel* note) {
        note->setObjectName("preferenceHelp");
        note->setWordWrap(true);
        append(note);
        rows_ = nullptr;
    }

private:
    void append(QWidget* widget) { insertWidget(count() - 1, widget); }
    QVBoxLayout* rows_ = nullptr;
};

inline QScrollArea* preferenceScroll(QWidget* content) {
    auto* scroll = new QScrollArea;
    scroll->setObjectName("preferenceScroll");
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setWidget(content);
    return scroll;
}

class PreferencePreviewSplit final : public QSplitter {
public:
    PreferencePreviewSplit() : QSplitter(Qt::Vertical) {
        setObjectName("preferencePreviewSplit");
        setChildrenCollapsible(false);
        setHandleWidth(10);
    }

protected:
    void resizeEvent(QResizeEvent* event) override {
        const auto orientation = event->size().width() >= 790 ? Qt::Horizontal : Qt::Vertical;
        if (orientation != this->orientation()) {
            setOrientation(orientation);
            setSizes(orientation == Qt::Horizontal ? QList<int>{465, 385} : QList<int>{310, 215});
        }
        QSplitter::resizeEvent(event);
    }
};

inline void applyPreferencesTheme(QDialog& dialog) {
    const auto spec = quesail::activeThemeSpec();
    const QString key = themeCacheKey(spec);
    applyTheme(&dialog, spec);
    if (dialog.property("_quesailPrefThemeKey").toString() == key)
        return;
    dialog.setProperty("_quesailPrefThemeKey", key);
    static QHash<QString, QString> cssCache;
    auto it = cssCache.constFind(key);
    if (it == cssCache.cend()) {
        const auto &c = spec.colors;
        const int basePx = currentUiFontSizePx();
        const QString css = QStringLiteral(R"(
        QDialog#applicationSettings, QWidget#settingsContent { background:%1; }
        QFrame#settingsSidebar { background:%2; border-right:1px solid %3; }
        QListWidget#settingsCategories { border:0; background:transparent; outline:0; }
        QListWidget#settingsCategories::item { padding:9px 9px; margin:2px 0; border:1px solid transparent; border-radius:7px; color:%4; }
        QListWidget#settingsCategories::item:hover { background:%5; }
        QListWidget#settingsCategories::item:selected { background:%6; border-color:%7; color:%8; }
        QLabel#settingsPageTitle { font-size:%18px; font-weight:650; color:%4; }
        QLineEdit#settingsSearch { background:%9; border:1px solid %3; border-radius:8px; padding:4px 10px; min-height:28px; color:%4; }
        QLineEdit#settingsSearch:focus { border-color:%10; background:%11; }
        QScrollArea#preferenceScroll, QWidget#settingsPage { background:%1; border:0; }
        QWidget#aiModelPreferences, QStackedWidget#aiSettingsStack { background:%1; }
        QLabel#preferenceSection { font-size:%19px; font-weight:650; color:%12; padding:1px 2px; }
        QLabel#preferenceLabel { font-weight:500; color:%4; }
        QLabel#preferenceHelp, QLabel#mcpEffectivePermission { font-size:%20px; color:%13; }
        QLabel#aiEmptyProfiles { background:%9; color:%13; border:1px dashed %3; border-radius:7px; padding:10px; }
        QTreeWidget#aiProfileList, QTreeWidget#mcpToolList { background:%11; border:1px solid %3; border-radius:6px; color:%4; }
        QTreeWidget#aiProfileList::item, QTreeWidget#mcpToolList::item { padding:3px 5px; }
        QTreeWidget#aiProfileList::item:selected, QTreeWidget#mcpToolList::item:selected { background:%6; color:%8; }
        QTreeWidget#aiProfileList QHeaderView::section, QTreeWidget#mcpToolList QHeaderView::section { background:%2; color:%12; padding:5px 8px; border:0; border-bottom:1px solid %3; }
        QPlainTextEdit#mcpConfigPreview { background:%9; color:%4; }
        QLabel#preferenceHelp:disabled, QLabel#preferenceLabel:disabled { color:%14; }
        QFrame#preferenceGroup, QFrame#settingsPreviewCard { background:%11; border:1px solid %3; border-radius:8px; }
        QFrame#preferenceGroup[authorizationTarget="true"] { border-color:%10; }
        QLabel#mcpAuthorizationTarget { color:%8; font-weight:500; }
        QWidget#preferenceNextRow { border-top:1px solid %15; }
        QFrame#settingsFooter { background:%2; border-top:1px solid %3; }
        QDialog#applicationSettings QSpinBox, QDialog#applicationSettings QDoubleSpinBox, QDialog#applicationSettings QComboBox { border:1px solid %3; border-radius:5px; min-height:18px; padding-top:3px; padding-bottom:3px; padding-left:8px; background:%11; color:%4; }
        QDialog#applicationSettings QSpinBox::up-button, QDialog#applicationSettings QDoubleSpinBox::up-button { border:0; width:21px; subcontrol-origin:border; subcontrol-position:top right; }
        QDialog#applicationSettings QSpinBox::down-button, QDialog#applicationSettings QDoubleSpinBox::down-button { border:0; width:21px; subcontrol-origin:border; subcontrol-position:bottom right; }
        QDialog#applicationSettings QSpinBox::up-arrow, QDialog#applicationSettings QDoubleSpinBox::up-arrow { image:url(:/action-icons/chevron-up.png); width:9px; height:9px; }
        QDialog#applicationSettings QSpinBox::down-arrow, QDialog#applicationSettings QDoubleSpinBox::down-arrow { image:url(:/action-icons/chevron-down.png); width:9px; height:9px; }
        QDialog#applicationSettings QComboBox:focus, QDialog#applicationSettings QSpinBox:focus, QDialog#applicationSettings QDoubleSpinBox:focus { border-color:%10; }
        QTabWidget#formatCategoryTabs::pane { background:%1; border:0; }
        QTabWidget#mcpSettingsTabs::pane { background:%1; border:0; border-top:1px solid %3; }
        QTabWidget#mcpSettingsTabs QTabBar { background:%1; border:0; }
        QTabBar#preferenceFormatTabs::tab { background:%2; color:%12; min-width:0; border:1px solid transparent; border-radius:5px; padding:6px 7px; margin-right:2px; }
        QTabBar#preferenceFormatTabs::tab:selected { background:%6; border-color:%7; color:%8; }
        QSplitter#preferencePreviewSplit::handle { background:transparent; }
        QListWidget#settingsSearchResults { background:%11; border:1px solid %3; border-radius:8px; outline:0; color:%4; }
        QListWidget#settingsSearchResults::item { padding:9px 8px; margin:2px; border-radius:5px; }
        QListWidget#settingsSearchResults::item:selected { color:%8; background:%6; }
        QFrame#settingsFooter QPushButton { background:%11; border:1px solid %3; border-radius:6px; min-height:18px; min-width:56px; padding:3px 10px; color:%4; }
        QFrame#settingsFooter QPushButton:hover { background:%5; }
        QFrame#settingsFooter QPushButton[primary="true"] { background:%16; border-color:%16; color:white; }
        QFrame#settingsFooter QPushButton[primary="true"]:hover { background:%17; border-color:%17; }
        QLabel#settingsApplyFeedback { color:%21; font-weight:500; padding-left:4px; }
    )")
                                 .arg(c.bgCanvas, c.bgSubtle, c.border, c.textPrimary, c.bgHover,
                                      c.accentSoft, c.accentBorder, c.accentText, c.bgPanelHeader,
                                      c.borderFocus, c.bgSurface, c.textSecondary, c.textMuted,
                                      c.textDisabled, c.borderSubtle, c.accent, c.accentHover)
                                 .arg(basePx + 8)
                                 .arg(basePx + 1)
                                 .arg(qMax(10, basePx - 1))
                                 .arg(c.success)
            + QStringLiteral(R"(
        QLabel[mcpBadgeTone="read"] { color:%1; background:%2; border-radius:4px; padding:2px 6px; }
        QLabel[mcpBadgeTone="write"] { color:%3; background:%4; border-radius:4px; padding:2px 6px; }
        QLabel[mcpBadgeTone="danger"] { color:%5; background:%6; border-radius:4px; padding:2px 6px; }
        QFrame[mcpGuideSep="true"] { background:%7; border:0; }
        QListWidget#mcpCapabilityCategories { background:%8; color:%9; border:1px solid %10; border-radius:7px; padding:3px; outline:0; }
        QListWidget#mcpCapabilityCategories::item { padding:7px 5px; border-radius:4px; color:%9; }
        QListWidget#mcpCapabilityCategories::item:selected { color:%11; background:%12; }
        QListWidget#mcpCapabilityCategories::item:hover:!selected { background:%13; }
        QPushButton#mcpDefaultPermissionChoice { background:%14; color:%9; border:1px solid %10; border-radius:6px; min-height:18px; padding:3px 6px; }
        QPushButton#mcpDefaultPermissionChoice:hover { background:%13; border-color:%15; }
        QPushButton#mcpDefaultPermissionChoice:checked { color:%1; background:%2; border-color:%16; font-weight:600; }
        QPushButton#mcpDefaultPermissionChoice:focus { border-color:%15; }
        QPushButton#mcpDefaultPermissionChoice:disabled { color:%17; background:%18; }
        QFrame#mcpPermissionFilters { background:%19; }
        QPlainTextEdit#mcpConfigPreview { font-family: Menlo, Consolas, monospace; background:%14; color:%9; border:1px solid %10; border-radius:6px; padding:8px; }
    )")
                  .arg(c.accentText, c.accentSoft, c.badgeTestFg, c.badgeTestBg,
                       c.badgeProdFg, c.badgeProdBg, c.borderSubtle, c.bgSubtle,
                       c.textPrimary, c.border, c.textSelected, c.bgSelected,
                       c.bgHover, c.bgSurface, c.borderFocus, c.accentBorder,
                       c.textDisabled, c.bgDisabled, c.bgCanvas)
            + QStringLiteral(R"(
        QFrame#aboutInfoCard, QFrame#aboutActionCard { background:%1; border:1px solid %2; border-radius:10px; }
        QFrame#aboutInfoTile { background:%3; border:1px solid %4; border-radius:8px; }
        QFrame#aboutCardDivider { background:%4; border:0; }
        QLabel#aboutCardTitle { font-size:%11px; font-weight:650; color:%5; }
        QLabel#aboutCardDesc, QLabel#aboutTileLabel, QLabel#aboutLogStatus { font-size:%12px; color:%6; }
        QLabel[aboutTileValueRole="true"] { font-size:%13px; font-weight:600; color:%5; }
        QLabel#aboutSupportFeedback, QLabel#aboutConfigFeedback { font-size:%12px; color:%7; font-weight:500; }
        QPushButton[aboutCardBtn="true"] { background:%1; border:1px solid %2; border-radius:7px; padding:5px 12px; min-height:20px; color:%5; font-weight:500; }
        QPushButton[aboutCardBtn="true"]:hover { background:%8; border-color:%9; }
        QPushButton[aboutCardBtn="true"]:focus { border-color:%9; }
        QFrame[aboutResourceCard="true"] { background:%1; border:1px solid %2; border-radius:10px; }
        QFrame[aboutResourceCard="true"]:hover { background:%8; border-color:%10; }
        QFrame[aboutResourceCard="true"]:focus { border-color:%9; }
        QLabel#aboutResourceTitle { font-size:%13px; font-weight:650; color:%5; }
        QLabel#aboutResourceUrl, QLabel#aboutResourceArrow { font-size:%12px; color:%6; }
    )")
                  .arg(c.bgSurface, c.border, c.bgSubtle, c.borderSubtle,
                       c.textPrimary, c.textMuted, c.success, c.bgHover,
                       c.borderFocus, c.accentBorder)
                  .arg(basePx + 2)
                  .arg(qMax(10, basePx - 1))
                  .arg(basePx + 1);
        it = cssCache.insert(key, css);
    }
    dialog.setStyleSheet(*it);
}

} // namespace quesail::ui
