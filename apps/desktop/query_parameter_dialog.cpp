#include "query_parameter_dialog.hpp"
#include "quesail/i18n.hpp"
#include "components.hpp"
#include "database_action_form.hpp"
#include "editor.hpp"
#include "ui_motion.hpp"

#include <QDialogButtonBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QVBoxLayout>

namespace quesail::ui {
namespace {
using Type = QueryParameterType;

QString example(Type type) {
    switch (type) {
    case Type::Integer: return QStringLiteral("例如 42");
    case Type::ExactNumber: return QStringLiteral("例如 12.345");
    case Type::Real: return QStringLiteral("例如 1.5e3");
    case Type::Boolean: return QStringLiteral("true / false");
    case Type::Date: return QStringLiteral("YYYY-MM-DD");
    case Type::Time: return QStringLiteral("HH:MM:SS");
    case Type::Timestamp: return QStringLiteral("YYYY-MM-DDTHH:MM:SS");
    case Type::Binary: return QStringLiteral("例如 00ABFF");
    default: return {};
    }
}

Select *makeHistoryValueCombo(QWidget *parent,
                              const QString &paramName,
                              Type inferredType,
                              const SqlParamHistoryStore &history,
                              std::optional<SqlParamHistoryEntry> *lastOut = nullptr) {
    auto *combo = new Select(parent);
    combo->setObjectName(QStringLiteral("queryParameterValue"));
    combo->setProperty("databaseActionInput", true);
    combo->setEditable(true);
    combo->setInsertPolicy(QComboBox::NoInsert);
    combo->setAccessibleName(quesail::trText(QStringLiteral("%1 值")).arg(paramName));
    if (auto *edit = combo->lineEdit()) {
        edit->setMaxLength(512 * 1024);
        edit->setPlaceholderText(example(inferredType));
    }
    const auto recents = history.recentEntries(paramName);
    for (const auto &entry : recents) {
        const QString display = entry.isNull ? QStringLiteral("NULL") : entry.value;
        combo->addItem(display, entry.value);
    }
    if (!recents.isEmpty()) {
        if (lastOut)
            *lastOut = recents.first();
        combo->setEditText(recents.first().isNull ? QString() : recents.first().value);
    } else {
        combo->setEditText(QString());
    }
    return combo;
}

Select *makeParamTypeCombo(QWidget *parent, const QString &paramName, Type initialType) {
    auto *type = new Select(parent);
    type->setObjectName(QStringLiteral("queryParameterType"));
    type->setAccessibleName(quesail::trText(QStringLiteral("%1 类型")).arg(paramName));
    type->addItem(quesail::trText(QStringLiteral("待指定")), int(Type::Unknown));
    for (const auto item : {Type::Text, Type::Integer, Type::ExactNumber, Type::Real, Type::Boolean,
                            Type::Date, Type::Time, Type::Timestamp, Type::Binary}) {
        type->addItem(queryParameterTypeName(item), int(item));
    }
    type->setCurrentIndex(type->findData(int(initialType)));
    return type;
}

} // namespace

std::optional<QVector<QVariant>> promptQueryParameters(QWidget* owner, const QVector<QueryParameter>& parameters) {
    SqlParamHistoryStore history;
    Dialog dialog(owner);
    dialog.setObjectName(QStringLiteral("queryParameterDialog"));
    dialog.setWindowTitle(quesail::trText(QStringLiteral("绑定 SQL 参数")));
    dialog.resize(890, qMin(620, 240 + int(parameters.size()) * 44));
    auto* layout = databaseActionForm::layout(
        dialog,
        quesail::trText(QStringLiteral("绑定 SQL 参数")),
        quesail::trText(QStringLiteral("输入参数值后执行。勾选 NULL 可传入空值，历史值会自动记忆（敏感字段除外）。")),
        QStringLiteral("sliders-horizontal"));

    auto* panel = databaseActionForm::panel(layout, "databaseActionPanel", 1);
    auto* scroll = new QScrollArea(&dialog);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->viewport()->setAutoFillBackground(false);
    auto* page = new QWidget(scroll);
    auto* grid = new QGridLayout(page);
    grid->setContentsMargins(2, 4, 4, 4);
    grid->setHorizontalSpacing(10);
    grid->setVerticalSpacing(8);
    grid->setColumnStretch(3, 1);
    const QStringList headings{
        quesail::trText(QStringLiteral("参数")),
        quesail::trText(QStringLiteral("位置")),
        quesail::trText(QStringLiteral("类型")),
        quesail::trText(QStringLiteral("值")),
        quesail::trText(QStringLiteral("NULL"))
    };
    for (int column = 0; column < int(headings.size()); ++column) {
        auto* heading = new QLabel(headings.at(column), page);
        heading->setObjectName(QStringLiteral("databaseActionSection"));
        grid->addWidget(heading, 0, column);
    }
    scroll->setWidget(page);
    panel->addWidget(scroll, 1);
    auto* error = databaseActionForm::message({});
    error->setObjectName(QStringLiteral("queryParameterInputError"));
    error->setProperty("sqlSeverity", QStringLiteral("error"));
    layout->addWidget(error);

    struct Input { Select* type; Select* value; CheckBox* isNull; };
    QVector<Input> inputs;
    inputs.reserve(parameters.size());
    for (const auto& parameter : parameters) {
        const int row = int(inputs.size()) + 1;
        auto* name = new QLabel(parameter.name, page);
        name->setTextFormat(Qt::PlainText);
        name->setToolTip(parameter.name);
        name->setMaximumWidth(220);
        name->setWordWrap(true);
        std::optional<SqlParamHistoryEntry> last;
        auto* value = makeHistoryValueCombo(page, parameter.name, parameter.type, history, &last);
        const Type initType = (parameter.type == Type::Unknown && last.has_value()) ? last->type : parameter.type;
        auto* type = makeParamTypeCombo(page, parameter.name, initType);
        type->setToolTip(parameter.evidence.isEmpty()
                             ? quesail::trText(QStringLiteral("SQL 和本地元数据无法确定类型，请选择"))
                             : parameter.evidence);
        auto* isNull = new CheckBox(page);
        isNull->setObjectName(QStringLiteral("queryParameterNull"));
        isNull->setAccessibleName(quesail::trText(QStringLiteral("%1 为 NULL")).arg(parameter.name));
        if (last.has_value() && last->isNull) {
            isNull->setChecked(true);
            value->setDisabled(true);
        }
        QObject::connect(type, qOverload<int>(&QComboBox::currentIndexChanged), value, [type, value] {
            if (auto *edit = value->lineEdit())
                edit->setPlaceholderText(example(Type(type->currentData().toInt())));
        });
        QObject::connect(isNull, &QCheckBox::toggled, value, &QWidget::setDisabled);
        const auto locationText = [](const QueryParameterLocation& location) {
            return quesail::trText(QStringLiteral("第 %1 条 · %2:%3"))
                .arg(location.statement)
                .arg(location.line)
                .arg(location.byteColumn);
        };
        auto location = locationText(parameter.locations.front());
        if (parameter.locations.size() > 1)
            location += QStringLiteral(" +%1").arg(parameter.locations.size() - 1);
        auto* places = new QLabel(location, page);
        QStringList references;
        for (const auto& reference : parameter.locations.mid(0, 20))
            references << locationText(reference);
        places->setToolTip(quesail::trText(QStringLiteral("行号:字节列，以本次执行的 SQL 为起点\n%1")).arg(references.join('\n')));
        grid->addWidget(name, row, 0);
        grid->addWidget(places, row, 1);
        grid->addWidget(type, row, 2);
        grid->addWidget(value, row, 3);
        grid->addWidget(isNull, row, 4, Qt::AlignHCenter);
        inputs << Input{type, value, isNull};
    }
    grid->setRowStretch(int(inputs.size()) + 1, 1);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, &dialog);
    auto* clearHistoryBtn = new PushButton(quesail::trText(QStringLiteral("清空历史")), buttons);
    clearHistoryBtn->setObjectName(QStringLiteral("clearQueryParameterHistory"));
    QObject::connect(clearHistoryBtn, &QPushButton::clicked, &dialog, [&] {
        history.clearAll();
        for (const auto& input : inputs) {
            const QSignalBlocker b(input.value);
            const QString keep = input.value->currentText();
            input.value->clear();
            input.value->setEditText(keep);
        }
    });
    auto* run = new PushButton(quesail::trText(QStringLiteral("执行")), buttons);
    run->setObjectName(QStringLiteral("confirmQueryParameterBindings"));
    run->setProperty("primary", true);
    run->setDefault(true);
    buttons->button(QDialogButtonBox::Cancel)->setText(quesail::trText(QStringLiteral("取消")));
    buttons->addButton(clearHistoryBtn, QDialogButtonBox::ResetRole);
    buttons->addButton(run, QDialogButtonBox::AcceptRole);
    layout->addWidget(buttons);

    QVector<QVariant> values;
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        values.clear();
        qint64 bytes = 0;
        for (int i = 0; i < int(inputs.size()); ++i) {
            const auto& input = inputs.at(i);
            const auto type = Type(input.type->currentData().toInt());
            const auto text = input.value->currentText();
            const auto parsed = parseQueryParameterValue(type, text, input.isNull->isChecked());
            if (!parsed) {
                error->setText(type == Type::Unknown
                    ? quesail::trText(QStringLiteral("请选择 %1 的类型")).arg(parameters.at(i).name)
                    : quesail::trText(QStringLiteral("%1 的值不符合「%2」格式")).arg(parameters.at(i).name, queryParameterTypeName(type)));
                auto* field = type == Type::Unknown ? static_cast<QWidget*>(input.type) : static_cast<QWidget*>(input.value);
                scroll->ensureWidgetVisible(field);
                field->setFocus();
                return;
            }
            if (!input.isNull->isChecked()) bytes += qint64(text.size()) * 2;
            if (bytes > 8 * 1024 * 1024) {
                error->setText(quesail::trText(QStringLiteral("本批参数超过 8 MiB，请分批执行")));
                return;
            }
            values << *parsed;
        }
        for (int i = 0; i < int(inputs.size()); ++i) {
            const auto& input = inputs.at(i);
            SqlParamHistoryEntry entry;
            entry.value = input.value->currentText();
            entry.type = Type(input.type->currentData().toInt());
            entry.isNull = input.isNull->isChecked();
            history.recordEntry(parameters.at(i).name, entry);
        }
        dialog.accept();
    });
    if (!inputs.isEmpty()) {
        if (parameters.front().type == Type::Unknown) inputs.front().type->setFocus();
        else inputs.front().value->setFocus();
    }
    if (dialog.exec() != QDialog::Accepted) return {};
    return values;
}

std::optional<TemplateParamPromptResult> promptTemplateSqlParameters(
    QWidget *owner,
    DatabaseKind driver,
    const QString &sql,
    const QVector<SqlTemplateParam> &params,
    const SqlTemplateScanOptions &options) {
    if (params.isEmpty())
        return std::nullopt;

    SqlParamHistoryStore history;
    Dialog dialog(owner);
    dialog.setObjectName(QStringLiteral("templateSqlParameterDialog"));
    dialog.setWindowTitle(quesail::trText(QStringLiteral("填写 SQL 占位符参数")));
    dialog.resize(920, qMin(680, 320 + int(params.size()) * 44));
    auto *layout = databaseActionForm::layout(
        dialog,
        quesail::trText(QStringLiteral("填写 SQL 占位符参数")),
        quesail::trText(QStringLiteral("已识别 :param / {{param}} / ${param} 占位符。敏感字段不会写入历史记录。")),
        QStringLiteral("sliders-horizontal"));

    auto *panel = databaseActionForm::panel(layout, "databaseActionPanel", 1);
    auto *scroll = new QScrollArea(&dialog);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->viewport()->setAutoFillBackground(false);
    auto *page = new QWidget(scroll);
    auto *grid = new QGridLayout(page);
    grid->setContentsMargins(2, 4, 4, 4);
    grid->setHorizontalSpacing(10);
    grid->setVerticalSpacing(8);
    grid->setColumnStretch(3, 1);

    const QStringList headings{
        quesail::trText(QStringLiteral("参数")),
        quesail::trText(QStringLiteral("位置")),
        quesail::trText(QStringLiteral("类型")),
        quesail::trText(QStringLiteral("值")),
        quesail::trText(QStringLiteral("NULL")),
        quesail::trText(QStringLiteral("原始表达式"))
    };
    for (int col = 0; col < int(headings.size()); ++col) {
        auto *heading = new QLabel(headings.at(col), page);
        heading->setObjectName(QStringLiteral("databaseActionSection"));
        grid->addWidget(heading, 0, col);
    }
    scroll->setWidget(page);
    panel->addWidget(scroll, 1);

    auto *previewToggle = new QToolButton(&dialog);
    previewToggle->setObjectName(QStringLiteral("toggleTemplateSqlPreview"));
    previewToggle->setText(quesail::trText(QStringLiteral("SQL 预览")));
    previewToggle->setCheckable(true);
    previewToggle->setChecked(true);
    layout->addWidget(previewToggle, 0, Qt::AlignLeft);

    auto *previewView = new SqlReadOnlyView(&dialog);
    previewView->setObjectName(QStringLiteral("templateSqlPreview"));
    previewView->setFixedHeight(130);
    layout->addWidget(previewView);

    auto *error = databaseActionForm::message({});
    error->setObjectName(QStringLiteral("queryParameterInputError"));
    error->setProperty("sqlSeverity", QStringLiteral("error"));
    layout->addWidget(error);

    struct RowInput {
        SqlTemplateParam param;
        Select *type = nullptr;
        Select *value = nullptr;
        CheckBox *isNull = nullptr;
        CheckBox *rawExpr = nullptr;
    };
    QVector<RowInput> inputs;
    inputs.reserve(params.size());

    for (const auto &param : params) {
        const int row = int(inputs.size()) + 1;
        auto *name = new QLabel(sqlParamSyntaxBadge(param), page);
        name->setTextFormat(Qt::PlainText);
        name->setProperty("badgeKind", QStringLiteral("default"));
        name->setToolTip(quesail::trText(QStringLiteral("引用 %1 次")).arg(param.occurrenceCount));

        QString loc = quesail::trText(QStringLiteral("第 %1 行:%2")).arg(param.firstLine).arg(param.firstColumn);
        if (param.occurrenceCount > 1)
            loc += QStringLiteral(" x%1").arg(param.occurrenceCount);
        auto *locLabel = new QLabel(loc, page);
        locLabel->setObjectName(QStringLiteral("muted"));

        std::optional<SqlParamHistoryEntry> last;
        auto *value = makeHistoryValueCombo(page, param.name, param.inferredType, history, &last);
        const Type initType = last.has_value() ? last->type : param.inferredType;
        auto *type = makeParamTypeCombo(page, param.name, initType == Type::Unknown ? Type::Text : initType);
        auto *isNull = new CheckBox(page);
        isNull->setAccessibleName(quesail::trText(QStringLiteral("%1 为 NULL")).arg(param.name));
        auto *rawExpr = new CheckBox(page);
        rawExpr->setAccessibleName(quesail::trText(QStringLiteral("%1 作为原始 SQL 表达式")).arg(param.name));
        if (last.has_value()) {
            isNull->setChecked(last->isNull);
            rawExpr->setChecked(last->rawExpression && !last->isNull);
            value->setDisabled(last->isNull);
        }

        grid->addWidget(name, row, 0);
        grid->addWidget(locLabel, row, 1);
        grid->addWidget(type, row, 2);
        grid->addWidget(value, row, 3);
        grid->addWidget(isNull, row, 4, Qt::AlignHCenter);
        grid->addWidget(rawExpr, row, 5, Qt::AlignHCenter);
        inputs.append(RowInput{param, type, value, isNull, rawExpr});
    }
    grid->setRowStretch(int(inputs.size()) + 1, 1);

    auto collectValues = [&](bool strict, QHash<QString, QVariant> &vals,
                             QHash<QString, Type> &types, QSet<QString> &raws,
                             QString *errMsg = nullptr) -> bool {
        vals.clear();
        types.clear();
        raws.clear();
        for (const auto &in : inputs) {
            const Type t = Type(in.type->currentData().toInt());
            types.insert(in.param.name, t);
            if (in.isNull->isChecked()) {
                vals.insert(in.param.name, QVariant());
                continue;
            }
            const QString text = in.value->currentText();
            if (in.rawExpr->isChecked()) {
                raws.insert(in.param.name);
                vals.insert(in.param.name, text);
                continue;
            }
            const auto parsed = parseQueryParameterValue(t == Type::Unknown ? Type::Text : t, text, false);
            if (!parsed) {
                if (strict) {
                    if (errMsg) {
                        *errMsg = quesail::trText(QStringLiteral("%1 的值不符合「%2」格式"))
                                      .arg(in.param.name, queryParameterTypeName(t));
                    }
                    return false;
                }
                vals.insert(in.param.name, text);
                continue;
            }
            vals.insert(in.param.name, *parsed);
        }
        return true;
    };

    auto updatePreview = [&] {
        QHash<QString, QVariant> vals;
        QHash<QString, Type> types;
        QSet<QString> raws;
        collectValues(false, vals, types, raws);
        previewView->setPlainText(renderTemplateSqlParameters(driver, sql, vals, types, raws, options));
    };

    for (const auto &in : inputs) {
        QObject::connect(in.type, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, [&, in] {
            if (auto *edit = in.value->lineEdit())
                edit->setPlaceholderText(example(Type(in.type->currentData().toInt())));
            updatePreview();
        });
        QObject::connect(in.value, &QComboBox::currentTextChanged, &dialog, updatePreview);
        QObject::connect(in.isNull, &QCheckBox::toggled, &dialog, [&, in](bool checked) {
            in.value->setDisabled(checked);
            if (checked)
                in.rawExpr->setChecked(false);
            in.rawExpr->setDisabled(checked);
            updatePreview();
        });
        QObject::connect(in.rawExpr, &QCheckBox::toggled, &dialog, updatePreview);
    }
    QObject::connect(previewToggle, &QToolButton::toggled, &dialog, [previewView](bool on) {
        animateCollapsibleWidget(previewView, on);
    });
    updatePreview();

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, &dialog);
    auto *clearHistoryBtn = new PushButton(quesail::trText(QStringLiteral("清空历史")), buttons);
    clearHistoryBtn->setObjectName(QStringLiteral("clearQueryParameterHistory"));
    QObject::connect(clearHistoryBtn, &QPushButton::clicked, &dialog, [&] {
        history.clearAll();
        for (const auto &in : inputs) {
            const QSignalBlocker b(in.value);
            const QString keep = in.value->currentText();
            in.value->clear();
            in.value->setEditText(keep);
        }
    });
    auto *run = new PushButton(quesail::trText(QStringLiteral("执行")), buttons);
    run->setObjectName(QStringLiteral("confirmQueryParameterBindings"));
    run->setProperty("primary", true);
    run->setDefault(true);
    buttons->button(QDialogButtonBox::Cancel)->setText(quesail::trText(QStringLiteral("取消")));
    buttons->addButton(clearHistoryBtn, QDialogButtonBox::ResetRole);
    buttons->addButton(run, QDialogButtonBox::AcceptRole);
    layout->addWidget(buttons);

    TemplateParamPromptResult result;
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        QHash<QString, QVariant> vals;
        QHash<QString, Type> types;
        QSet<QString> raws;
        QString errMsg;
        if (!collectValues(true, vals, types, raws, &errMsg)) {
            error->setText(errMsg);
            return;
        }
        result.values = vals;
        result.renderedSql = renderTemplateSqlParameters(driver, sql, vals, types, raws, options);
        for (const auto &in : inputs) {
            SqlParamHistoryEntry entry;
            entry.value = in.value->currentText();
            entry.type = Type(in.type->currentData().toInt());
            entry.isNull = in.isNull->isChecked();
            entry.rawExpression = in.rawExpr->isChecked();
            history.recordEntry(in.param.name, entry);
        }
        dialog.accept();
    });

    if (!inputs.isEmpty())
        inputs.first().value->setFocus();
    if (dialog.exec() != QDialog::Accepted)
        return std::nullopt;
    return result;
}

} // namespace quesail::ui
