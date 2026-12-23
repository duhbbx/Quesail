#pragma once

#include "connection_form.hpp"
#include "editor.hpp"
#include "quesail/ui_theme.hpp"

namespace quesail::ui::databaseActionForm {
inline QVBoxLayout* layout(QWidget& surface, const QString& title, const QString& target = {},
                            const QString& icon = "database") {
    surface.setProperty("databaseAction", true);
    surface.setAttribute(Qt::WA_StyledBackground, true);
    const auto spec = quesail::activeThemeSpec();
    const auto &c = spec.colors;
    const auto &ed = spec.editor;
    surface.setStyleSheet(surface.styleSheet() + QStringLiteral(R"(
        QWidget[databaseAction="true"] { background: %1; color: %2; }
        QWidget[databaseAction="true"] QScrollArea,
        QWidget[databaseAction="true"] QScrollArea > QWidget > QWidget { background: transparent; border: 0; }
        QWidget[databaseAction="true"] QSplitter::handle { background: transparent; width: 10px; height: 10px; }
        QWidget[databaseAction="true"] QTabWidget::pane {
            background: %3; border: 1px solid %4; border-radius: 7px;
        }
        QFrame#databaseActionFooter { background: transparent; border-top: 1px solid %4; }
        QLabel#databaseActionTitle { color: %2; font-size: 20px; font-weight: 650; }
        QLabel#databaseActionTarget { color: %5; font-size: 14px; }
        QLabel#databaseActionSection { color: %2; font-size: 14px; font-weight: 600; }
        QLabel#databaseActionHint { color: %6; }
        QLabel#databaseActionWarningText { color: %7; }
        QFrame#connectionSection, QFrame#databaseActionPanel {
            background: %3; border: 1px solid %4; border-radius: 9px;
        }
        QFrame#databaseActionEditorFrame {
            background: %3; border: 1px solid %8; border-radius: 6px;
        }
        QFrame#databaseActionWarning { background: %9; border: 1px solid %7; border-radius: 9px; }
        QWidget[databaseAction="true"] QComboBox, QWidget[databaseAction="true"] QSpinBox,
        QLineEdit#confirmNamespaceDrop, QLineEdit[databaseActionInput="true"] {
            background: %10; color: %2; border: 1px solid %8; border-radius: 6px; padding: 2px 8px; min-height: 20px;
        }
        QWidget[databaseAction="true"] QPlainTextEdit[databaseActionInput="true"] {
            background: %10; color: %2; border: 1px solid %8; border-radius: 6px; padding: 6px 10px;
            selection-background-color: %11; selection-color: %12;
        }
        QWidget[databaseAction="true"] QPlainTextEdit[databaseActionInput="true"]:focus { border-color: %13; }
        QWidget[databaseAction="true"] QPlainTextEdit[databaseActionInput="true"]:disabled {
            background: %14; color: %15;
        }
        QWidget[databaseAction="true"] QListView {
            background: %10; color: %2; border: 1px solid %4; border-radius: 6px; padding: 3px;
        }
        QWidget[databaseAction="true"] QListView::item { padding: 3px 6px; border-radius: 4px; }
        QWidget[databaseAction="true"] QListView::item:selected { background: %16; color: %17; }
        QWidget[databaseAction="true"] QComboBox { padding-right: 4px; }
        QWidget[databaseAction="true"] QSpinBox { padding-right: 25px; }
        QWidget[databaseAction="true"] QComboBox::drop-down { border: 0; width: 22px; }
        QWidget[databaseAction="true"] QComboBox::down-arrow { image: none; width: 0; height: 0; }
        QWidget[databaseAction="true"] QComboBox:focus, QWidget[databaseAction="true"] QSpinBox:focus,
        QLineEdit#confirmNamespaceDrop:focus, QLineEdit[databaseActionInput="true"]:focus { border-color: %13; }
        QWidget[databaseAction="true"] QComboBox:disabled, QWidget[databaseAction="true"] QSpinBox:disabled { background: %14; color: %15; }
        QWidget[databaseAction="true"] QSpinBox::up-button, QWidget[databaseAction="true"] QSpinBox::down-button {
            subcontrol-origin: border; width: 20px; border: 0;
        }
        QWidget[databaseAction="true"] QSpinBox::up-button { subcontrol-position: top right; }
        QWidget[databaseAction="true"] QSpinBox::down-button { subcontrol-position: bottom right; }
        QWidget[databaseAction="true"] QSpinBox::up-arrow { image: url(:/connection/icons/chevron-up.png); width: 11px; height: 11px; }
        QWidget[databaseAction="true"] QSpinBox::down-arrow { image: url(:/connection/icons/chevron-down.png); width: 11px; height: 11px; }
        QWidget[databaseAction="true"] QToolButton {
            color: %5; padding: 3px 7px; min-height: 18px; border: 1px solid transparent; border-radius: 5px;
        }
        QWidget[databaseAction="true"] QToolButton:hover { background: %18; border-color: %4; }
        QWidget[databaseAction="true"] QToolButton:disabled { color: %15; }
        QWidget[databaseAction="true"] QPushButton {
            padding: 3px 10px; min-height: 18px; border: 1px solid %8; border-radius: 6px;
            background: %3; color: %2;
        }
        QWidget[databaseAction="true"] QPushButton:hover { background: %18; border-color: %13; }
        QWidget[databaseAction="true"] QPushButton:focus { border-color: %13; }
        QPushButton#databasePropertiesSave { background: %19; border-color: %20; color: %21; }
        QPushButton#databasePropertiesSave:hover { background: %18; }
        QPushButton#executeNamespaceCreate, QPushButton#executeSqlFiles, QPushButton#executeSequenceParameters, QPushButton#saveJavaLaunchSettings,
        QWidget[databaseAction="true"] QPushButton[primary="true"] {
            background: %22; border-color: %22; color: white;
        }
        QPushButton#executeNamespaceCreate:hover, QPushButton#executeSqlFiles:hover, QPushButton#executeSequenceParameters:hover, QPushButton#saveJavaLaunchSettings:hover,
        QWidget[databaseAction="true"] QPushButton[primary="true"]:hover {
            background: %23; border-color: %23;
        }
        QPushButton#executeNamespaceDrop,
        QWidget[databaseAction="true"] QPushButton[destructive="true"] {
            background: %24; border-color: %24; color: white;
        }
        QPushButton#executeNamespaceDrop:hover,
        QWidget[databaseAction="true"] QPushButton[destructive="true"]:hover {
            background: %25; border-color: %25;
        }
        QWidget[databaseAction="true"] QPushButton:disabled, QPushButton#executeNamespaceDrop:disabled,
        QPushButton#databasePropertiesSave:disabled, QPushButton#executeNamespaceCreate:disabled, QPushButton#executeSequenceParameters:disabled, QPushButton#saveJavaLaunchSettings:disabled,
        QWidget[databaseAction="true"] QPushButton[primary="true"]:disabled,
        QWidget[databaseAction="true"] QPushButton[destructive="true"]:disabled {
            background: %14; border-color: %4; color: %15;
        }
    )")
                              .arg(c.bgCanvas, c.textPrimary, c.bgSurface, c.borderSubtle, c.accentText,
                                   c.textSecondary, c.badgeProdFg, c.border, c.badgeProdBg, ed.background,
                                   ed.selectionBg, ed.selectionFg, c.borderFocus, c.bgDisabled, c.textDisabled,
                                   c.bgSelected, c.textSelected, c.bgHover, c.accentSoft, c.accentBorder,
                                   c.accentText, c.accent, c.accentHover, c.danger, c.dangerHover));
    auto* outer = new QVBoxLayout(&surface);
    outer->setContentsMargins(20, 17, 20, 16);
    outer->setSpacing(12);
    auto* header = new QVBoxLayout;
    header->setSpacing(3);
    header->addWidget(connectionForm::iconHeading(icon, title, "databaseActionTitle"));
    if (!target.isEmpty()) {
        auto* name = new QLabel(target);
        name->setObjectName("databaseActionTarget");
        name->setTextFormat(Qt::PlainText);
        name->setTextInteractionFlags(Qt::TextSelectableByMouse);
        name->setWordWrap(true);
        header->addWidget(name);
    }
    outer->addLayout(header);
    return outer;
}

inline QVBoxLayout* layout(Dialog& dialog, const QString& title, const QString& target = {},
                            const QString& icon = "database") {
    return layout(static_cast<QWidget&>(dialog), title, target, icon);
}

inline QLabel* message(const QString& text, const char* role = "databaseActionHint") {
    auto* label = new QLabel(text);
    label->setObjectName(role);
    label->setTextFormat(Qt::PlainText);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    label->setWordWrap(true);
    return label;
}

inline QVBoxLayout* panel(QVBoxLayout* outer, const char* role = "databaseActionPanel", int stretch = 0) {
    auto* frame = new QFrame;
    frame->setObjectName(role);
    auto* inside = new QVBoxLayout(frame);
    inside->setContentsMargins(13, 10, 13, 12);
    inside->setSpacing(6);
    outer->addWidget(frame, stretch);
    return inside;
}

inline QHBoxLayout* footerBar(QVBoxLayout* outer) {
    auto* frame = new QFrame;
    frame->setObjectName("databaseActionFooter");
    auto* row = new QHBoxLayout(frame);
    row->setContentsMargins(0, 10, 0, 0);
    row->setSpacing(8);
    outer->addWidget(frame);
    return row;
}

inline SqlReadOnlyView* sqlPreview(QVBoxLayout* outer, DatabaseKind driver, const char* name) {
    auto* area = panel(outer, "databaseActionPanel", 1);
    const bool mongo = isMongoFamily(driver);
    const auto title = mongo ? "命令预览" : "SQL 预览";
    area->addWidget(connectionForm::iconHeading("file-code", title, "databaseActionSection"));
    auto* preview = new SqlReadOnlyView;
    preview->setObjectName(name);
    preview->setAccessibleName(title);
    preview->setDatabaseKind(driver);
    preview->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    preview->setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    preview->setMinimumHeight(102);
    if (mongo) {
        preview->setFormattingEnabled(false);
        auto* row = new QHBoxLayout;
        compactToolbarRow(row);
        auto* copy = new Button("复制命令", "copyNamespaceCommand", QuickActionIcon::Copy);
        copy->setEnabled(false);
        QObject::connect(copy, &QToolButton::clicked, preview, &SqlReadOnlyView::copySql);
        QObject::connect(preview, &QPlainTextEdit::textChanged, copy,
            [preview, copy] { copy->setEnabled(!preview->document()->isEmpty()); });
        row->addWidget(copy);
        row->addStretch();
        area->addLayout(row);
        area->addWidget(preview, 1);
    } else {
        area->addWidget(preview->withActions(), 1);
    }
    return preview;
}
}
