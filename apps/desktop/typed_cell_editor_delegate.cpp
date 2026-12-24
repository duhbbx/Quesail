// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "typed_cell_editor_delegate.hpp"

#include "chrome_buttons.hpp"
#include "quesail/i18n.hpp"
#include "select.hpp"
#include "theme_style.hpp"

#include <QAbstractItemModel>
#include <QAbstractItemView>
#include <QApplication>
#include <QComboBox>
#include <QDate>
#include <QDateEdit>
#include <QDateTime>
#include <QDateTimeEdit>
#include <QEvent>
#include <QFontDatabase>
#include <QFrame>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMetaObject>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QTime>
#include <QTimeEdit>
#include <QVBoxLayout>
#include <exception>

namespace quesail::ui {
namespace {

constexpr const char *kPropEditorKind = "quesailEditorKind";
constexpr const char *kPropIsNull = "quesailIsNull";
constexpr const char *kPropDirty = "quesailDirty";
constexpr const char *kPropInitialNull = "quesailInitialNull";
constexpr const char *kPropInitialText = "quesailInitialText";
constexpr const char *kNullToken = "__QUESAIL_NULL__";
constexpr const char *kBoolTrueToken = "__QUESAIL_BOOL_TRUE__";
constexpr const char *kBoolFalseToken = "__QUESAIL_BOOL_FALSE__";

void markEditorDirty(QWidget *editor, bool isNull) {
    if (!editor)
        return;
    editor->setProperty(kPropIsNull, isNull);
    editor->setProperty(kPropDirty, true);
}

QPushButton *makeCompactActionButton(const QString &label,
                                     const QString &objectName,
                                     QWidget *parent) {
    auto *btn = new PushButton(label, parent);
    btn->setObjectName(objectName);
    btn->setFocusPolicy(Qt::ClickFocus);
    btn->setAutoDefault(false);
    btn->setDefault(false);
    btn->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Preferred);
    btn->setMinimumWidth(0);
    btn->setProperty("compactInlineAction", true);
    applyRelativeFont(btn, -1, false, 9);
    return btn;
}

void attachLineEditNullMenu(QLineEdit *lineEdit, QWidget *ownerEditor, bool nullable) {
    if (!lineEdit || !nullable)
        return;
    lineEdit->setContextMenuPolicy(Qt::CustomContextMenu);
    QPointer<QLineEdit> editPtr(lineEdit);
    QPointer<QWidget> ownerPtr(ownerEditor);
    QObject::connect(lineEdit, &QWidget::customContextMenuRequested, lineEdit,
                     [editPtr, ownerPtr](const QPoint &pos) {
                         if (!editPtr)
                             return;
                         QMenu *stdMenu = editPtr->createStandardContextMenu();
                         if (!stdMenu)
                             return;
                         stdMenu->addSeparator();
                         QAction *nullAct = stdMenu->addAction(trText(QStringLiteral("设为 NULL")));
                         QObject::connect(nullAct, &QAction::triggered, editPtr.data(),
                                          [editPtr, ownerPtr] {
                                              if (!editPtr)
                                                  return;
                                              editPtr->clear();
                                              editPtr->setModified(true);
                                              if (ownerPtr)
                                                  markEditorDirty(ownerPtr.data(), true);
                                          });
                         stdMenu->exec(editPtr->mapToGlobal(pos));
                         stdMenu->deleteLater();
                     });
}

void configureLookupTable(QTableWidget *table) {
    table->setColumnCount(2);
    table->setHorizontalHeaderLabels(QStringList{
        trText(QStringLiteral("键值")),
        trText(QStringLiteral("显示标签"))
    });
    table->setAlternatingRowColors(true);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setShowGrid(false);
    table->verticalHeader()->setVisible(false);
    table->verticalHeader()->setDefaultSectionSize(28);
    table->horizontalHeader()->setStretchLastSection(true);
    table->setColumnWidth(0, 180);
}

bool isEditorOrChildFocusedPopupOpen(const QWidget *activeEditor) {
    if (QWidget *popup = QApplication::activePopupWidget()) {
        if (popup && popup->isVisible())
            return true;
    }
    if (!activeEditor)
        return false;
    if (auto *combo = qobject_cast<const QComboBox *>(activeEditor)) {
        if (combo->view() && combo->view()->isVisible())
            return true;
    }
    return false;
}

} // namespace

TypedCellEditorDelegate::TypedCellEditorDelegate(QAbstractItemView *view, QObject *parent)
    : SearchHighlightDelegate(parent) {
    if (view && view->viewport()) {
        watchedViewport_ = view->viewport();
        watchedViewport_->installEventFilter(this);
    }
}

void TypedCellEditorDelegate::setColumnSpecProvider(ColumnSpecProvider provider) {
    columnSpecProvider_ = std::move(provider);
}

void TypedCellEditorDelegate::setForeignKeyProvider(ForeignKeyProvider provider) {
    foreignKeyProvider_ = std::move(provider);
}

void TypedCellEditorDelegate::setForeignKeyLookupCallback(ForeignKeyLookupCallback callback) {
    fkLookupCallback_ = std::move(callback);
}

void TypedCellEditorDelegate::setDialect(DatabaseKind dialect) {
    dialect_ = dialect;
}

CellEditorSpec TypedCellEditorDelegate::specForIndex(const QModelIndex &index) const {
    if (index.isValid() && columnSpecProvider_)
        return columnSpecProvider_(index.column());
    return CellEditorSpec{};
}

QString TypedCellEditorDelegate::currentEditorKindNameForColumn(const CellEditorSpec &spec) {
    return cellEditorKindKey(spec.kind);
}

void TypedCellEditorDelegate::ensureModelResetConnections(const QAbstractItemModel *model) const {
    if (!model || model == connectedModel_)
        return;
    connectedModel_ = model;
    auto *self = const_cast<TypedCellEditorDelegate *>(this);
    connect(model, &QAbstractItemModel::modelAboutToBeReset, self, [this] {
        modelResetting_ = true;
        activeReverted_ = true;
    });
    connect(model, &QAbstractItemModel::modelReset, self, [this] {
        modelResetting_ = false;
        activeEditor_.clear();
        activeIndex_ = QPersistentModelIndex();
    });
}

void TypedCellEditorDelegate::installEditorEventFilters(QWidget *editor) const {
    if (!editor)
        return;
    auto *self = const_cast<TypedCellEditorDelegate *>(this);
    editor->installEventFilter(self);
    const QList<QWidget *> children = editor->findChildren<QWidget *>();
    for (QWidget *child : children) {
        if (child)
            child->installEventFilter(self);
    }
}

QWidget *TypedCellEditorDelegate::createEditor(QWidget *parent,
                                               const QStyleOptionViewItem &,
                                               const QModelIndex &index) const {
    commitActiveEditor();
    ensureModelResetConnections(index.model());

    const CellEditorSpec spec = specForIndex(index);
    QWidget *editor = nullptr;

    switch (spec.kind) {
    case CellEditorKind::Boolean: {
        auto *select = new Select(parent);
        select->setObjectName(QStringLiteral("typedBooleanSelect"));
        select->setSearchMode(Select::SearchMode::Never);
        select->addItem(QStringLiteral("true"), QString::fromLatin1(kBoolTrueToken));
        select->addItem(QStringLiteral("false"), QString::fromLatin1(kBoolFalseToken));
        if (spec.nullable)
            select->addItem(QStringLiteral("NULL"), QString::fromLatin1(kNullToken));
        select->setProperty(kPropEditorKind, cellEditorKindKey(spec.kind));
        connect(select, QOverload<int>::of(&QComboBox::currentIndexChanged), select,
                [select](int) {
                    if (!select->property("quesailPopulating").toBool()) {
                        const bool isNull =
                            (select->currentData().toString() == QLatin1String(kNullToken));
                        markEditorDirty(select, isNull);
                    }
                });
        editor = select;
        break;
    }

    case CellEditorKind::Enum: {
        auto *select = new Select(parent);
        select->setObjectName(QStringLiteral("typedEnumSelect"));
        select->setSearchMode(Select::SearchMode::Auto);
        for (const QString &member : spec.enumValues)
            select->addItem(member, member);
        if (spec.nullable)
            select->addItem(QStringLiteral("NULL"), QString::fromLatin1(kNullToken));
        select->setProperty(kPropEditorKind, cellEditorKindKey(spec.kind));
        connect(select, QOverload<int>::of(&QComboBox::currentIndexChanged), select,
                [select](int) {
                    if (!select->property("quesailPopulating").toBool()) {
                        const bool isNull =
                            (select->currentData().toString() == QLatin1String(kNullToken));
                        markEditorDirty(select, isNull);
                    }
                });
        editor = select;
        break;
    }

    case CellEditorKind::Date:
    case CellEditorKind::Time:
    case CellEditorKind::DateTime: {
        auto *container = new QWidget(parent);
        container->setObjectName(QStringLiteral("typedDateTimeContainer"));
        container->setAutoFillBackground(true);
        container->setProperty(kPropEditorKind, cellEditorKindKey(spec.kind));

        auto *layout = new QHBoxLayout(container);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(2);

        if (spec.kind == CellEditorKind::Date) {
            auto *dateEdit = new QDateEdit(container);
            dateEdit->setObjectName(QStringLiteral("typedDateEdit"));
            dateEdit->setCalendarPopup(true);
            dateEdit->setDisplayFormat(QStringLiteral("yyyy-MM-dd"));
            container->setFocusProxy(dateEdit);
            connect(dateEdit, &QDateEdit::dateChanged, container, [container](const QDate &) {
                if (!container->property("quesailPopulating").toBool())
                    markEditorDirty(container, false);
            });
            layout->addWidget(dateEdit, 1);
        } else if (spec.kind == CellEditorKind::Time) {
            auto *timeEdit = new QTimeEdit(container);
            timeEdit->setObjectName(QStringLiteral("typedTimeEdit"));
            timeEdit->setDisplayFormat(QStringLiteral("HH:mm:ss"));
            container->setFocusProxy(timeEdit);
            connect(timeEdit, &QTimeEdit::timeChanged, container, [container](const QTime &) {
                if (!container->property("quesailPopulating").toBool())
                    markEditorDirty(container, false);
            });
            layout->addWidget(timeEdit, 1);
        } else {
            auto *dtEdit = new QDateTimeEdit(container);
            dtEdit->setObjectName(QStringLiteral("typedDateTimeEdit"));
            dtEdit->setCalendarPopup(true);
            dtEdit->setDisplayFormat(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
            container->setFocusProxy(dtEdit);
            connect(dtEdit, &QDateTimeEdit::dateTimeChanged, container,
                    [container](const QDateTime &) {
                        if (!container->property("quesailPopulating").toBool())
                            markEditorDirty(container, false);
                    });
            layout->addWidget(dtEdit, 1);
        }

        auto *nowBtn = makeCompactActionButton(QStringLiteral("NOW"),
                                               QStringLiteral("typedNowButton"),
                                               container);
        QPointer<QWidget> containerPtr(container);
        const CellEditorKind kindCopy = spec.kind;
        connect(nowBtn, &QPushButton::clicked, container, [containerPtr, kindCopy] {
            if (!containerPtr)
                return;
            const QDateTime now = QDateTime::currentDateTime();
            if (kindCopy == CellEditorKind::Date) {
                if (auto *e = containerPtr->findChild<QDateEdit *>())
                    e->setDate(now.date());
            } else if (kindCopy == CellEditorKind::Time) {
                if (auto *e = containerPtr->findChild<QTimeEdit *>())
                    e->setTime(now.time());
            } else {
                if (auto *e = containerPtr->findChild<QDateTimeEdit *>())
                    e->setDateTime(now);
            }
            markEditorDirty(containerPtr.data(), false);
        });
        layout->addWidget(nowBtn);

        if (spec.nullable) {
            auto *nullBtn = makeCompactActionButton(QStringLiteral("NULL"),
                                                    QStringLiteral("typedNullButton"),
                                                    container);
            connect(nullBtn, &QPushButton::clicked, container, [containerPtr] {
                if (!containerPtr)
                    return;
                markEditorDirty(containerPtr.data(), true);
            });
            layout->addWidget(nullBtn);
        }

        editor = container;
        break;
    }

    case CellEditorKind::Json:
    case CellEditorKind::MultilineText: {
        auto *container = new QWidget(parent);
        container->setObjectName(QStringLiteral("typedExpandContainer"));
        container->setAutoFillBackground(true);
        container->setProperty(kPropEditorKind, cellEditorKindKey(spec.kind));

        auto *layout = new QHBoxLayout(container);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(2);

        auto *lineEdit = new TextInput(container);
        lineEdit->setObjectName(QStringLiteral("typedExpandInput"));
        container->setFocusProxy(lineEdit);
        attachLineEditNullMenu(lineEdit, container, spec.nullable);
        connect(lineEdit, &QLineEdit::textEdited, container, [container](const QString &) {
            markEditorDirty(container, false);
        });
        layout->addWidget(lineEdit, 1);

        auto *expandBtn = makeCompactActionButton(trText(QStringLiteral("展开")),
                                                  QStringLiteral("typedExpandButton"),
                                                  container);
        QPointer<QWidget> containerPtr(container);
        QPointer<QLineEdit> linePtr(lineEdit);
        connect(expandBtn, &QPushButton::clicked, container,
                [this, containerPtr, linePtr, spec] {
                    if (!containerPtr || !linePtr)
                        return;
                    openExpandedTextDialog(containerPtr.data(), linePtr.data(), spec);
                });
        layout->addWidget(expandBtn);

        editor = container;
        break;
    }

    case CellEditorKind::Uuid: {
        auto *container = new QWidget(parent);
        container->setObjectName(QStringLiteral("typedUuidContainer"));
        container->setAutoFillBackground(true);
        container->setProperty(kPropEditorKind, cellEditorKindKey(spec.kind));

        auto *layout = new QHBoxLayout(container);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(2);

        auto *lineEdit = new TextInput(container);
        lineEdit->setObjectName(QStringLiteral("typedUuidInput"));
        container->setFocusProxy(lineEdit);
        attachLineEditNullMenu(lineEdit, container, spec.nullable);
        connect(lineEdit, &QLineEdit::textEdited, container, [container](const QString &) {
            markEditorDirty(container, false);
        });
        layout->addWidget(lineEdit, 1);

        auto *uuidBtn = makeCompactActionButton(QStringLiteral("UUID"),
                                                QStringLiteral("typedUuidButton"),
                                                container);
        QPointer<QWidget> containerPtr(container);
        QPointer<QLineEdit> linePtr(lineEdit);
        const DatabaseKind dialectCopy = dialect_;
        connect(uuidBtn, &QPushButton::clicked, container,
                [containerPtr, linePtr, dialectCopy] {
                    if (!containerPtr || !linePtr)
                        return;
                    const QString generated =
                        generateCellQuickValue(CellQuickValueKind::UuidV4, dialectCopy).toString();
                    linePtr->setText(generated);
                    linePtr->setModified(true);
                    markEditorDirty(containerPtr.data(), false);
                });
        layout->addWidget(uuidBtn);

        if (spec.nullable) {
            auto *nullBtn = makeCompactActionButton(QStringLiteral("NULL"),
                                                    QStringLiteral("typedNullButton"),
                                                    container);
            connect(nullBtn, &QPushButton::clicked, container, [containerPtr, linePtr] {
                if (!containerPtr || !linePtr)
                    return;
                linePtr->clear();
                linePtr->setModified(true);
                markEditorDirty(containerPtr.data(), true);
            });
            layout->addWidget(nullBtn);
        }

        editor = container;
        break;
    }

    case CellEditorKind::ForeignKey: {
        auto *container = new QWidget(parent);
        container->setObjectName(QStringLiteral("typedFkContainer"));
        container->setAutoFillBackground(true);
        container->setProperty(kPropEditorKind, cellEditorKindKey(spec.kind));

        auto *layout = new QHBoxLayout(container);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(2);

        auto *lineEdit = new TextInput(container);
        lineEdit->setObjectName(QStringLiteral("typedFkInput"));
        container->setFocusProxy(lineEdit);
        attachLineEditNullMenu(lineEdit, container, spec.nullable);
        connect(lineEdit, &QLineEdit::textEdited, container, [container](const QString &) {
            markEditorDirty(container, false);
        });
        layout->addWidget(lineEdit, 1);

        auto *lookupBtn = makeCompactActionButton(trText(QStringLiteral("关联")),
                                                  QStringLiteral("typedFkLookupButton"),
                                                  container);
        QPointer<QWidget> containerPtr(container);
        QPointer<QLineEdit> linePtr(lineEdit);
        const QPersistentModelIndex persistentIdx(index);
        connect(lookupBtn, &QPushButton::clicked, container,
                [this, containerPtr, linePtr, persistentIdx] {
                    if (!containerPtr || !linePtr || !persistentIdx.isValid())
                        return;
                    FkJumpTarget target;
                    if (foreignKeyProvider_) {
                        const auto provided =
                            foreignKeyProvider_(persistentIdx.column(), linePtr->text());
                        if (provided.has_value())
                            target = *provided;
                    }
                    openForeignKeyLookupDialog(containerPtr.data(),
                                               linePtr.data(),
                                               persistentIdx,
                                               target);
                });
        layout->addWidget(lookupBtn);

        editor = container;
        break;
    }

    case CellEditorKind::PlainText:
    case CellEditorKind::Numeric:
    case CellEditorKind::Set:
    default: {
        auto *lineEdit = new TextInput(parent);
        lineEdit->setObjectName(QStringLiteral("typedTextInput"));
        lineEdit->setProperty(kPropEditorKind, cellEditorKindKey(spec.kind));
        attachLineEditNullMenu(lineEdit, lineEdit, spec.nullable);
        connect(lineEdit, &QLineEdit::textEdited, lineEdit, [lineEdit](const QString &) {
            markEditorDirty(lineEdit, false);
        });
        editor = lineEdit;
        break;
    }
    }

    editor->setProperty(kPropIsNull, false);
    editor->setProperty(kPropDirty, false);
    installEditorEventFilters(editor);

    activeEditor_ = editor;
    activeIndex_ = index;
    activeSpec_ = spec;
    activeCommitted_ = false;
    activeReverted_ = false;
    return editor;
}

void TypedCellEditorDelegate::setEditorData(QWidget *editor, const QModelIndex &index) const {
    if (!editor || !index.isValid())
        return;

    const CellEditorSpec spec = specForIndex(index);
    const QVariant raw = index.data(Qt::EditRole);
    const bool isNull = (!raw.isValid() || raw.isNull());
    const QString text = isNull ? QString() : raw.toString();

    editor->setProperty("quesailPopulating", true);
    editor->setProperty(kPropInitialNull, isNull);
    editor->setProperty(kPropInitialText, text);
    editor->setProperty(kPropIsNull, isNull);
    editor->setProperty(kPropDirty, false);

    switch (spec.kind) {
    case CellEditorKind::Boolean: {
        if (auto *combo = qobject_cast<QComboBox *>(editor)) {
            const QSignalBlocker blocker(combo);
            if (isNull && spec.nullable) {
                const int idx = combo->findData(QString::fromLatin1(kNullToken));
                if (idx >= 0)
                    combo->setCurrentIndex(idx);
            } else {
                const auto parsed = parseCellBooleanValue(raw);
                if (parsed.has_value()) {
                    const QString token = parsed.value() ? QString::fromLatin1(kBoolTrueToken)
                                                         : QString::fromLatin1(kBoolFalseToken);
                    const int idx = combo->findData(token);
                    if (idx >= 0)
                        combo->setCurrentIndex(idx);
                } else if (spec.nullable) {
                    const int idx = combo->findData(QString::fromLatin1(kNullToken));
                    if (idx >= 0)
                        combo->setCurrentIndex(idx);
                }
            }
        }
        break;
    }

    case CellEditorKind::Enum: {
        if (auto *combo = qobject_cast<QComboBox *>(editor)) {
            const QSignalBlocker blocker(combo);
            if (isNull && spec.nullable) {
                const int idx = combo->findData(QString::fromLatin1(kNullToken));
                if (idx >= 0)
                    combo->setCurrentIndex(idx);
            } else {
                int idx = combo->findData(text);
                if (idx < 0 && !text.isEmpty()) {
                    // Preserve an existing value even if metadata missed it.
                    const int insertPos = spec.nullable ? qMax(0, combo->count() - 1) : combo->count();
                    combo->insertItem(insertPos, text, text);
                    idx = insertPos;
                }
                if (idx >= 0)
                    combo->setCurrentIndex(idx);
            }
        }
        break;
    }

    case CellEditorKind::Date: {
        if (auto *e = editor->findChild<QDateEdit *>()) {
            const QSignalBlocker blocker(e);
            QDateTime dt;
            if (parseCellDateTimeValue(raw, CellEditorKind::Date, &dt))
                e->setDate(dt.date());
            else
                e->setDate(QDate::currentDate());
        }
        break;
    }

    case CellEditorKind::Time: {
        if (auto *e = editor->findChild<QTimeEdit *>()) {
            const QSignalBlocker blocker(e);
            QDateTime dt;
            if (parseCellDateTimeValue(raw, CellEditorKind::Time, &dt))
                e->setTime(dt.time());
            else
                e->setTime(QTime::currentTime());
        }
        break;
    }

    case CellEditorKind::DateTime: {
        if (auto *e = editor->findChild<QDateTimeEdit *>()) {
            const QSignalBlocker blocker(e);
            QDateTime dt;
            if (parseCellDateTimeValue(raw, CellEditorKind::DateTime, &dt))
                e->setDateTime(dt);
            else
                e->setDateTime(QDateTime::currentDateTime());
        }
        break;
    }

    case CellEditorKind::Json:
    case CellEditorKind::MultilineText:
    case CellEditorKind::Uuid:
    case CellEditorKind::ForeignKey: {
        if (auto *lineEdit = editor->findChild<QLineEdit *>()) {
            lineEdit->setText(text);
            lineEdit->setModified(false);
        }
        break;
    }

    case CellEditorKind::PlainText:
    case CellEditorKind::Numeric:
    case CellEditorKind::Set:
    default: {
        if (auto *lineEdit = qobject_cast<QLineEdit *>(editor)) {
            lineEdit->setText(text);
            lineEdit->setModified(false);
        }
        break;
    }
    }

    editor->setProperty("quesailPopulating", false);
}

void TypedCellEditorDelegate::setModelData(QWidget *editor,
                                           QAbstractItemModel *model,
                                           const QModelIndex &index) const {
    if (editor == activeEditor_)
        activeCommitted_ = true;
    if (!editor || !model || !index.isValid())
        return;

    const CellEditorSpec spec = specForIndex(index);
    const bool initialNull = editor->property(kPropInitialNull).toBool();
    const QString initialText = editor->property(kPropInitialText).toString();
    const bool dirty = editor->property(kPropDirty).toBool();
    const bool markedNull = editor->property(kPropIsNull).toBool();

    switch (spec.kind) {
    case CellEditorKind::Boolean: {
        auto *combo = qobject_cast<QComboBox *>(editor);
        if (!combo)
            return;
        const QString data = combo->currentData().toString();
        if (!dirty)
            return;
        if (data == QLatin1String(kNullToken)) {
            model->setData(index, QVariant());
            return;
        }
        const bool val = (data == QLatin1String(kBoolTrueToken));
        model->setData(index, formatCellBooleanValue(val, dialect_));
        return;
    }

    case CellEditorKind::Enum: {
        auto *combo = qobject_cast<QComboBox *>(editor);
        if (!combo)
            return;
        if (!dirty)
            return;
        const QString data = combo->currentData().toString();
        if (data == QLatin1String(kNullToken))
            model->setData(index, QVariant());
        else
            model->setData(index, data);
        return;
    }

    case CellEditorKind::Date: {
        if (!dirty)
            return;
        if (markedNull) {
            model->setData(index, QVariant());
            return;
        }
        auto *e = editor->findChild<QDateEdit *>();
        if (!e)
            return;
        const QDateTime dt(e->date(), QTime(0, 0, 0));
        model->setData(index, formatEditedDateTimeValue(dt, CellEditorKind::Date));
        return;
    }

    case CellEditorKind::Time: {
        if (!dirty)
            return;
        if (markedNull) {
            model->setData(index, QVariant());
            return;
        }
        auto *e = editor->findChild<QTimeEdit *>();
        if (!e)
            return;
        const QDateTime dt(QDate::currentDate(), e->time());
        model->setData(index, formatEditedDateTimeValue(dt, CellEditorKind::Time));
        return;
    }

    case CellEditorKind::DateTime: {
        if (!dirty)
            return;
        if (markedNull) {
            model->setData(index, QVariant());
            return;
        }
        auto *e = editor->findChild<QDateTimeEdit *>();
        if (!e)
            return;
        model->setData(index, formatEditedDateTimeValue(e->dateTime(), CellEditorKind::DateTime));
        return;
    }

    case CellEditorKind::Json:
    case CellEditorKind::MultilineText:
    case CellEditorKind::Uuid:
    case CellEditorKind::ForeignKey: {
        auto *lineEdit = editor->findChild<QLineEdit *>();
        if (!lineEdit)
            return;
        if (markedNull && dirty) {
            model->setData(index, QVariant());
            return;
        }
        if (!dirty && !lineEdit->isModified() && lineEdit->text() == initialText && !initialNull)
            return;
        if (!dirty && !lineEdit->isModified() && initialNull && lineEdit->text().isEmpty())
            return;
        model->setData(index, lineEdit->text());
        return;
    }

    case CellEditorKind::PlainText:
    case CellEditorKind::Numeric:
    case CellEditorKind::Set:
    default: {
        auto *lineEdit = qobject_cast<QLineEdit *>(editor);
        if (!lineEdit)
            return;
        if (markedNull && dirty) {
            model->setData(index, QVariant());
            return;
        }
        if (!lineEdit->isModified() && !dirty &&
            lineEdit->text() == index.data(Qt::EditRole).toString()) {
            return;
        }
        model->setData(index, lineEdit->text());
        return;
    }
    }
}

void TypedCellEditorDelegate::updateEditorGeometry(QWidget *editor,
                                                   const QStyleOptionViewItem &option,
                                                   const QModelIndex &) const {
    if (!editor)
        return;
    editor->setGeometry(option.rect);
}

void TypedCellEditorDelegate::destroyEditor(QWidget *editor, const QModelIndex &index) const {
    if (editor == activeEditor_) {
        if (!activeCommitted_ && !activeReverted_ && !modelResetting_ && !modalDialogOpen_ &&
            index.isValid() && index.model()) {
            setModelData(editor, const_cast<QAbstractItemModel *>(index.model()), index);
        }
        activeEditor_.clear();
        activeIndex_ = QPersistentModelIndex();
    }
    QStyledItemDelegate::destroyEditor(editor, index);
}

bool TypedCellEditorDelegate::eventFilter(QObject *object, QEvent *event) {
    if (object == watchedViewport_) {
        if ((event->type() == QEvent::MouseButtonPress ||
             event->type() == QEvent::MouseButtonDblClick) &&
            activeEditor_ && activeEditor_->isVisible() &&
            !modalDialogOpen_ && !isEditorOrChildFocusedPopupOpen(activeEditor_.data())) {
            commitActiveEditor();
        }
        return false;
    }

    if (event->type() == QEvent::KeyPress && activeEditor_) {
        const bool fromActive =
            (object == activeEditor_.data()) ||
            (qobject_cast<QWidget *>(object) &&
             activeEditor_->isAncestorOf(qobject_cast<QWidget *>(object)));
        if (fromActive) {
            auto *keyEvent = static_cast<QKeyEvent *>(event);
            if (keyEvent->key() == Qt::Key_Escape) {
                activeReverted_ = true;
            }
        }
    }

    return SearchHighlightDelegate::eventFilter(object, event);
}

void TypedCellEditorDelegate::commitActiveEditor() const {
    if (!activeEditor_ || activeReverted_ || modelResetting_ || modalDialogOpen_)
        return;
    QWidget *editor = activeEditor_.data();
    if (!activeCommitted_)
        emit const_cast<TypedCellEditorDelegate *>(this)->commitData(editor);
    if (activeEditor_ == editor) {
        activeEditor_.clear();
        activeIndex_ = QPersistentModelIndex();
        emit const_cast<TypedCellEditorDelegate *>(this)->closeEditor(
            editor, QAbstractItemDelegate::SubmitModelCache);
    }
}

void TypedCellEditorDelegate::openExpandedTextDialog(QWidget *container,
                                                     QWidget *lineEditWidget,
                                                     const CellEditorSpec &spec) const {
    auto *lineEdit = qobject_cast<QLineEdit *>(lineEditWidget);
    if (!container || !lineEdit)
        return;

    const bool isJson = (spec.kind == CellEditorKind::Json);
    Dialog dialog(container->window());
    dialog.setWindowTitle(isJson ? trText(QStringLiteral("JSON 编辑器"))
                                 : trText(QStringLiteral("多行文本编辑器")));
    dialog.resize(680, 480);
    dialog.setMinimumSize(490, 360);

    auto *root = new QVBoxLayout(&dialog);
    root->setContentsMargins(16, 16, 16, 16);
    root->setSpacing(12);

    auto *headerCard = new QFrame(&dialog);
    auto *headerLayout = new QHBoxLayout(headerCard);
    headerLayout->setContentsMargins(14, 10, 14, 10);
    headerLayout->setSpacing(10);

    auto *titleLabel = new QLabel(isJson ? trText(QStringLiteral("JSON 单元格编辑"))
                                         : trText(QStringLiteral("多行文本单元格编辑")),
                                  headerCard);
    applyRelativeFont(titleLabel, +1, true);
    headerLayout->addWidget(titleLabel);

    QLabel *badge = makeBadgeLabel(cellEditorKindDisplayName(spec.kind),
                                   QStringLiteral("dev"),
                                   headerCard);
    headerLayout->addWidget(badge);
    headerLayout->addStretch(1);

    auto *statusLabel = new SingleLineStatusLabel(headerCard);
    statusLabel->setText(spec.formatHint.isEmpty()
                             ? trText(QStringLiteral("编辑完成后点击确定写回单元格"))
                             : spec.formatHint);
    headerLayout->addWidget(statusLabel);
    root->addWidget(headerCard);

    auto *editorCard = new QFrame(&dialog);
    auto *editorLayout = new QVBoxLayout(editorCard);
    editorLayout->setContentsMargins(12, 12, 12, 12);
    editorLayout->setSpacing(8);

    auto *textEdit = new MultiLineInput(editorCard);
    textEdit->setObjectName(QStringLiteral("typedExpandedTextEdit"));
    textEdit->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    textEdit->setProperty("i18nSkip", true);
    textEdit->setPlainText(lineEdit->text());
    editorLayout->addWidget(textEdit, 1);

    if (isJson) {
        auto *jsonBar = new QHBoxLayout();
        jsonBar->setSpacing(8);

        auto *formatBtn = new PushButton(trText(QStringLiteral("格式化")), editorCard);
        auto *validateBtn = new PushButton(trText(QStringLiteral("校验")), editorCard);
        jsonBar->addWidget(formatBtn);
        jsonBar->addWidget(validateBtn);
        jsonBar->addStretch(1);
        editorLayout->addLayout(jsonBar);

        QPointer<MultiLineInput> textPtr(textEdit);
        QPointer<SingleLineStatusLabel> statusPtr(statusLabel);
        connect(formatBtn, &QPushButton::clicked, &dialog, [textPtr, statusPtr] {
            if (!textPtr || !statusPtr)
                return;
            QString pretty;
            QString err;
            if (validateAndFormatJsonCell(textPtr->toPlainText(), &pretty, &err)) {
                textPtr->setPlainText(pretty);
                statusPtr->setText(trText(QStringLiteral("JSON 格式化完成")));
                setStatusLabelTone(statusPtr.data(), QStringLiteral("success"));
            } else {
                statusPtr->setText(err);
                setStatusLabelTone(statusPtr.data(), QStringLiteral("error"));
            }
        });
        connect(validateBtn, &QPushButton::clicked, &dialog, [textPtr, statusPtr] {
            if (!textPtr || !statusPtr)
                return;
            QString err;
            if (validateAndFormatJsonCell(textPtr->toPlainText(), nullptr, &err)) {
                statusPtr->setText(trText(QStringLiteral("JSON 校验通过")));
                setStatusLabelTone(statusPtr.data(), QStringLiteral("success"));
            } else {
                statusPtr->setText(err);
                setStatusLabelTone(statusPtr.data(), QStringLiteral("error"));
            }
        });
    }
    root->addWidget(editorCard, 1);

    auto *footer = new QHBoxLayout();
    footer->setSpacing(8);
    bool setToNull = false;

    if (spec.nullable) {
        auto *nullBtn = new PushButton(trText(QStringLiteral("设为 NULL")), &dialog);
        connect(nullBtn, &QPushButton::clicked, &dialog, [&dialog, &setToNull] {
            setToNull = true;
            dialog.accept();
        });
        footer->addWidget(nullBtn);
    }

    footer->addStretch(1);
    auto *cancelBtn = new PushButton(trText(QStringLiteral("取消")), &dialog);
    auto *okBtn = new PushButton(trText(QStringLiteral("确定")), &dialog);
    okBtn->setProperty("primary", true);
    okBtn->setDefault(true);
    connect(cancelBtn, &QPushButton::clicked, &dialog, &QDialog::reject);
    connect(okBtn, &QPushButton::clicked, &dialog, &QDialog::accept);
    footer->addWidget(cancelBtn);
    footer->addWidget(okBtn);
    root->addLayout(footer);

    auto restyleCards = [headerCard, editorCard] {
        styleCardPanel(headerCard);
        styleCardPanel(editorCard);
    };
    restyleCards();
    applyTheme(&dialog);
    bindThemeRefresh(&dialog, restyleCards);

    QPointer<QWidget> containerPtr(container);
    QPointer<QLineEdit> linePtr(lineEdit);
    modalDialogOpen_ = true;
    const int rc = dialog.exec();
    modalDialogOpen_ = false;

    if (rc == QDialog::Accepted && containerPtr && linePtr) {
        if (setToNull) {
            linePtr->clear();
            linePtr->setModified(true);
            markEditorDirty(containerPtr.data(), true);
        } else {
            linePtr->setText(textEdit->toPlainText());
            linePtr->setModified(true);
            markEditorDirty(containerPtr.data(), false);
        }
    }
}

void TypedCellEditorDelegate::openForeignKeyLookupDialog(QWidget *container,
                                                         QWidget *lineEditWidget,
                                                         const QModelIndex &,
                                                         const FkJumpTarget &target) const {
    auto *lineEdit = qobject_cast<QLineEdit *>(lineEditWidget);
    if (!container || !lineEdit)
        return;

    Dialog dialog(container->window());
    dialog.setWindowTitle(trText(QStringLiteral("关联记录查找")));
    dialog.resize(620, 440);
    dialog.setMinimumSize(490, 340);

    auto *root = new QVBoxLayout(&dialog);
    root->setContentsMargins(16, 16, 16, 16);
    root->setSpacing(12);

    auto *headerCard = new QFrame(&dialog);
    auto *headerLayout = new QHBoxLayout(headerCard);
    headerLayout->setContentsMargins(14, 10, 14, 10);
    headerLayout->setSpacing(10);

    auto *titleLabel = new QLabel(trText(QStringLiteral("外键关联查找")), headerCard);
    applyRelativeFont(titleLabel, +1, true);
    headerLayout->addWidget(titleLabel);

    QString targetSummary;
    if (!target.targetTable.isEmpty()) {
        const QString fullTable = target.targetSchema.isEmpty()
                                      ? target.targetTable
                                      : (target.targetSchema + QLatin1Char('.') + target.targetTable);
        targetSummary = target.targetColumn.isEmpty()
                            ? fullTable
                            : (fullTable + QLatin1Char('.') + target.targetColumn);
    }
    auto *targetLabel = new QLabel(targetSummary.isEmpty()
                                       ? trText(QStringLiteral("未提供目标表元数据"))
                                       : targetSummary,
                                   headerCard);
    if (!targetSummary.isEmpty())
        targetLabel->setProperty("i18nSkip", true);
    targetLabel->setProperty("muted", true);
    headerLayout->addWidget(targetLabel, 1);
    root->addWidget(headerCard);

    auto *bodyCard = new QFrame(&dialog);
    auto *bodyLayout = new QVBoxLayout(bodyCard);
    bodyLayout->setContentsMargins(12, 12, 12, 12);
    bodyLayout->setSpacing(8);

    auto *searchRow = new QHBoxLayout();
    searchRow->setSpacing(8);
    auto *filterEdit = new TextInput(bodyCard);
    filterEdit->setObjectName(QStringLiteral("typedFkFilterInput"));
    filterEdit->setPlaceholderText(trText(QStringLiteral("输入关键字筛选关联记录")));
    filterEdit->setText(lineEdit->text());
    auto *searchBtn = new PushButton(trText(QStringLiteral("搜索")), bodyCard);
    searchBtn->setEnabled(bool(fkLookupCallback_));
    searchRow->addWidget(filterEdit, 1);
    searchRow->addWidget(searchBtn);
    bodyLayout->addLayout(searchRow);

    auto *table = new QTableWidget(bodyCard);
    table->setObjectName(QStringLiteral("typedFkLookupTable"));
    configureLookupTable(table);
    bodyLayout->addWidget(table, 1);

    auto *statusLabel = new SingleLineStatusLabel(bodyCard);
    if (!fkLookupCallback_) {
        statusLabel->setText(trText(QStringLiteral("未连接外键查询回调，请直接手动输入键值")));
    } else {
        statusLabel->setText(trText(QStringLiteral("点击搜索或等待关联记录加载")));
    }
    bodyLayout->addWidget(statusLabel);
    root->addWidget(bodyCard, 1);

    auto *footer = new QHBoxLayout();
    footer->setSpacing(8);
    footer->addStretch(1);
    auto *cancelBtn = new PushButton(trText(QStringLiteral("取消")), &dialog);
    auto *chooseBtn = new PushButton(trText(QStringLiteral("选择")), &dialog);
    chooseBtn->setProperty("primary", true);
    chooseBtn->setEnabled(false);
    connect(cancelBtn, &QPushButton::clicked, &dialog, &QDialog::reject);
    connect(chooseBtn, &QPushButton::clicked, &dialog, &QDialog::accept);
    footer->addWidget(cancelBtn);
    footer->addWidget(chooseBtn);
    root->addLayout(footer);

    connect(table, &QTableWidget::itemSelectionChanged, &dialog, [table, chooseBtn] {
        chooseBtn->setEnabled(table->currentRow() >= 0);
    });
    connect(table, &QTableWidget::cellDoubleClicked, &dialog, [&dialog](int, int) {
        dialog.accept();
    });

    auto triggerSearch = [this, &dialog, table, statusLabel, filterEdit, target] {
        if (!fkLookupCallback_)
            return;
        statusLabel->setText(trText(QStringLiteral("正在查询关联记录")));
        QPointer<QDialog> dlgPtr(&dialog);
        QPointer<QTableWidget> tablePtr(table);
        QPointer<SingleLineStatusLabel> statusPtr(statusLabel);
        const QString filterText = filterEdit->text().trimmed();
        try {
            fkLookupCallback_(target, filterText,
                              [dlgPtr, tablePtr, statusPtr](QVector<QPair<QString, QString>> rows) {
                                  if (!dlgPtr)
                                      return;
                                  QMetaObject::invokeMethod(
                                      dlgPtr.data(),
                                      [dlgPtr, tablePtr, statusPtr, rows = std::move(rows)]() {
                                          if (!dlgPtr || !tablePtr || !statusPtr)
                                              return;
                                          tablePtr->setRowCount(int(rows.size()));
                                          for (int r = 0; r < int(rows.size()); ++r) {
                                              auto *keyItem = new QTableWidgetItem(rows.at(r).first);
                                              auto *labelItem = new QTableWidgetItem(rows.at(r).second);
                                              tablePtr->setItem(r, 0, keyItem);
                                              tablePtr->setItem(r, 1, labelItem);
                                          }
                                          statusPtr->setText(
                                              trText(QStringLiteral("已加载 %1 条关联记录"))
                                                  .arg(int(rows.size())));
                                      },
                                      Qt::QueuedConnection);
                              });
        } catch (const std::exception &e) {
            statusLabel->setText(trText(QStringLiteral("查询关联记录失败：%1"))
                                     .arg(QString::fromUtf8(e.what())));
            setStatusLabelTone(statusLabel, QStringLiteral("error"));
        } catch (...) {
            statusLabel->setText(trText(QStringLiteral("查询关联记录失败")));
            setStatusLabelTone(statusLabel, QStringLiteral("error"));
        }
    };

    connect(searchBtn, &QPushButton::clicked, &dialog, triggerSearch);
    connect(filterEdit, &QLineEdit::returnPressed, &dialog, triggerSearch);

    auto restyleCards = [headerCard, bodyCard] {
        styleCardPanel(headerCard);
        styleCardPanel(bodyCard);
    };
    restyleCards();
    applyTheme(&dialog);
    bindThemeRefresh(&dialog, restyleCards);

    if (fkLookupCallback_)
        triggerSearch();

    QPointer<QWidget> containerPtr(container);
    QPointer<QLineEdit> linePtr(lineEdit);
    modalDialogOpen_ = true;
    const int rc = dialog.exec();
    modalDialogOpen_ = false;

    if (rc == QDialog::Accepted && containerPtr && linePtr) {
        const int row = table->currentRow();
        if (row >= 0 && table->item(row, 0)) {
            linePtr->setText(table->item(row, 0)->text());
            linePtr->setModified(true);
            markEditorDirty(containerPtr.data(), false);
        }
    }
}

} // namespace quesail::ui
