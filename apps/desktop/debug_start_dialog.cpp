#include "debug_start_dialog.hpp"
#include "components.hpp"
#include "debug_controller.hpp"
#include "debug_timeline_bar.hpp"
#include "quesail/debug_input_suggester.hpp"
#include "quesail/i18n.hpp"
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <QStandardItemModel>
#include <QTreeView>
#include <QVBoxLayout>

MySqlDebugLaunchResult showMySqlDebugStartDialog(
    QWidget *parent, DebugController *controller,
    const quesail::ConnectionProfile &activeProfile, const QString &dbName,
    const quesail::SourceDefinition &definition, bool defaultRecordTrace) {
    using quesail::ui::debug_helpers::makeCell;
    MySqlDebugLaunchResult out;

    quesail::ui::Dialog dialog(parent);
    dialog.setObjectName(QStringLiteral("mysqlTestCopyStart"));
    dialog.setWindowTitle(QStringLiteral("启动调试"));
    dialog.resize(620, 440);
    auto *layout = new QVBoxLayout(&dialog);

    auto *headerRow = new QHBoxLayout;
    auto *target = new QLabel(
        quesail::trText(QStringLiteral("当前调试库：%1 / %2"))
            .arg(activeProfile.name, dbName));
    target->setTextFormat(Qt::PlainText);
    auto *switchDb = new quesail::ui::Button(
        QStringLiteral("切换测试库"), QStringLiteral("mysqlStartSwitchDb"),
        quesail::ui::QuickActionIcon::Database);
    headerRow->addWidget(target, 1);
    headerRow->addWidget(switchDb);
    layout->addLayout(headerRow);
    QObject::connect(switchDb, &QToolButton::clicked, &dialog, [&] {
        out.switchDbRequested = true;
        dialog.reject();
    });

    auto *help = new QLabel(
        QStringLiteral("独立事务自动创建并清理临时调试对象，结束或停止后回滚未提交事务。"));
    help->setWordWrap(true);
    layout->addWidget(help);

    const auto suggestions =
        quesail::analyzeRoutineDebugInputs(definition, activeProfile.driver);

    auto *params = new QStandardItemModel(&dialog);
    params->setHorizontalHeaderLabels(QStringList{
        QStringLiteral("参数"), QStringLiteral("类型 / 模式"),
        QStringLiteral("输入值"), QStringLiteral("NULL")});
    for (const auto &parameter : definition.parameters) {
        if (parameter.detail.startsWith(QStringLiteral("RETURN ")))
            continue;
        auto *value = new QStandardItem;
        auto *nullItem = makeCell({});
        nullItem->setCheckable(true);
        nullItem->setCheckState(Qt::Checked);
        const bool output =
            parameter.detail.startsWith(QStringLiteral("OUT "));
        value->setEditable(!output);
        nullItem->setEnabled(!output);
        params->appendRow(
            {makeCell(parameter.name), makeCell(parameter.detail), value, nullItem});
    }

    // Input preset & real-table sampling bar.
    QVector<quesail::DebugInputPreset> presets = suggestions.presets;
    auto *presetRow = new QHBoxLayout;
    auto *presetLabel = new QLabel(QStringLiteral("推荐入参"));
    auto *presetSelect = new quesail::ui::Select;
    presetSelect->setObjectName(QStringLiteral("mysqlInputPresetSelect"));
    presetSelect->addItem(QStringLiteral("手动输入"));
    for (const auto &preset : presets)
        presetSelect->addItem(preset.label, preset.reason);
    auto *sampleBtn = new quesail::ui::Button(
        QStringLiteral("实表采样"), QStringLiteral("mysqlSampleInputsButton"),
        quesail::ui::QuickActionIcon::Refresh);
    sampleBtn->setToolTip(
        QStringLiteral("从关联表采样最多 5 条真实非空值作为调试入参"));
    presetRow->addWidget(presetLabel);
    presetRow->addWidget(presetSelect, 1);
    presetRow->addWidget(sampleBtn);
    if (!presets.isEmpty() || !suggestions.tableRefs.isEmpty())
        layout->addLayout(presetRow);
    sampleBtn->setVisible(!suggestions.tableRefs.isEmpty() && controller != nullptr);

    auto *view = new QTreeView;
    view->setObjectName(QStringLiteral("mysqlTestCopyParameters"));
    view->setModel(params);
    view->setRootIsDecorated(false);
    view->setAlternatingRowColors(true);
    view->header()->setSectionResizeMode(2, QHeaderView::Stretch);
    layout->addWidget(view, 1);

    bool updatingParams = false;
    auto applyPreset = [&](int presetIndex) {
        if (presetIndex < 0 || presetIndex >= int(presets.size()))
            return;
        const auto &preset = presets.at(presetIndex);
        updatingParams = true;
        for (int row = 0; row < params->rowCount(); ++row) {
            const QString pName = params->item(row, 0)->text();
            auto *valItem = params->item(row, 2);
            auto *nullItem = params->item(row, 3);
            if (!valItem->isEditable())
                continue;
            QVariant found;
            bool hasMatch = false;
            for (auto it = preset.values.constBegin();
                 it != preset.values.constEnd(); ++it) {
                if (it.key().compare(pName, Qt::CaseInsensitive) == 0) {
                    found = it.value();
                    hasMatch = true;
                    break;
                }
            }
            if (!hasMatch)
                continue;
            if (!found.isValid() || found.isNull()) {
                valItem->setText({});
                nullItem->setCheckState(Qt::Checked);
            } else {
                valItem->setText(found.toString());
                nullItem->setCheckState(Qt::Unchecked);
            }
        }
        updatingParams = false;
    };

    QObject::connect(presetSelect, qOverload<int>(&QComboBox::currentIndexChanged),
            &dialog, [&](int idx) {
                if (idx > 0)
                    applyPreset(idx - 1);
            });
    QObject::connect(params, &QStandardItemModel::itemChanged, &dialog,
            [params, &updatingParams](QStandardItem *item) {
                if (!updatingParams && item->column() == 2)
                    params->item(item->row(), 3)->setCheckState(Qt::Unchecked);
            });

    if (controller && !suggestions.tableRefs.isEmpty()) {
        QObject::connect(sampleBtn, &QToolButton::clicked, &dialog, [&] {
            sampleBtn->setEnabled(false);
            sampleBtn->setText(QStringLiteral("采样中"));
            controller->sampleInputs(activeProfile, dbName,
                                     suggestions.tableRefs);
        });
        QObject::connect(
            controller, &DebugController::inputSamplesReady, &dialog,
            [&](const DebugSampleResult &res) {
                sampleBtn->setEnabled(true);
                sampleBtn->setText(QStringLiteral("实表采样"));
                if (!res.error.isEmpty() || res.values.isEmpty())
                    return;
                const int firstNew = int(presets.size());
                for (auto it = res.values.constBegin();
                     it != res.values.constEnd(); ++it) {
                    for (const auto &val : it.value()) {
                        quesail::DebugInputPreset p;
                        p.label = quesail::trText(QStringLiteral("实表: %1 = %2"))
                                      .arg(it.key(), val.toString().left(24));
                        p.reason = QStringLiteral("实表 DISTINCT 采样");
                        p.values.insert(it.key(), val);
                        presets.push_back(p);
                        presetSelect->addItem(p.label, p.reason);
                    }
                }
                if (firstNew < int(presets.size()))
                    presetSelect->setCurrentIndex(firstNew + 1);
            });
    }

    auto *recordCheck = new QCheckBox(
        QStringLiteral("录制完整轨迹（时间旅行回放）"), &dialog);
    recordCheck->setObjectName(QStringLiteral("mysqlRecordTraceCheck"));
    recordCheck->setChecked(defaultRecordTrace);
    layout->addWidget(recordCheck);

    auto *buttons =
        new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("启动调试"));
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);

    const QPointer<QWidget> guard(parent);
    if (dialog.exec() != QDialog::Accepted || !guard)
        return out;

    out.accepted = true;
    out.recordTrace = recordCheck->isChecked();
    out.invocationSummary =
        quesail::trText(QStringLiteral("调试库 %1 / %2"))
            .arg(activeProfile.name, dbName);
    for (int i = 0; i < params->rowCount(); ++i) {
        const bool isNull = params->item(i, 3)->checkState() == Qt::Checked;
        const auto value = params->item(i, 2)->text();
        out.arguments << (isNull ? QVariant{} : QVariant(value));
        out.invocationSummary += QLatin1Char('\n') +
                                 params->item(i, 0)->text() +
                                 QStringLiteral(" = ") +
                                 (isNull ? QStringLiteral("NULL")
                                         : value.left(4096));
    }
    return out;
}
