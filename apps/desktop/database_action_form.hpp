#pragma once

#include "connection_form.hpp"
#include "editor.hpp"

namespace quesail::ui::databaseActionForm {
inline QVBoxLayout* layout(QWidget& surface, const QString& title, const QString& target = {},
                            const QString& icon = "database") {
    surface.setProperty("databaseAction", true);
    surface.setAttribute(Qt::WA_StyledBackground, true);
    surface.setStyleSheet(surface.styleSheet() + R"(
        QWidget[databaseAction="true"] { background: #f1f6fa; }
        QWidget[databaseAction="true"] QScrollArea,
        QWidget[databaseAction="true"] QScrollArea > QWidget > QWidget { background: transparent; border: 0; }
        QWidget[databaseAction="true"] QSplitter::handle { background: transparent; width: 10px; height: 10px; }
        QWidget[databaseAction="true"] QTabWidget::pane {
            background: #ffffff; border: 1px solid #d7e2eb; border-radius: 7px;
        }
        QFrame#databaseActionFooter { background: transparent; border-top: 1px solid #d7e2eb; }
        QLabel#databaseActionTitle { color: #172d46; font-size: 20px; font-weight: 650; }
        QLabel#databaseActionTarget { color: #355875; font-size: 14px; }
        QLabel#databaseActionSection { color: #172d46; font-size: 14px; font-weight: 600; }
        QLabel#databaseActionHint { color: #536a7e; }
        QLabel#databaseActionWarningText { color: #8d3331; }
        QFrame#connectionSection, QFrame#databaseActionPanel {
            background: #ffffff; border: 1px solid #d7e2eb; border-radius: 9px;
        }
        QFrame#databaseActionEditorFrame {
            background: #ffffff; border: 1px solid #bccfdf; border-radius: 6px;
        }
        QFrame#databaseActionWarning { background: #fff3f1; border: 1px solid #eac8c5; border-radius: 9px; }
        QWidget[databaseAction="true"] QComboBox, QWidget[databaseAction="true"] QSpinBox,
        QLineEdit#confirmNamespaceDrop, QLineEdit[databaseActionInput="true"] {
            background: #fcfdff; border: 1px solid #bccfdf; border-radius: 6px; padding: 5px 10px; min-height: 22px;
        }
        QWidget[databaseAction="true"] QPlainTextEdit[databaseActionInput="true"] {
            background: #fcfdff; border: 1px solid #bccfdf; border-radius: 6px; padding: 6px 10px;
        }
        QWidget[databaseAction="true"] QPlainTextEdit[databaseActionInput="true"]:focus { border-color: #2277ad; }
        QWidget[databaseAction="true"] QPlainTextEdit[databaseActionInput="true"]:disabled {
            background: #edf2f6; color: #7b8c9b;
        }
        QWidget[databaseAction="true"] QListView {
            background: #fcfdff; border: 1px solid #d0dce7; border-radius: 6px; padding: 3px;
        }
        QWidget[databaseAction="true"] QListView::item { padding: 3px 6px; border-radius: 4px; }
        QWidget[databaseAction="true"] QListView::item:selected { background: #dce8f5; color: #1b436c; }
        QWidget[databaseAction="true"] QComboBox, QWidget[databaseAction="true"] QSpinBox { padding-right: 25px; }
        QWidget[databaseAction="true"] QComboBox::drop-down { border: 0; width: 22px; }
        QWidget[databaseAction="true"] QComboBox::down-arrow { image: none; width: 0; height: 0; }
        QWidget[databaseAction="true"] QComboBox:focus, QWidget[databaseAction="true"] QSpinBox:focus,
        QLineEdit#confirmNamespaceDrop:focus, QLineEdit[databaseActionInput="true"]:focus { border-color: #2277ad; }
        QWidget[databaseAction="true"] QComboBox:disabled, QWidget[databaseAction="true"] QSpinBox:disabled { background: #edf2f6; }
        QWidget[databaseAction="true"] QSpinBox::up-button, QWidget[databaseAction="true"] QSpinBox::down-button {
            subcontrol-origin: border; width: 20px; border: 0;
        }
        QWidget[databaseAction="true"] QSpinBox::up-button { subcontrol-position: top right; }
        QWidget[databaseAction="true"] QSpinBox::down-button { subcontrol-position: bottom right; }
        QWidget[databaseAction="true"] QSpinBox::up-arrow { image: url(:/connection/icons/chevron-up.png); width: 11px; height: 11px; }
        QWidget[databaseAction="true"] QSpinBox::down-arrow { image: url(:/connection/icons/chevron-down.png); width: 11px; height: 11px; }
        QWidget[databaseAction="true"] QToolButton {
            color: #355875; padding: 4px 7px; border: 1px solid transparent; border-radius: 5px;
        }
        QWidget[databaseAction="true"] QToolButton:hover { background: #edf5fc; border-color: #d7e2eb; }
        QWidget[databaseAction="true"] QToolButton:disabled { color: #7b8c9b; }
        QWidget[databaseAction="true"] QPushButton {
            padding: 6px 14px; min-height: 22px; border: 1px solid #c7d6e5; border-radius: 6px;
            background: #ffffff; color: #23435f;
        }
        QWidget[databaseAction="true"] QPushButton:hover { background: #e8f1f9; border-color: #abc4dc; }
        QWidget[databaseAction="true"] QPushButton:focus { border-color: #2277ad; }
        QPushButton#databasePropertiesSave { background: #f5faff; border-color: #a1bfd6; color: #204f75; }
        QPushButton#databasePropertiesSave:hover { background: #e6f1fa; }
        QPushButton#executeNamespaceCreate, QPushButton#executeSqlFiles, QPushButton#executeSequenceParameters, QPushButton#saveJavaLaunchSettings,
        QWidget[databaseAction="true"] QPushButton[primary="true"] {
            background: #245f96; border-color: #245f96; color: white;
        }
        QPushButton#executeNamespaceCreate:hover, QPushButton#executeSqlFiles:hover, QPushButton#executeSequenceParameters:hover, QPushButton#saveJavaLaunchSettings:hover,
        QWidget[databaseAction="true"] QPushButton[primary="true"]:hover {
            background: #1c4e7e; border-color: #1c4e7e;
        }
        QPushButton#executeNamespaceDrop,
        QWidget[databaseAction="true"] QPushButton[destructive="true"] {
            background: #aa3834; border-color: #aa3834; color: white;
        }
        QPushButton#executeNamespaceDrop:hover,
        QWidget[databaseAction="true"] QPushButton[destructive="true"]:hover {
            background: #912c29; border-color: #912c29;
        }
        QWidget[databaseAction="true"] QPushButton:disabled, QPushButton#executeNamespaceDrop:disabled,
        QPushButton#databasePropertiesSave:disabled, QPushButton#executeNamespaceCreate:disabled, QPushButton#executeSequenceParameters:disabled, QPushButton#saveJavaLaunchSettings:disabled,
        QWidget[databaseAction="true"] QPushButton[primary="true"]:disabled,
        QWidget[databaseAction="true"] QPushButton[destructive="true"]:disabled {
            background: #e7edf3; border-color: #d4dfe8; color: #60758a;
        }
    )");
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
