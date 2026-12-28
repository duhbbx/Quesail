#include "search_dialogs.hpp"
#include "search_index_mapping_builder.hpp"
#include "components.hpp"
#include "editor.hpp"
#include "json_code_view.hpp"
#include "message_dialog.hpp"
#include "quesail/database_types.hpp"
#include "quesail/i18n.hpp"
#include "quesail/search_index.hpp"

#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QLabel>
#include <QPushButton>
#include <QTabWidget>
#include <QTableWidget>
#include <QVBoxLayout>
#include <memory>

namespace quesail::searchui {
namespace {
using namespace quesail::ui;

SqlEditor *makeJsonEditor(QWidget *parent, const QJsonObject &initial = {},
                          SearchCompletionScope scope = SearchCompletionScope::Auto) {
    auto *editor = new SqlEditor(parent);
    editor->setDiagnosticContext(quesail::DatabaseKind::Elasticsearch);
    editor->setSearchCompletionContext({scope, {}, {}, {}});
    editor->setMinimumHeight(180);
    if (!initial.isEmpty())
        editor->setPlainText(QString::fromUtf8(QJsonDocument(initial).toJson(QJsonDocument::Indented)));
    return editor;
}

std::optional<QJsonObject> parseJsonObject(QWidget *parent, const QString &text, const QString &title) {
    QJsonParseError err{};
    const auto doc = QJsonDocument::fromJson(text.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        MessageDialog::warning(parent, title,
                               quesail::trText(QStringLiteral("JSON 对象解析失败：%1")).arg(err.errorString()));
        return std::nullopt;
    }
    return doc.object();
}

void formatJsonInEditor(QWidget *parent, SqlEditor *editor) {
    const auto parsed = parseJsonObject(parent, editor->toPlainText(), QStringLiteral("格式化 JSON"));
    if (!parsed) return;
    editor->setPlainText(QString::fromUtf8(QJsonDocument(*parsed).toJson(QJsonDocument::Indented)));
}

void editMappingRowAttributes(QWidget *parent,
                              const QString &fieldName,
                              const QString &fieldType,
                              bool hasKeywordSubfield,
                              SearchMappingFieldRow &state) {
    Dialog dialog(parent);
    const QString label = fieldName.trimmed().isEmpty() ? fieldType : fieldName.trimmed();
    dialog.setWindowTitle(quesail::trText(QStringLiteral("字段高级属性 · %1")).arg(label));
    dialog.resize(460, 320);
    auto *root = new QVBoxLayout(&dialog);
    auto *form = new QFormLayout;

    Select *searchAnalyzerSelect = nullptr;
    Select *dateFormatSelect = nullptr;
    NumberInput *dimsSpin = nullptr;
    Select *similaritySelect = nullptr;
    NumberInput *ignoreAboveSpin = nullptr;
    CheckBox *indexedCheck = nullptr;
    CheckBox *docValuesCheck = nullptr;
    TextInput *nullValueInput = nullptr;

    const bool isText = fieldType == QLatin1String("text");
    const bool isKeyword = fieldType == QLatin1String("keyword");
    const bool isDate = fieldType == QLatin1String("date");
    const bool isVector = fieldType == QLatin1String("dense_vector");
    const bool isContainer = fieldType == QLatin1String("object") || fieldType == QLatin1String("nested");

    if (isText) {
        searchAnalyzerSelect = new Select;
        for (const auto &item : searchAnalyzers())
            searchAnalyzerSelect->addItem(item.isEmpty() ? quesail::trText(QStringLiteral("默认")) : item, item);
        if (const int idx = searchAnalyzerSelect->findData(state.searchAnalyzer); idx >= 0)
            searchAnalyzerSelect->setCurrentIndex(idx);
        form->addRow(quesail::trText(QStringLiteral("检索分词器")), searchAnalyzerSelect);
    }
    if (isDate) {
        dateFormatSelect = new Select;
        dateFormatSelect->setEditable(true);
        for (const auto &fmt : searchDateFormats())
            dateFormatSelect->addItem(fmt.isEmpty() ? quesail::trText(QStringLiteral("默认")) : fmt, fmt);
        dateFormatSelect->setCurrentText(state.dateFormat);
        form->addRow(quesail::trText(QStringLiteral("日期格式")), dateFormatSelect);
    }
    if (isVector) {
        dimsSpin = new NumberInput;
        dimsSpin->setRange(0, 4096);
        dimsSpin->setValue(state.vectorDims);
        form->addRow(quesail::trText(QStringLiteral("向量维度 (dims)")), dimsSpin);

        similaritySelect = new Select;
        for (const auto &sim : searchVectorSimilarities())
            similaritySelect->addItem(sim.isEmpty() ? quesail::trText(QStringLiteral("默认")) : sim, sim);
        if (const int idx = similaritySelect->findData(state.vectorSimilarity); idx >= 0)
            similaritySelect->setCurrentIndex(idx);
        form->addRow(quesail::trText(QStringLiteral("相似度算法")), similaritySelect);
    }
    if (isKeyword || (isText && hasKeywordSubfield)) {
        ignoreAboveSpin = new NumberInput;
        ignoreAboveSpin->setRange(0, 32766);
        ignoreAboveSpin->setValue(state.ignoreAbove);
        ignoreAboveSpin->setSpecialValueText(quesail::trText(QStringLiteral("默认")));
        form->addRow(QStringLiteral("ignore_above"), ignoreAboveSpin);
    }
    if (!isContainer) {
        indexedCheck = new CheckBox(quesail::trText(QStringLiteral("参与倒排索引 (index)")));
        indexedCheck->setChecked(state.indexed);
        form->addRow(QString(), indexedCheck);
    }
    if (!isText && !isContainer) {
        docValuesCheck = new CheckBox(quesail::trText(QStringLiteral("启用列存储 (doc_values)")));
        docValuesCheck->setChecked(state.docValues);
        form->addRow(QString(), docValuesCheck);

        nullValueInput = new TextInput(state.nullValue);
        nullValueInput->setPlaceholderText(quesail::trText(QStringLiteral("可选，替代 NULL 的检索值")));
        form->addRow(QStringLiteral("null_value"), nullValueInput);
    }
    if (isContainer) {
        auto *note = new QLabel(quesail::trText(QStringLiteral("可在字段名中使用点号定义子字段，例如 %1.name。")).arg(label));
        note->setWordWrap(true);
        form->addRow(note);
    }

    root->addLayout(form);
    root->addStretch(1);

    auto *buttons = new FormButtons;
    buttons->button(FormButtons::Save)->setText(quesail::trText(QStringLiteral("应用属性")));
    root->addWidget(buttons);
    QObject::connect(buttons, &FormButtons::rejected, &dialog, &QDialog::reject);
    QObject::connect(buttons, &FormButtons::accepted, &dialog, &QDialog::accept);
    if (dialog.exec() != QDialog::Accepted) return;

    if (searchAnalyzerSelect) state.searchAnalyzer = searchAnalyzerSelect->currentData().toString();
    if (dateFormatSelect) {
        const QString rawFmt = dateFormatSelect->currentText().trimmed();
        state.dateFormat = (rawFmt == quesail::trText(QStringLiteral("默认"))) ? QString{} : rawFmt;
    }
    if (dimsSpin) state.vectorDims = dimsSpin->value();
    if (similaritySelect) state.vectorSimilarity = similaritySelect->currentData().toString();
    if (ignoreAboveSpin) state.ignoreAbove = ignoreAboveSpin->value();
    if (indexedCheck) state.indexed = indexedCheck->isChecked();
    if (docValuesCheck) state.docValues = docValuesCheck->isChecked();
    if (nullValueInput) state.nullValue = nullValueInput->text().trimmed();
}

struct MappingRowWidgets {
    std::shared_ptr<SearchMappingFieldRow> state;
};

void addMappingRow(QTableWidget *table,
                   QVector<std::shared_ptr<SearchMappingFieldRow>> *rowStates,
                   const SearchMappingFieldRow &initial = {}) {
    const int row = table->rowCount();
    table->insertRow(row);
    auto state = std::make_shared<SearchMappingFieldRow>(initial);
    if (rowStates) rowStates->append(state);

    auto *nameInput = new TextInput(initial.name);
    nameInput->setPlaceholderText(QStringLiteral("字段名，如 title 或 user.name"));

    auto *typeSelect = new Select;
    for (const auto &item : searchFieldTypes()) typeSelect->addItem(item, item);
    if (const int idx = typeSelect->findData(initial.type); idx >= 0) typeSelect->setCurrentIndex(idx);

    auto *analyzerSelect = new Select;
    for (const auto &item : searchAnalyzers())
        analyzerSelect->addItem(item.isEmpty() ? quesail::trText(QStringLiteral("默认")) : item, item);
    if (const int idx = analyzerSelect->findData(initial.analyzer); idx >= 0) analyzerSelect->setCurrentIndex(idx);

    auto *keywordCheck = new CheckBox(quesail::trText(QStringLiteral("子字段")));
    keywordCheck->setChecked(initial.addKeywordSubfield);

    auto *attrsBtn = new Button(summarizeSearchFieldRow(*state), QStringLiteral("editMappingAttrs"), QuickActionIcon::Settings);
    attrsBtn->setToolTip(summarizeSearchFieldRow(*state));

    const auto syncTypeState = [typeSelect, analyzerSelect, keywordCheck, attrsBtn, state] {
        const QString curType = typeSelect->currentData().toString();
        const bool isText = curType == QLatin1String("text");
        analyzerSelect->setEnabled(isText);
        keywordCheck->setEnabled(isText);
        if (!isText) keywordCheck->setChecked(false);
        state->type = curType;
        state->addKeywordSubfield = keywordCheck->isChecked();
        const QString summary = summarizeSearchFieldRow(*state);
        attrsBtn->setText(summary);
        attrsBtn->setToolTip(summary);
    };
    syncTypeState();
    QObject::connect(typeSelect, QOverload<int>::of(&QComboBox::currentIndexChanged), table, [syncTypeState](int) {
        syncTypeState();
    });
    QObject::connect(keywordCheck, &QCheckBox::toggled, table, [syncTypeState](bool) {
        syncTypeState();
    });
    QObject::connect(attrsBtn, &QToolButton::clicked, table, [table, nameInput, typeSelect, keywordCheck, attrsBtn, state] {
        state->name = nameInput->text().trimmed();
        state->type = typeSelect->currentData().toString();
        state->addKeywordSubfield = keywordCheck->isChecked();
        editMappingRowAttributes(table, state->name, state->type, state->addKeywordSubfield, *state);
        const QString summary = summarizeSearchFieldRow(*state);
        attrsBtn->setText(summary);
        attrsBtn->setToolTip(summary);
    });

    auto *removeBtn = new Button(QStringLiteral("删除"), QStringLiteral("removeMappingRow"), QuickActionIcon::Remove);
    QObject::connect(removeBtn, &QToolButton::clicked, table, [table, rowStates, removeBtn] {
        for (int r = 0; r < table->rowCount(); ++r) {
            if (table->cellWidget(r, 5) == removeBtn) {
                table->removeRow(r);
                if (rowStates && r < int(rowStates->size())) rowStates->removeAt(r);
                break;
            }
        }
    });
    table->setCellWidget(row, 0, nameInput);
    table->setCellWidget(row, 1, typeSelect);
    table->setCellWidget(row, 2, analyzerSelect);
    table->setCellWidget(row, 3, keywordCheck);
    table->setCellWidget(row, 4, attrsBtn);
    table->setCellWidget(row, 5, removeBtn);
}

QVector<SearchMappingFieldRow> collectTableMappingRows(
    QTableWidget *table,
    const QVector<std::shared_ptr<SearchMappingFieldRow>> &rowStates) {
    QVector<SearchMappingFieldRow> out;
    for (int row = 0; row < table->rowCount(); ++row) {
        SearchMappingFieldRow item = row < int(rowStates.size()) && rowStates.at(row)
            ? *rowStates.at(row) : SearchMappingFieldRow{};
        auto *nameEdit = qobject_cast<QLineEdit *>(table->cellWidget(row, 0));
        auto *typeCombo = qobject_cast<QComboBox *>(table->cellWidget(row, 1));
        auto *analyzerCombo = qobject_cast<QComboBox *>(table->cellWidget(row, 2));
        auto *keywordCheck = qobject_cast<QCheckBox *>(table->cellWidget(row, 3));
        item.name = nameEdit ? nameEdit->text().trimmed() : QString{};
        item.type = typeCombo ? typeCombo->currentData().toString() : QStringLiteral("text");
        item.analyzer = (analyzerCombo && item.type == QLatin1String("text"))
            ? analyzerCombo->currentData().toString() : QString{};
        item.addKeywordSubfield = keywordCheck && item.type == QLatin1String("text") && keywordCheck->isChecked();
        if (!item.name.isEmpty()) out.append(std::move(item));
    }
    return out;
}

QTableWidget *makeMappingTable(QWidget *parent) {
    auto *table = new QTableWidget(0, 6, parent);
    table->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("字段名称")),
        quesail::trText(QStringLiteral("字段类型")),
        quesail::trText(QStringLiteral("分词器")),
        QStringLiteral(".keyword"),
        quesail::trText(QStringLiteral("高级属性")),
        quesail::trText(QStringLiteral("操作"))
    });
    table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    table->horizontalHeader()->setSectionResizeMode(5, QHeaderView::ResizeToContents);
    table->verticalHeader()->setVisible(false);
    table->setSelectionMode(QAbstractItemView::NoSelection);
    return table;
}

QString readSettingString(const QJsonObject &indexSettings, const QString &flatKey, const QString &nestedKey) {
    if (indexSettings.contains(flatKey)) {
        const auto v = indexSettings.value(flatKey);
        return v.isString() ? v.toString() : QString::number(v.toInt());
    }
    QJsonObject cursor = indexSettings;
    const QStringList parts = nestedKey.split(QLatin1Char('.'));
    for (int i = 0; i < int(parts.size()) - 1; ++i) {
        if (!cursor.value(parts.at(i)).isObject()) return {};
        cursor = cursor.value(parts.at(i)).toObject();
    }
    const auto leaf = cursor.value(parts.last());
    if (leaf.isUndefined() || leaf.isNull()) return {};
    if (leaf.isBool()) return leaf.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    return leaf.isString() ? leaf.toString() : QString::number(leaf.toInt());
}
} // namespace

std::optional<QJsonObject> promptCreateSearchIndex(QWidget *parent, const QString &initialIndex) {
    Dialog dialog(parent);
    dialog.setWindowTitle(quesail::trText(QStringLiteral("新建索引")));
    dialog.resize(780, 600);
    auto *root = new QVBoxLayout(&dialog);

    auto *form = new QFormLayout;
    auto *nameInput = new TextInput(initialIndex);
    nameInput->setObjectName(QStringLiteral("esCreateIndexName"));
    nameInput->setPlaceholderText(quesail::trText(QStringLiteral("仅小写字母、数字及 _.-，如 orders-2026")));
    form->addRow(quesail::trText(QStringLiteral("索引名称")), nameInput);

    auto *shardsRow = new QHBoxLayout;
    auto *shardsSpin = new NumberInput;
    shardsSpin->setRange(1, 256);
    shardsSpin->setValue(1);
    auto *replicasSpin = new NumberInput;
    replicasSpin->setRange(0, 32);
    replicasSpin->setValue(1);
    auto *refreshInput = new TextInput(QStringLiteral("1s"));
    refreshInput->setPlaceholderText(quesail::trText(QStringLiteral("例如 1s / 5s / -1")));
    auto *dynamicSelect = new Select;
    dynamicSelect->setObjectName(QStringLiteral("esCreateDynamicPolicy"));
    dynamicSelect->addItem(quesail::trText(QStringLiteral("默认 (true)")), QString());
    dynamicSelect->addItem(quesail::trText(QStringLiteral("忽略新字段 (false)")), QStringLiteral("false"));
    dynamicSelect->addItem(quesail::trText(QStringLiteral("严格拒绝 (strict)")), QStringLiteral("strict"));
    shardsRow->addWidget(new QLabel(quesail::trText(QStringLiteral("主分片"))));
    shardsRow->addWidget(shardsSpin);
    shardsRow->addSpacing(8);
    shardsRow->addWidget(new QLabel(quesail::trText(QStringLiteral("副本数"))));
    shardsRow->addWidget(replicasSpin);
    shardsRow->addSpacing(8);
    shardsRow->addWidget(new QLabel(quesail::trText(QStringLiteral("刷新间隔"))));
    shardsRow->addWidget(refreshInput);
    shardsRow->addSpacing(8);
    shardsRow->addWidget(new QLabel(quesail::trText(QStringLiteral("动态映射"))));
    shardsRow->addWidget(dynamicSelect, 1);
    form->addRow(quesail::trText(QStringLiteral("分片与设置")), shardsRow);

    auto *aliasesInput = new TextInput;
    aliasesInput->setObjectName(QStringLiteral("esCreateIndexAliases"));
    aliasesInput->setPlaceholderText(quesail::trText(QStringLiteral("可选，多个别名用逗号分隔，如 orders-active")));
    form->addRow(quesail::trText(QStringLiteral("初始别名")), aliasesInput);
    root->addLayout(form);

    auto *tabs = new QTabWidget;
    auto *visualTab = new QWidget;
    auto *visualLayout = new QVBoxLayout(visualTab);
    auto *table = makeMappingTable(visualTab);
    QVector<std::shared_ptr<SearchMappingFieldRow>> rowStates;
    const auto loadPreset = [&](const QString &presetKey) {
        table->setRowCount(0);
        rowStates.clear();
        for (const auto &field : searchIndexPresetFields(presetKey))
            addMappingRow(table, &rowStates, field);
    };
    loadPreset(QStringLiteral("general"));

    auto *fieldBar = new QHBoxLayout;
    auto *addBtn = new Button(QStringLiteral("添加字段"), QStringLiteral("esAddMappingField"), QuickActionIcon::Add);
    auto *generalBtn = new Button(QStringLiteral("通用文档"), QStringLiteral("esPresetGeneral"), QuickActionIcon::Document);
    auto *logsBtn = new Button(QStringLiteral("日志时序"), QStringLiteral("esPresetLogs"), QuickActionIcon::Query);
    auto *cnBtn = new Button(QStringLiteral("中文全文检索"), QStringLiteral("esPresetCnSearch"), QuickActionIcon::Search);
    auto *clearBtn = new Button(QStringLiteral("清空字段"), QStringLiteral("esClearMappingFields"), QuickActionIcon::Erase);
    QObject::connect(addBtn, &QToolButton::clicked, table, [&] { addMappingRow(table, &rowStates); });
    QObject::connect(generalBtn, &QToolButton::clicked, table, [&] { loadPreset(QStringLiteral("general")); });
    QObject::connect(logsBtn, &QToolButton::clicked, table, [&] { loadPreset(QStringLiteral("logs")); });
    QObject::connect(cnBtn, &QToolButton::clicked, table, [&] { loadPreset(QStringLiteral("cn_search")); });
    QObject::connect(clearBtn, &QToolButton::clicked, table, [&] {
        table->setRowCount(0);
        rowStates.clear();
    });
    fieldBar->addWidget(addBtn);
    fieldBar->addSpacing(8);
    fieldBar->addWidget(new QLabel(quesail::trText(QStringLiteral("模板预设"))));
    fieldBar->addWidget(generalBtn);
    fieldBar->addWidget(logsBtn);
    fieldBar->addWidget(cnBtn);
    fieldBar->addStretch(1);
    fieldBar->addWidget(clearBtn);
    visualLayout->addLayout(fieldBar);
    visualLayout->addWidget(table, 1);
    tabs->addTab(visualTab, quesail::trText(QStringLiteral("可视化字段设计")));

    auto *jsonTab = new QWidget;
    auto *jsonLayout = new QVBoxLayout(jsonTab);
    auto *jsonEditor = makeJsonEditor(jsonTab);
    jsonEditor->setObjectName(QStringLiteral("esCreateIndexJson"));
    auto *formatBtn = new Button(QStringLiteral("格式化 JSON"), QStringLiteral("esFormatCreateJson"), QuickActionIcon::Format);
    QObject::connect(formatBtn, &QToolButton::clicked, jsonEditor, [&dialog, jsonEditor] {
        formatJsonInEditor(&dialog, jsonEditor);
    });
    jsonLayout->addWidget(formatBtn, 0, Qt::AlignLeft);
    jsonLayout->addWidget(jsonEditor, 1);
    tabs->addTab(jsonTab, quesail::trText(QStringLiteral("JSON 定义预览")));
    root->addWidget(tabs, 1);

    const auto buildFromForm = [&](QString *err) -> QJsonObject {
        SearchCreateIndexSpec spec;
        spec.indexName = nameInput->text().trimmed();
        spec.shards = shardsSpin->value();
        spec.replicas = replicasSpin->value();
        spec.refreshInterval = refreshInput->text().trimmed();
        spec.dynamicPolicy = dynamicSelect->currentData().toString();
        spec.aliases = aliasesInput->text().split(QLatin1Char(','), Qt::SkipEmptyParts);
        spec.fields = collectTableMappingRows(table, rowStates);
        return buildSearchCreateIndexBody(spec, err);
    };

    const auto syncJson = [&] {
        QString err;
        const auto body = buildFromForm(&err);
        if (err.isEmpty())
            jsonEditor->setPlainText(QString::fromUtf8(QJsonDocument(body).toJson(QJsonDocument::Indented)));
    };
    syncJson();
    QObject::connect(tabs, &QTabWidget::currentChanged, &dialog, [&](int index) {
        if (index == 1) syncJson();
    });

    auto *buttons = new FormButtons;
    buttons->button(FormButtons::Save)->setText(quesail::trText(QStringLiteral("创建索引")));
    root->addWidget(buttons);

    std::optional<QJsonObject> result;
    QObject::connect(buttons, &FormButtons::rejected, &dialog, &QDialog::reject);
    QObject::connect(buttons, &FormButtons::accepted, &dialog, [&] {
        QJsonObject body;
        if (tabs->currentIndex() == 1) {
            const auto parsed = parseJsonObject(&dialog, jsonEditor->toPlainText(), quesail::trText(QStringLiteral("新建索引")));
            if (!parsed) return;
            body = *parsed;
        } else {
            QString err;
            body = buildFromForm(&err);
            if (!err.isEmpty()) {
                MessageDialog::warning(&dialog, quesail::trText(QStringLiteral("字段定义无效")), err);
                return;
            }
        }
        const QJsonObject candidate{
            {"operation", QStringLiteral("createIndex")},
            {"index", nameInput->text().trimmed()},
            {"body", body}
        };
        try {
            quesail::searchIndexChange(quesail::DatabaseKind::Elasticsearch, false, candidate);
        } catch (const std::exception &ex) {
            MessageDialog::warning(&dialog, quesail::trText(QStringLiteral("索引参数无效")), QString::fromUtf8(ex.what()));
            return;
        }
        result = candidate;
        dialog.accept();
    });

    if (dialog.exec() == QDialog::Accepted) return result;
    return std::nullopt;
}

std::optional<QJsonObject> promptEditSearchSettings(QWidget *parent, const QString &index,
                                                    const QString &uuid, const QJsonObject &currentSettings) {
    Dialog dialog(parent);
    dialog.setWindowTitle(quesail::trText(QStringLiteral("编辑索引设置 · %1")).arg(index));
    dialog.resize(640, 460);
    auto *root = new QVBoxLayout(&dialog);

    const auto idxSettings = currentSettings.value(index).toObject().value(QStringLiteral("settings")).toObject();
    const QString curReplicasStr = readSettingString(idxSettings, QStringLiteral("index.number_of_replicas"), QStringLiteral("index.number_of_replicas"));
    const QString curRefresh = readSettingString(idxSettings, QStringLiteral("index.refresh_interval"), QStringLiteral("index.refresh_interval"));
    const QString curMaxWin = readSettingString(idxSettings, QStringLiteral("index.max_result_window"), QStringLiteral("index.max_result_window"));

    auto *infoLabel = new QLabel(quesail::trText(QStringLiteral("仅修改允许动态变更的索引设置；UUID 校验：%1")).arg(uuid));
    infoLabel->setWordWrap(true);
    root->addWidget(infoLabel);

    auto *tabs = new QTabWidget;
    auto *visualTab = new QWidget;
    auto *form = new QFormLayout(visualTab);

    auto *replicasRow = new QHBoxLayout;
    auto *applyReplicasCheck = new CheckBox(quesail::trText(QStringLiteral("修改副本数")));
    applyReplicasCheck->setObjectName(QStringLiteral("esEditApplyReplicas"));
    auto *replicasSpin = new NumberInput;
    replicasSpin->setRange(0, 32);
    replicasSpin->setValue(curReplicasStr.isEmpty() ? 1 : curReplicasStr.toInt());
    replicasSpin->setEnabled(false);
    QObject::connect(applyReplicasCheck, &QCheckBox::toggled, replicasSpin, &QWidget::setEnabled);
    replicasRow->addWidget(applyReplicasCheck);
    replicasRow->addWidget(replicasSpin);
    replicasRow->addStretch(1);
    form->addRow(quesail::trText(QStringLiteral("副本数")), replicasRow);

    auto *refreshInput = new TextInput(curRefresh.isEmpty() ? QStringLiteral("1s") : curRefresh);
    refreshInput->setObjectName(QStringLiteral("esEditRefreshInterval"));
    refreshInput->setPlaceholderText(quesail::trText(QStringLiteral("例如 1s / 5s / -1，留空表示不修改")));
    form->addRow(quesail::trText(QStringLiteral("刷新间隔")), refreshInput);

    auto *maxWinInput = new TextInput(curMaxWin);
    maxWinInput->setObjectName(QStringLiteral("esEditMaxResultWindow"));
    maxWinInput->setPlaceholderText(quesail::trText(QStringLiteral("可选，如 10000")));
    form->addRow(quesail::trText(QStringLiteral("最大返回窗口")), maxWinInput);

    auto *roSelect = new Select;
    roSelect->setObjectName(QStringLiteral("esEditReadOnlyLock"));
    roSelect->addItem(quesail::trText(QStringLiteral("不修改")), QString());
    roSelect->addItem(quesail::trText(QStringLiteral("关闭 (false)")), QStringLiteral("false"));
    roSelect->addItem(quesail::trText(QStringLiteral("开启 (true)")), QStringLiteral("true"));
    form->addRow(quesail::trText(QStringLiteral("只读删除锁")), roSelect);
    tabs->addTab(visualTab, quesail::trText(QStringLiteral("可视化设置")));

    QJsonObject defaults{{QStringLiteral("index"), QJsonObject{
        {QStringLiteral("refresh_interval"), curRefresh.isEmpty() ? QStringLiteral("1s") : curRefresh}
    }}};
    if (!curReplicasStr.isEmpty()) {
        auto obj = defaults.value(QStringLiteral("index")).toObject();
        obj.insert(QStringLiteral("number_of_replicas"), curReplicasStr.toInt());
        defaults.insert(QStringLiteral("index"), obj);
    }

    auto *jsonTab = new QWidget;
    auto *jsonLayout = new QVBoxLayout(jsonTab);
    auto *editor = makeJsonEditor(jsonTab, defaults, SearchCompletionScope::Settings);
    editor->setObjectName(QStringLiteral("esSettingsEditor"));
    auto *formatBtn = new Button(QStringLiteral("格式化 JSON"), QStringLiteral("esFormatSettings"), QuickActionIcon::Format);
    QObject::connect(formatBtn, &QToolButton::clicked, editor, [&dialog, editor] { formatJsonInEditor(&dialog, editor); });
    jsonLayout->addWidget(formatBtn, 0, Qt::AlignLeft);
    jsonLayout->addWidget(editor, 1);
    tabs->addTab(jsonTab, quesail::trText(QStringLiteral("JSON 设置")));
    root->addWidget(tabs, 1);

    const auto buildFromForm = [&](QString *err) -> QJsonObject {
        SearchDynamicSettingsSpec spec;
        spec.applyReplicas = applyReplicasCheck->isChecked();
        spec.replicas = replicasSpin->value();
        spec.refreshInterval = refreshInput->text().trimmed();
        spec.maxResultWindow = maxWinInput->text().trimmed();
        spec.readOnlyAllowDelete = roSelect->currentData().toString();
        return buildSearchDynamicSettingsBody(spec, err);
    };

    QObject::connect(tabs, &QTabWidget::currentChanged, &dialog, [&](int tabIndex) {
        if (tabIndex == 1) {
            QString err;
            const auto built = buildFromForm(&err);
            if (err.isEmpty() && !built.isEmpty())
                editor->setPlainText(QString::fromUtf8(QJsonDocument(built).toJson(QJsonDocument::Indented)));
        }
    });

    auto *buttons = new FormButtons;
    buttons->button(FormButtons::Save)->setText(quesail::trText(QStringLiteral("保存设置")));
    root->addWidget(buttons);

    std::optional<QJsonObject> result;
    QObject::connect(buttons, &FormButtons::rejected, &dialog, &QDialog::reject);
    QObject::connect(buttons, &FormButtons::accepted, &dialog, [&] {
        QJsonObject body;
        if (tabs->currentIndex() == 0) {
            QString err;
            body = buildFromForm(&err);
            if (!err.isEmpty()) {
                MessageDialog::warning(&dialog, quesail::trText(QStringLiteral("索引设置无效")), err);
                return;
            }
        } else {
            const auto parsed = parseJsonObject(&dialog, editor->toPlainText(), quesail::trText(QStringLiteral("保存设置")));
            if (!parsed) return;
            body = *parsed;
        }
        const QJsonObject candidate{
            {"operation", QStringLiteral("updateIndexSettings")},
            {"index", index},
            {"uuid", uuid},
            {"body", body}
        };
        try {
            quesail::searchIndexChange(quesail::DatabaseKind::Elasticsearch, false, candidate);
        } catch (const std::exception &ex) {
            MessageDialog::warning(&dialog, quesail::trText(QStringLiteral("索引设置无效")), QString::fromUtf8(ex.what()));
            return;
        }
        result = candidate;
        dialog.accept();
    });

    if (dialog.exec() == QDialog::Accepted) return result;
    return std::nullopt;
}

std::optional<QJsonObject> promptEditSearchMapping(QWidget *parent, const QString &index,
                                                   const QString &uuid, const QJsonObject &currentMapping) {
    Dialog dialog(parent);
    dialog.setWindowTitle(quesail::trText(QStringLiteral("更新字段映射 · %1")).arg(index));
    dialog.resize(760, 520);
    auto *root = new QVBoxLayout(&dialog);

    auto *hint = new QLabel(quesail::trText(QStringLiteral("在左侧新增或扩展字段属性（Elasticsearch 不允许直接修改已有字段类型），或在 JSON 标签页直接编辑 mappings 变更。")));
    hint->setWordWrap(true);
    root->addWidget(hint);

    auto *tabs = new QTabWidget;
    auto *visualTab = new QWidget;
    auto *visualLayout = new QVBoxLayout(visualTab);
    auto *table = makeMappingTable(visualTab);
    QVector<std::shared_ptr<SearchMappingFieldRow>> rowStates;
    addMappingRow(table, &rowStates);
    auto *addBtn = new Button(QStringLiteral("添加字段"), QStringLiteral("esAddUpdateField"), QuickActionIcon::Add);
    QObject::connect(addBtn, &QToolButton::clicked, table, [&] { addMappingRow(table, &rowStates); });
    visualLayout->addWidget(addBtn, 0, Qt::AlignLeft);
    visualLayout->addWidget(table, 1);
    tabs->addTab(visualTab, quesail::trText(QStringLiteral("新增字段映射")));

    auto *jsonTab = new QWidget;
    auto *jsonLayout = new QVBoxLayout(jsonTab);
    QJsonObject initialBody{{"properties", QJsonObject{{"tag", QJsonObject{{"type", QStringLiteral("keyword")}}}}}};
    auto *editor = makeJsonEditor(jsonTab, initialBody, SearchCompletionScope::Mapping);
    editor->setObjectName(QStringLiteral("esMappingEditor"));
    jsonLayout->addWidget(editor, 1);
    tabs->addTab(jsonTab, quesail::trText(QStringLiteral("变更 JSON")));

    if (!currentMapping.isEmpty()) {
        auto *existingTab = new QWidget;
        auto *existingLayout = new QVBoxLayout(existingTab);
        auto *existingEditor = makeJsonEditor(existingTab, currentMapping);
        existingEditor->setReadOnly(true);
        existingLayout->addWidget(existingEditor, 1);
        tabs->addTab(existingTab, quesail::trText(QStringLiteral("当前映射只读参考")));
    }
    root->addWidget(tabs, 1);

    QObject::connect(tabs, &QTabWidget::currentChanged, &dialog, [&](int tabIndex) {
        if (tabIndex == 1) {
            QString err;
            const auto props = buildSearchMappingProperties(collectTableMappingRows(table, rowStates), &err);
            if (err.isEmpty() && !props.isEmpty()) {
                editor->setPlainText(QString::fromUtf8(QJsonDocument(QJsonObject{{"properties", props}}).toJson(QJsonDocument::Indented)));
            }
        }
    });

    auto *buttons = new FormButtons;
    buttons->button(FormButtons::Save)->setText(quesail::trText(QStringLiteral("应用映射")));
    root->addWidget(buttons);

    std::optional<QJsonObject> result;
    QObject::connect(buttons, &FormButtons::rejected, &dialog, &QDialog::reject);
    QObject::connect(buttons, &FormButtons::accepted, &dialog, [&] {
        QJsonObject body;
        if (tabs->currentIndex() == 0) {
            QString err;
            const auto props = buildSearchMappingProperties(collectTableMappingRows(table, rowStates), &err);
            if (!err.isEmpty()) {
                MessageDialog::warning(&dialog, quesail::trText(QStringLiteral("字段映射无效")), err);
                return;
            }
            if (props.isEmpty()) {
                MessageDialog::warning(&dialog, quesail::trText(QStringLiteral("字段映射为空")),
                                       quesail::trText(QStringLiteral("请至少添加一个需要新增的字段，或切换到变更 JSON 标签页输入。")));
                return;
            }
            body = QJsonObject{{"properties", props}};
        } else {
            const auto parsed = parseJsonObject(&dialog, editor->toPlainText(), quesail::trText(QStringLiteral("应用映射")));
            if (!parsed) return;
            body = *parsed;
        }
        const QJsonObject candidate{
            {"operation", QStringLiteral("updateIndexMapping")},
            {"index", index},
            {"uuid", uuid},
            {"body", body}
        };
        try {
            quesail::searchIndexChange(quesail::DatabaseKind::Elasticsearch, false, candidate);
        } catch (const std::exception &ex) {
            MessageDialog::warning(&dialog, quesail::trText(QStringLiteral("映射定义无效")), QString::fromUtf8(ex.what()));
            return;
        }
        result = candidate;
        dialog.accept();
    });

    if (dialog.exec() == QDialog::Accepted) return result;
    return std::nullopt;
}

std::optional<QJsonObject> promptSearchDocument(QWidget *parent, const QString &index,
                                                const QString &documentId, const QJsonObject &initialDoc,
                                                bool existing) {
    Dialog dialog(parent);
    dialog.setWindowTitle(existing
        ? quesail::trText(QStringLiteral("编辑文档 · %1")).arg(index)
        : quesail::trText(QStringLiteral("新建文档 · %1")).arg(index));
    dialog.resize(640, 480);
    auto *root = new QVBoxLayout(&dialog);

    auto *form = new QFormLayout;
    auto *idInput = new TextInput(documentId);
    idInput->setObjectName(QStringLiteral("esDocIdInput"));
    idInput->setPlaceholderText(QStringLiteral("留空将由 Elasticsearch 自动生成 _id"));
    form->addRow(QStringLiteral("文档 _id"), idInput);

    auto *modeSelect = new Select;
    modeSelect->setObjectName(QStringLiteral("esDocWriteMode"));
    modeSelect->addItem(QStringLiteral("写入/全量覆盖 (_doc)"), QStringLiteral("indexDocument"));
    if (existing) modeSelect->addItem(QStringLiteral("局部更新 (_update / doc)"), QStringLiteral("updateDocument"));
    form->addRow(QStringLiteral("写入模式"), modeSelect);
    root->addLayout(form);

    const QJsonObject starter = initialDoc.isEmpty()
        ? QJsonObject{{"title", QStringLiteral("示例文档")}, {"status", QStringLiteral("active")}}
        : initialDoc;
    auto *editor = makeJsonEditor(&dialog, starter, SearchCompletionScope::Document);
    editor->setObjectName(QStringLiteral("esDocBodyEditor"));
    auto *formatBtn = new Button(QStringLiteral("格式化 JSON"), QStringLiteral("esFormatDocJson"), QuickActionIcon::Format);
    QObject::connect(formatBtn, &QToolButton::clicked, editor, [&dialog, editor] { formatJsonInEditor(&dialog, editor); });
    root->addWidget(formatBtn, 0, Qt::AlignLeft);
    root->addWidget(editor, 1);

    auto *buttons = new FormButtons;
    buttons->button(FormButtons::Save)->setText(QStringLiteral("保存文档"));
    root->addWidget(buttons);

    std::optional<QJsonObject> result;
    QObject::connect(buttons, &FormButtons::rejected, &dialog, &QDialog::reject);
    QObject::connect(buttons, &FormButtons::accepted, &dialog, [&] {
        const auto parsed = parseJsonObject(&dialog, editor->toPlainText(), QStringLiteral("保存文档"));
        if (!parsed) return;
        const QString op = modeSelect->currentData().toString();
        const QJsonObject body = (op == QLatin1String("updateDocument") && !parsed->contains("doc") && !parsed->contains("script"))
            ? QJsonObject{{"doc", *parsed}}
            : *parsed;
        const QJsonObject candidate{
            {"operation", op},
            {"index", index},
            {"id", idInput->text().trimmed()},
            {"body", body}
        };
        try {
            quesail::searchManagementRequest(quesail::DatabaseKind::Elasticsearch, false, candidate);
        } catch (const std::exception &ex) {
            MessageDialog::warning(&dialog, QStringLiteral("文档参数无效"), QString::fromUtf8(ex.what()));
            return;
        }
        result = candidate;
        dialog.accept();
    });

    if (dialog.exec() == QDialog::Accepted) return result;
    return std::nullopt;
}

std::optional<QJsonObject> promptSearchBulkImport(QWidget *parent, const QString &defaultIndex) {
    Dialog dialog(parent);
    dialog.setWindowTitle(QStringLiteral("Bulk 批量导入文档"));
    dialog.resize(700, 520);
    auto *root = new QVBoxLayout(&dialog);

    auto *form = new QFormLayout;
    auto *indexInput = new TextInput(defaultIndex);
    indexInput->setObjectName(QStringLiteral("esBulkIndexInput"));
    indexInput->setPlaceholderText(QStringLiteral("可选：作为每条动作的默认目标索引"));
    form->addRow(QStringLiteral("默认索引"), indexInput);
    root->addLayout(form);

    auto *tools = new QHBoxLayout;
    auto *loadFileBtn = new Button(QStringLiteral("从文件加载"), QStringLiteral("esBulkLoadFile"), QuickActionIcon::Open);
    auto *convertArrayBtn = new Button(QStringLiteral("JSON 数组转 NDJSON"), QStringLiteral("esBulkConvertArray"), QuickActionIcon::Format);
    tools->addWidget(loadFileBtn);
    tools->addWidget(convertArrayBtn);
    tools->addStretch(1);
    root->addLayout(tools);

    auto *editor = new JsonCodeEdit;
    editor->setObjectName(QStringLiteral("esBulkNdjsonEditor"));
    editor->setJsonFeaturesEnabled(true);
    editor->setPlainText(
        "{\"index\":{\"_id\":\"1\"}}\n"
        "{\"title\":\"Bulk Doc 1\",\"status\":\"active\"}\n"
        "{\"index\":{\"_id\":\"2\"}}\n"
        "{\"title\":\"Bulk Doc 2\",\"status\":\"draft\"}\n");
    root->addWidget(editor, 1);

    auto *statsLabel = new QLabel;
    root->addWidget(statsLabel);
    const auto updateStats = [&] {
        const auto lines = editor->toPlainText().split('\n', Qt::SkipEmptyParts);
        const int bytes = editor->toPlainText().toUtf8().size();
        statsLabel->setText(quesail::trText(QStringLiteral("当前非空行数：%1 · 体积：%2 字节（上限 5000 行 / 4 MiB）")).arg(lines.size()).arg(bytes));
    };
    updateStats();
    QObject::connect(editor, &QPlainTextEdit::textChanged, &dialog, updateStats);

    QObject::connect(loadFileBtn, &QToolButton::clicked, &dialog, [&] {
        const auto filePath = QFileDialog::getOpenFileName(&dialog, QStringLiteral("选择 NDJSON 或 JSON 文件"), {},
                                                           QStringLiteral("JSON / NDJSON (*.ndjson *.jsonl *.json);;所有文件 (*)"));
        if (filePath.isEmpty()) return;
        QFile file(filePath);
        if (!file.open(QIODevice::ReadOnly)) {
            MessageDialog::warning(&dialog, QStringLiteral("读取失败"), file.errorString());
            return;
        }
        const auto raw = file.read(4 * 1024 * 1024 + 1);
        if (raw.size() > 4 * 1024 * 1024) {
            MessageDialog::warning(&dialog, QStringLiteral("文件过大"),
                                   QStringLiteral("Bulk 单个导入文件不能超过 4 MiB。"));
            return;
        }
        editor->setPlainText(QString::fromUtf8(raw));
    });

    QObject::connect(convertArrayBtn, &QToolButton::clicked, &dialog, [&] {
        QJsonParseError err{};
        const auto doc = QJsonDocument::fromJson(editor->toPlainText().toUtf8(), &err);
        if (err.error != QJsonParseError::NoError || !doc.isArray()) {
            MessageDialog::warning(&dialog, QStringLiteral("转换失败"),
                                   QStringLiteral("当前内容不是合法的 JSON 数组。"));
            return;
        }
        QString ndjson;
        for (const auto &item : doc.array()) {
            if (!item.isObject()) continue;
            auto obj = item.toObject();
            QJsonObject meta;
            if (obj.contains("_id") && obj.value("_id").isString()) {
                meta["_id"] = obj.take("_id").toString();
            }
            ndjson += QString::fromUtf8(QJsonDocument(QJsonObject{{"index", meta}}).toJson(QJsonDocument::Compact)) + '\n';
            ndjson += QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact)) + '\n';
        }
        editor->setPlainText(ndjson);
    });

    auto *buttons = new FormButtons;
    buttons->button(FormButtons::Save)->setText(QStringLiteral("执行 Bulk 导入"));
    root->addWidget(buttons);

    std::optional<QJsonObject> result;
    QObject::connect(buttons, &FormButtons::rejected, &dialog, &QDialog::reject);
    QObject::connect(buttons, &FormButtons::accepted, &dialog, [&] {
        QString text = editor->toPlainText();
        if (!text.endsWith('\n')) text.append('\n');
        QJsonObject candidate{
            {"operation", QStringLiteral("bulk")},
            {"ndjson", text}
        };
        const QString idx = indexInput->text().trimmed();
        if (!idx.isEmpty()) candidate["index"] = idx;
        try {
            quesail::searchManagementRequest(quesail::DatabaseKind::Elasticsearch, false, candidate);
        } catch (const std::exception &ex) {
            MessageDialog::warning(&dialog, QStringLiteral("Bulk 内容无效"), QString::fromUtf8(ex.what()));
            return;
        }
        result = candidate;
        dialog.accept();
    });

    if (dialog.exec() == QDialog::Accepted) return result;
    return std::nullopt;
}

std::optional<QJsonObject> promptSearchAlias(QWidget *parent, const QStringList &indices,
                                           const QString &initialIndex, const QString &initialAlias) {
    Dialog dialog(parent);
    dialog.setWindowTitle(QStringLiteral("管理索引别名"));
    dialog.resize(580, 420);
    auto *root = new QVBoxLayout(&dialog);

    auto *form = new QFormLayout;
    auto *modeSelect = new Select;
    modeSelect->setObjectName(QStringLiteral("esAliasModeSelect"));
    modeSelect->addItem(QStringLiteral("绑定别名 (add)"), QStringLiteral("add"));
    modeSelect->addItem(QStringLiteral("零停机原子切换 (remove + add)"), QStringLiteral("switch"));
    form->addRow(QStringLiteral("操作模式"), modeSelect);

    auto *aliasInput = new TextInput(initialAlias);
    aliasInput->setObjectName(QStringLiteral("esAliasNameInput"));
    aliasInput->setPlaceholderText(QStringLiteral("例如 orders-current"));
    form->addRow(QStringLiteral("别名名称"), aliasInput);

    auto *addIndexCombo = new Select;
    addIndexCombo->setEditable(true);
    addIndexCombo->setObjectName(QStringLiteral("esAliasTargetIndex"));
    for (const auto &idx : indices) addIndexCombo->addItem(idx);
    if (!initialIndex.isEmpty()) addIndexCombo->setCurrentText(initialIndex);
    form->addRow(QStringLiteral("目标新索引"), addIndexCombo);

    auto *removeIndexLabel = new QLabel(QStringLiteral("解绑旧索引"));
    auto *removeIndexCombo = new Select;
    removeIndexCombo->setEditable(true);
    for (const auto &idx : indices) removeIndexCombo->addItem(idx);
    form->addRow(removeIndexLabel, removeIndexCombo);

    auto *writeCheck = new CheckBox(QStringLiteral("设为写索引 (is_write_index)"));
    form->addRow(QString(), writeCheck);

    auto *routingInput = new TextInput;
    routingInput->setPlaceholderText(QStringLiteral("可选 routing 值"));
    form->addRow(QStringLiteral("路由键"), routingInput);
    root->addLayout(form);

    auto *filterEditor = makeJsonEditor(&dialog, {}, SearchCompletionScope::QueryDsl);
    filterEditor->setMaximumHeight(120);
    filterEditor->setPlaceholderText(QStringLiteral("可选过滤查询 JSON，如 {\"term\":{\"tenant\":\"cn\"}}"));
    root->addWidget(new QLabel(QStringLiteral("可选过滤条件 (filter)")));
    root->addWidget(filterEditor, 1);

    const auto syncMode = [&] {
        const bool switching = modeSelect->currentData().toString() == QLatin1String("switch");
        removeIndexLabel->setVisible(switching);
        removeIndexCombo->setVisible(switching);
    };
    syncMode();
    QObject::connect(modeSelect, QOverload<int>::of(&QComboBox::currentIndexChanged), &dialog, syncMode);

    auto *buttons = new FormButtons;
    buttons->button(FormButtons::Save)->setText(QStringLiteral("提交别名变更"));
    root->addWidget(buttons);

    std::optional<QJsonObject> result;
    QObject::connect(buttons, &FormButtons::rejected, &dialog, &QDialog::reject);
    QObject::connect(buttons, &FormButtons::accepted, &dialog, [&] {
        const QString alias = aliasInput->text().trimmed();
        const QString targetIdx = addIndexCombo->currentText().trimmed();
        if (alias.isEmpty() || targetIdx.isEmpty()) {
            MessageDialog::warning(&dialog, QStringLiteral("参数不完整"),
                                   QStringLiteral("请输入别名名称和目标索引名称。"));
            return;
        }
        QJsonArray actions;
        if (modeSelect->currentData().toString() == QLatin1String("switch")) {
            const QString oldIdx = removeIndexCombo->currentText().trimmed();
            if (oldIdx.isEmpty()) {
                MessageDialog::warning(&dialog, QStringLiteral("参数不完整"),
                                       QStringLiteral("原子切换模式需要指定要解绑的旧索引。"));
                return;
            }
            actions.append(QJsonObject{{"remove", QJsonObject{{"index", oldIdx}, {"alias", alias}}}});
        }
        QJsonObject addSpec{{"index", targetIdx}, {"alias", alias}};
        if (writeCheck->isChecked()) addSpec["is_write_index"] = true;
        if (!routingInput->text().trimmed().isEmpty()) addSpec["routing"] = routingInput->text().trimmed();
        if (!filterEditor->toPlainText().trimmed().isEmpty()) {
            const auto filterObj = parseJsonObject(&dialog, filterEditor->toPlainText(), QStringLiteral("过滤条件"));
            if (!filterObj) return;
            addSpec["filter"] = *filterObj;
        }
        actions.append(QJsonObject{{"add", addSpec}});
        const QJsonObject candidate{{"operation", QStringLiteral("updateAliases")},
                                    {"body", QJsonObject{{"actions", actions}}}};
        result = candidate;
        dialog.accept();
    });

    if (dialog.exec() == QDialog::Accepted) return result;
    return std::nullopt;
}

std::optional<QJsonObject> promptSearchTemplate(QWidget *parent, const QString &initialName,
                                              const QJsonObject &initialTemplate) {
    Dialog dialog(parent);
    dialog.setWindowTitle(initialName.isEmpty()
        ? QStringLiteral("新建索引模板")
        : quesail::trText(QStringLiteral("编辑索引模板 · %1")).arg(initialName));
    dialog.resize(660, 480);
    auto *root = new QVBoxLayout(&dialog);

    auto *form = new QFormLayout;
    auto *nameInput = new TextInput(initialName);
    nameInput->setObjectName(QStringLiteral("esTemplateNameInput"));
    nameInput->setReadOnly(!initialName.isEmpty());
    form->addRow(QStringLiteral("模板名称"), nameInput);

    QStringList patternList;
    for (const auto &v : initialTemplate.value("index_patterns").toArray()) patternList << v.toString();
    auto *patternsInput = new TextInput(patternList.isEmpty() ? QStringLiteral("logs-*") : patternList.join(QStringLiteral(", ")));
    patternsInput->setObjectName(QStringLiteral("esTemplatePatternsInput"));
    form->addRow(QStringLiteral("索引匹配模式"), patternsInput);

    auto *prioritySpin = new NumberInput;
    prioritySpin->setRange(0, 10000);
    prioritySpin->setValue(initialTemplate.value("priority").toInt(200));
    form->addRow(QStringLiteral("优先级"), prioritySpin);
    root->addLayout(form);

    const QJsonObject tmplSection = initialTemplate.contains("template")
        ? initialTemplate.value("template").toObject()
        : QJsonObject{{"settings", QJsonObject{{"number_of_shards", 1}}},
                      {"mappings", QJsonObject{{"properties", QJsonObject{{"@timestamp", QJsonObject{{"type", QStringLiteral("date")}}}}}}}};
    auto *editor = makeJsonEditor(&dialog, tmplSection);
    editor->setObjectName(QStringLiteral("esTemplateBodyEditor"));
    root->addWidget(new QLabel(QStringLiteral("template 定义 (settings / mappings / aliases)")));
    root->addWidget(editor, 1);

    auto *buttons = new FormButtons;
    buttons->button(FormButtons::Save)->setText(QStringLiteral("保存模板"));
    root->addWidget(buttons);

    std::optional<QJsonObject> result;
    QObject::connect(buttons, &FormButtons::rejected, &dialog, &QDialog::reject);
    QObject::connect(buttons, &FormButtons::accepted, &dialog, [&] {
        const auto parsedTmpl = parseJsonObject(&dialog, editor->toPlainText(), QStringLiteral("保存模板"));
        if (!parsedTmpl) return;
        QJsonArray patterns;
        for (const auto &part : patternsInput->text().split(',', Qt::SkipEmptyParts)) {
            const auto trimmed = part.trimmed();
            if (!trimmed.isEmpty()) patterns.append(trimmed);
        }
        if (patterns.isEmpty()) {
            MessageDialog::warning(&dialog, QStringLiteral("模式不能为空"),
                                   QStringLiteral("请至少填写一个 index_patterns 匹配模式（如 logs-*）。"));
            return;
        }
        const QJsonObject candidate{
            {"operation", QStringLiteral("putIndexTemplate")},
            {"name", nameInput->text().trimmed()},
            {"body", QJsonObject{
                {"index_patterns", patterns},
                {"priority", prioritySpin->value()},
                {"template", *parsedTmpl}
            }}
        };
        try {
            quesail::searchManagementRequest(quesail::DatabaseKind::Elasticsearch, false, candidate);
        } catch (const std::exception &ex) {
            MessageDialog::warning(&dialog, QStringLiteral("模板定义无效"), QString::fromUtf8(ex.what()));
            return;
        }
        result = candidate;
        dialog.accept();
    });

    if (dialog.exec() == QDialog::Accepted) return result;
    return std::nullopt;
}

std::optional<QJsonObject> promptSearchReindex(QWidget *parent, const QStringList &indices,
                                             const QString &initialSource) {
    Dialog dialog(parent);
    dialog.setWindowTitle(QStringLiteral("索引数据迁移 (Reindex)"));
    dialog.resize(560, 360);
    auto *root = new QVBoxLayout(&dialog);

    auto *form = new QFormLayout;
    auto *sourceCombo = new Select;
    sourceCombo->setEditable(true);
    for (const auto &idx : indices) sourceCombo->addItem(idx);
    if (!initialSource.isEmpty()) sourceCombo->setCurrentText(initialSource);
    form->addRow(QStringLiteral("源索引"), sourceCombo);

    auto *destCombo = new Select;
    destCombo->setEditable(true);
    for (const auto &idx : indices) destCombo->addItem(idx);
    destCombo->setCurrentText(initialSource.isEmpty() ? QStringLiteral("target-index") : initialSource + QStringLiteral("-v2"));
    form->addRow(QStringLiteral("目标索引"), destCombo);
    root->addLayout(form);

    auto *queryEditor = makeJsonEditor(&dialog, {}, SearchCompletionScope::QueryDsl);
    queryEditor->setPlaceholderText(QStringLiteral("可选 source.query JSON，如 {\"term\":{\"status\":\"active\"}}"));
    root->addWidget(new QLabel(QStringLiteral("可选源过滤查询 (source.query)")));
    root->addWidget(queryEditor, 1);

    auto *buttons = new FormButtons;
    buttons->button(FormButtons::Save)->setText(QStringLiteral("开始 Reindex"));
    root->addWidget(buttons);

    std::optional<QJsonObject> result;
    QObject::connect(buttons, &FormButtons::rejected, &dialog, &QDialog::reject);
    QObject::connect(buttons, &FormButtons::accepted, &dialog, [&] {
        const QString src = sourceCombo->currentText().trimmed();
        const QString dst = destCombo->currentText().trimmed();
        if (src.isEmpty() || dst.isEmpty() || src == dst) {
            MessageDialog::warning(&dialog, QStringLiteral("参数无效"),
                                   QStringLiteral("源索引与目标索引不能为空且不能相同。"));
            return;
        }
        QJsonObject sourceObj{{"index", src}};
        if (!queryEditor->toPlainText().trimmed().isEmpty()) {
            const auto qObj = parseJsonObject(&dialog, queryEditor->toPlainText(), QStringLiteral("过滤查询"));
            if (!qObj) return;
            sourceObj["query"] = *qObj;
        }
        result = QJsonObject{
            {"operation", QStringLiteral("reindex")},
            {"body", QJsonObject{{"source", sourceObj}, {"dest", QJsonObject{{"index", dst}}}}}
        };
        dialog.accept();
    });

    if (dialog.exec() == QDialog::Accepted) return result;
    return std::nullopt;
}

bool confirmSearchTargetName(QWidget *parent, const QString &title,
                             const QString &description, const QString &targetName,
                             const QString &confirmButtonText) {
    Dialog dialog(parent);
    dialog.setWindowTitle(title);
    dialog.resize(460, 200);
    auto *root = new QVBoxLayout(&dialog);

    auto *label = new QLabel(description);
    label->setWordWrap(true);
    root->addWidget(label);

    auto *input = new TextInput;
    input->setObjectName(QStringLiteral("esConfirmDeleteInput"));
    input->setPlaceholderText(targetName);
    root->addWidget(input);

    auto *buttons = new FormButtons;
    buttons->button(FormButtons::Save)->setText(confirmButtonText);
    buttons->button(FormButtons::Save)->setEnabled(false);
    root->addWidget(buttons);

    QObject::connect(input, &QLineEdit::textChanged, &dialog, [&](const QString &text) {
        buttons->button(FormButtons::Save)->setEnabled(text.trimmed() == targetName);
    });
    QObject::connect(buttons, &FormButtons::rejected, &dialog, &QDialog::reject);
    QObject::connect(buttons, &FormButtons::accepted, &dialog, &QDialog::accept);
    return dialog.exec() == QDialog::Accepted;
}

} // namespace quesail::searchui
