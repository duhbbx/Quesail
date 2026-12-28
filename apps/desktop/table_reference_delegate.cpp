// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "table_reference_delegate.hpp"

#include "chrome_buttons.hpp"
#include "table_object_model.hpp"
#include "quesail/i18n.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/sql.hpp"
#include "quesail/table_design.hpp"

#include <QLineEdit>
#include <QRegularExpression>
#include <QTimer>
#include <algorithm>

namespace quesail::ui {
namespace {

using K = quesail::DatabaseKind;
using O = quesail::TableObjectKind;

int lastTopLevelCommaPos(const QString &text) {
    int depth = 0;
    bool inSingle = false;
    bool inDouble = false;
    bool inBacktick = false;
    bool inBracket = false;
    int lastComma = -1;
    for (int i = 0; i < int(text.size()); ++i) {
        const QChar ch = text.at(i);
        if (inSingle) {
            if (ch == QLatin1Char('\'')) {
                if (i + 1 < int(text.size()) && text.at(i + 1) == QLatin1Char('\'')) ++i;
                else inSingle = false;
            }
            continue;
        }
        if (inDouble) {
            if (ch == QLatin1Char('"')) {
                if (i + 1 < int(text.size()) && text.at(i + 1) == QLatin1Char('"')) ++i;
                else inDouble = false;
            }
            continue;
        }
        if (inBacktick) {
            if (ch == QLatin1Char('`')) {
                if (i + 1 < int(text.size()) && text.at(i + 1) == QLatin1Char('`')) ++i;
                else inBacktick = false;
            }
            continue;
        }
        if (inBracket) {
            if (ch == QLatin1Char(']')) {
                if (i + 1 < int(text.size()) && text.at(i + 1) == QLatin1Char(']')) ++i;
                else inBracket = false;
            }
            continue;
        }
        if (ch == QLatin1Char('\'')) inSingle = true;
        else if (ch == QLatin1Char('"')) inDouble = true;
        else if (ch == QLatin1Char('`')) inBacktick = true;
        else if (ch == QLatin1Char('[')) inBracket = true;
        else if (ch == QLatin1Char('(')) ++depth;
        else if (ch == QLatin1Char(')') && depth > 0) --depth;
        else if (ch == QLatin1Char(',') && depth == 0) lastComma = i;
    }
    return lastComma;
}

QString stripIdentifierQuotes(QString token) {
    token = token.trimmed();
    while (!token.isEmpty() &&
           (token.front() == QLatin1Char('`') || token.front() == QLatin1Char('"') ||
            token.front() == QLatin1Char('['))) {
        token.remove(0, 1);
    }
    while (!token.isEmpty() &&
           (token.back() == QLatin1Char('`') || token.back() == QLatin1Char('"') ||
            token.back() == QLatin1Char(']'))) {
        token.chop(1);
    }
    return token.trimmed();
}

} // namespace

ReferenceSelect::ReferenceSelect(Mode mode, K driver, QWidget *parent)
    : Select(parent), mode_(mode), driver_(driver) {
    setObjectName(QStringLiteral("tableReferenceSelect"));
    setSearchMode(SearchMode::Never);
    setEditable(true);
    setInsertPolicy(QComboBox::NoInsert);
    if (mode_ == Fields || mode_ == IndexTerms)
        setToolTip(quesail::trText(QStringLiteral("按顺序选择多个字段。再次选择同一字段可移除。")));
    if (mode_ == Expression)
        setToolTip(quesail::trText(QStringLiteral("可从下拉列表插入字段，并继续编辑表达式。")));

    enableInlineFilter(true);
    setInlineFilterQueryExtractor([this](const QString &raw) { return extractFilterQuery(raw); });
    setInlineFilterItemActivated([this](int sourceRow) {
        if (sourceRow < 0 || sourceRow >= count())
            return false;
        const QString choice = itemData(sourceRow).toString();
        if (mode_ == Single) {
            setValue(choice);
            return false;
        }
        handlingInlineActivation_ = true;
        ignoredLastActivation_ = false;
        applyChoice(choice, true);
        emit activated(sourceRow);
        handlingInlineActivation_ = false;
        if (mode_ == Expression || (mode_ == IndexTerms && driver_ == K::ArgoDb)) {
            hideInlineFilterPopup();
        } else {
            lastToggledValue_ = value_;
            refreshInlineFilterPopup(false);
        }
        return true;
    });

    connect(lineEdit(), &QLineEdit::textEdited, this, [this](const QString &text) {
        value_ = text;
        lastToggledValue_.clear();
    });
    connect(this, QOverload<int>::of(&QComboBox::activated), this, [this](int index) {
        if (handlingInlineActivation_)
            return;
        ignoredLastActivation_ = false;
        const QString choice = itemData(index).toString();
        if (mode_ == Single) {
            setValue(choice);
            return;
        }
        // Ignore QComboBoxPrivate::editingFinished() activations triggered on focusOut / openPopup;
        // multi-column toggling and expression insertion only apply when an item is chosen from the popup.
        const bool fromPopup = allowActivatedFromPopup_;
        allowActivatedFromPopup_ = false;
        if (!fromPopup) {
            ignoredLastActivation_ = true;
            return;
        }
        applyChoice(choice, false);
    });
}

QString ReferenceSelect::extractFilterQuery(const QString &rawText) const {
    if (!lastToggledValue_.isEmpty() && rawText == lastToggledValue_)
        return {};
    if (mode_ == Single)
        return rawText.trimmed();
    if (mode_ == Fields || mode_ == IndexTerms) {
        const int comma = lastTopLevelCommaPos(rawText);
        const QString tail = comma >= 0 ? rawText.mid(comma + 1) : rawText;
        return stripIdentifierQuotes(tail);
    }
    static const QRegularExpression trailingIdent(QStringLiteral("([A-Za-z0-9_$]+)$"));
    const auto match = trailingIdent.match(rawText);
    return match.hasMatch() ? match.captured(1) : QString{};
}

void ReferenceSelect::applyChoice(const QString &choice, bool stripTrailingPartial) {
    const auto columnMatches = [this](const QString &a, const QString &b) {
        return a.compare(b, quesail::tableColumnsCaseInsensitive(driver_)
                                ? Qt::CaseInsensitive
                                : Qt::CaseSensitive) == 0;
    };

    if (mode_ == Fields || mode_ == IndexTerms) {
        if (mode_ == IndexTerms && driver_ == K::ArgoDb) {
            setValue(quesail::quoteIdentifier(choice, driver_));
            return;
        }
        QString cleaned = value_.trimmed();
        while (!cleaned.isEmpty() && (cleaned.back().isSpace() || cleaned.back() == QLatin1Char(',')))
            cleaned.chop(1);
        cleaned = cleaned.trimmed();

        if (stripTrailingPartial && !cleaned.isEmpty()) {
            const int comma = lastTopLevelCommaPos(cleaned);
            const QString tailRaw = comma >= 0 ? cleaned.mid(comma + 1) : cleaned;
            const QString tailUnquoted = stripIdentifierQuotes(tailRaw);
            bool matchesKnown = false;
            if (!tailUnquoted.isEmpty()) {
                for (int i = 0; i < count(); ++i) {
                    if (columnMatches(itemData(i).toString(), tailUnquoted)) {
                        matchesKnown = true;
                        break;
                    }
                }
            }
            if (!matchesKnown && !tailUnquoted.isEmpty()) {
                cleaned = comma >= 0 ? cleaned.left(comma).trimmed() : QString{};
            }
        }

        try {
            auto fields = quesail::parseIdentifierList(cleaned, driver_);
            QStringList deduped;
            deduped.reserve(fields.size() + 1);
            bool removed = false;
            for (const auto &f : std::as_const(fields)) {
                if (columnMatches(f, choice)) {
                    removed = true;
                    continue;
                }
                if (std::none_of(deduped.cbegin(), deduped.cend(),
                                 [&](const QString &present) { return columnMatches(present, f); })) {
                    deduped << f;
                }
            }
            if (!removed)
                deduped << choice;
            setValue(mode_ == Fields ? tableFieldListText(deduped, driver_)
                                     : quesail::formatIdentifierList(deduped, driver_));
            return;
        } catch (const std::exception &) {
            if (mode_ == Fields) {
                setValue(value_);
                return;
            }
            const QByteArray bytes = cleaned.toUtf8();
            const auto lexed = quesail::sql::lex(
                std::string_view(bytes.constData(), bytes.size()), quesail::scriptDialect(driver_));
            if (lexed.diagnostics.empty()) {
                QStringList segments;
                int depth = 0;
                int segStart = 0;
                for (const auto &t : lexed.tokens) {
                    const QString tokText = QString::fromUtf8(bytes.mid(int(t.begin), int(t.end - t.begin)));
                    if (t.kind == quesail::sql::TokenKind::Symbol) {
                        if (tokText == QLatin1String("(") || tokText == QLatin1String("[")) {
                            ++depth;
                        } else if ((tokText == QLatin1String(")") || tokText == QLatin1String("]")) && depth > 0) {
                            --depth;
                        } else if (tokText == QLatin1String(",") && depth == 0) {
                            const QString seg = QString::fromUtf8(bytes.mid(segStart, int(t.begin) - segStart)).trimmed();
                            if (!seg.isEmpty())
                                segments << seg;
                            segStart = int(t.end);
                        }
                    }
                }
                const QString tail = QString::fromUtf8(bytes.mid(segStart)).trimmed();
                if (!tail.isEmpty())
                    segments << tail;
                bool removed = false;
                QStringList updated;
                updated.reserve(segments.size() + 1);
                for (const auto &seg : std::as_const(segments)) {
                    const QStringList cols = quesail::extractIndexKeyColumnNames(seg, driver_);
                    if (cols.size() == 1 && columnMatches(cols.front(), choice)) {
                        removed = true;
                        continue;
                    }
                    updated << seg;
                }
                if (!removed)
                    updated << quesail::quoteIdentifier(choice, driver_);
                setValue(updated.join(QStringLiteral(", ")));
                return;
            }
        }
    }

    const QString quoted = quesail::quoteIdentifier(choice, driver_);
    if (mode_ == Expression && stripTrailingPartial) {
        static const QRegularExpression trailingIdent(QStringLiteral("([A-Za-z0-9_$]+)$"));
        const auto match = trailingIdent.match(value_);
        if (match.hasMatch()) {
            setValue(value_.left(match.capturedStart(1)) + quoted);
            return;
        }
    }
    const auto separator = mode_ == IndexTerms ? QStringLiteral(", ") : QStringLiteral(" ");
    setValue(value_.isEmpty() ? quoted : value_ + separator + quoted);
}

void ReferenceSelect::addChoices(QStringList choices, bool offerDefault) {
    choices.removeAll(QString{});
    choices.removeDuplicates();
    if (offerDefault && findData(QString{}) < 0)
        addItem(quesail::trText(QStringLiteral("（默认）")), QString{});
    for (const auto &choice : choices) {
        if (findData(choice) < 0)
            addItem(choice, choice);
    }
    setEditText(value_);
    refreshInlineFilterPopup(true);
}

void ReferenceSelect::showPopup() {
    Select::showPopup();
    popupShown_ = isPopupCurrentlyOpen();
}

void ReferenceSelect::hidePopup() {
    Select::hidePopup();
    const bool wasShown = popupShown_;
    popupShown_ = false;
    if (wasShown && mode_ != Single) {
        // QComboBoxPrivate::itemSelected() closes the popup just before emitting activated().
        allowActivatedFromPopup_ = true;
        QTimer::singleShot(0, this, [this] { allowActivatedFromPopup_ = false; });
    }
}

void ReferenceSelect::setValue(const QString &value) {
    value_ = value;
    setEditText(value_);
}

TableObjectDelegate::TableObjectDelegate(Populate populate, QObject *parent)
    : QStyledItemDelegate(parent), populate_(std::move(populate)) {}

QWidget *TableObjectDelegate::createEditor(QWidget *parent, const QStyleOptionViewItem &,
                                           const QModelIndex &index) const {
    const auto *model = static_cast<const TableObjectModel *>(index.model());
    const int column = index.column();
    const auto fkCaps = quesail::foreignKeyReferenceCapabilities(model->driver);
    const bool isFkRefCol = model->kind == O::ForeignKey &&
        ((column == 1 || column == 3 || column == 4) ||
         (column == 2 && fkCaps.scope != quesail::ForeignKeyReferenceScope::SameScopeOnly) ||
         (column == 10 && fkCaps.scope == quesail::ForeignKeyReferenceScope::CrossCatalogAndSchema));
    if (isFkRefCol ||
        (model->kind == O::Index && (column == 1 || (column == 4 && model->driver != K::ClickHouse))) ||
        model->isTablespaceColumn(column) ||
        (model->kind == O::Check && column == 1)) {
        const auto mode = model->isTablespaceColumn(column) ? ReferenceSelect::Single
            : model->kind == O::ForeignKey
                ? (column == 1 || column == 4 ? ReferenceSelect::Fields : ReferenceSelect::Single)
                : model->kind == O::Index && model->driver == K::Snowflake ? ReferenceSelect::Fields
                : model->kind == O::Index && column == 1 && model->driver != K::ClickHouse
                    ? ReferenceSelect::IndexTerms
                    : ReferenceSelect::Expression;
        auto *editor = new ReferenceSelect(mode, model->driver, parent);
        populate_(editor, index);
        connect(editor, QOverload<int>::of(&QComboBox::activated), this, [this, editor] {
            if (!editor->ignoredLastActivation())
                emit const_cast<TableObjectDelegate *>(this)->commitData(editor);
        });
        return editor;
    }
    const auto choices = model->choices(column);
    if (choices.isEmpty())
        return new TextInput(parent);
    auto *combo = new Select(parent);
    combo->setEditable(true);
    combo->addItems(choices);
    combo->enableInlineFilter(true);
    connect(combo, QOverload<int>::of(&QComboBox::activated), this, [this, combo] {
        emit const_cast<TableObjectDelegate *>(this)->commitData(combo);
    });
    return combo;
}

void TableObjectDelegate::setEditorData(QWidget *editor, const QModelIndex &index) const {
    if (auto *reference = dynamic_cast<ReferenceSelect *>(editor))
        reference->setValue(index.data(Qt::EditRole).toString());
    else if (auto *combo = qobject_cast<QComboBox *>(editor))
        combo->setCurrentText(index.data(Qt::EditRole).toString());
    else
        QStyledItemDelegate::setEditorData(editor, index);
}

void TableObjectDelegate::setModelData(QWidget *editor, QAbstractItemModel *model,
                                       const QModelIndex &index) const {
    if (auto *reference = dynamic_cast<ReferenceSelect *>(editor))
        model->setData(index, reference->value());
    else if (auto *combo = qobject_cast<QComboBox *>(editor))
        model->setData(index, combo->currentText());
    else
        QStyledItemDelegate::setModelData(editor, model, index);
}

} // namespace quesail::ui
