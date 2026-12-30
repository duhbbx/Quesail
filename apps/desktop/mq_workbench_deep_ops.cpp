// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "mq_workbench_deep_ops.hpp"

#include "components.hpp"
#include "message_dialog.hpp"
#include "mq_topology_dlq_dialog.hpp"
#include "quesail/i18n.hpp"
#include "quesail/kafka_commands.hpp"
#include "quesail/ui_theme.hpp"
#include "quick_action_icons.hpp"
#include "schema_payload_preview_widget.hpp"

#include <QComboBox>
#include <QCursor>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QObject>
#include <QPoint>
#include <QPushButton>
#include <QTabWidget>
#include <QVBoxLayout>
#include <utility>

namespace quesail::ui {
namespace {

using Icon = quesail::ui::QuickActionIcon;

void applyDangerBannerTheme(QLabel *label) {
    if (!label)
        return;
    const auto &c = quesail::activeThemeSpec().colors;
    label->setStyleSheet(
        QStringLiteral("QLabel { background:%1; color:%2; border:1px solid %3; border-radius:3px; padding:6px 10px; font-weight:600; }")
            .arg(c.badgeProdBg, c.badgeProdFg, c.danger));
}

void applyInfoHintTheme(QLabel *label) {
    if (!label)
        return;
    const auto &c = quesail::activeThemeSpec().colors;
    label->setStyleSheet(QStringLiteral("QLabel { color:%1; }").arg(c.textSecondary));
}

} // namespace

SchemaPayloadPreviewWidget *attachMqSchemaPayloadPreview(QTabWidget *inspectorTabs,
                                                         QWidget *parent) {
    if (!inspectorTabs)
        return nullptr;
    auto *preview = new SchemaPayloadPreviewWidget(parent ? parent : inspectorTabs);
    preview->setObjectName(QStringLiteral("mqMsgSchemaPreviewWidget"));
    inspectorTabs->addTab(preview, quesail::trText(QStringLiteral("Schema 解码")));
    return preview;
}

void updateMqSchemaPayloadPreview(SchemaPayloadPreviewWidget *widget,
                                  const quesail::MqMessageRecord *record) {
    if (!widget)
        return;
    if (!record || record->bodyText.isEmpty()) {
        widget->clear();
        return;
    }
    widget->setData(record->bodyText.toUtf8());
}

quesail::MqValidatedCommand showKafkaCreateTopicDialog(QWidget *parent,
                                                       bool readOnly,
                                                       QString *createdTopicOut) {
    if (createdTopicOut)
        createdTopicOut->clear();
    if (readOnly) {
        quesail::MqValidatedCommand err;
        err.error = quesail::trText(QStringLiteral("此 Kafka 连接处于只读模式，禁止创建 Topic。"));
        return err;
    }

    Dialog dialog(parent);
    dialog.setObjectName(QStringLiteral("mqCreateTopicDialog"));
    dialog.setWindowTitle(quesail::trText(QStringLiteral("新建 Kafka Topic")));
    dialog.resize(460, 290);

    auto *layout = new QVBoxLayout(&dialog);
    auto *form = new QFormLayout;
    auto *nameInput = new TextInput(&dialog);
    nameInput->setObjectName(QStringLiteral("mqCreateTopicNameInput"));
    nameInput->setPlaceholderText(quesail::trText(QStringLiteral("例如 orders.events")));
    form->addRow(quesail::trText(QStringLiteral("Topic 名称")), nameInput);

    auto *partInput = new NumberInput(&dialog);
    partInput->setObjectName(QStringLiteral("mqCreateTopicPartitionsInput"));
    partInput->setRange(1, 10000);
    partInput->setValue(3);
    form->addRow(quesail::trText(QStringLiteral("分区数")), partInput);

    auto *rfInput = new NumberInput(&dialog);
    rfInput->setObjectName(QStringLiteral("mqCreateTopicRfInput"));
    rfInput->setRange(-1, 100);
    rfInput->setValue(1);
    form->addRow(quesail::trText(QStringLiteral("副本因子")), rfInput);

    auto *cfgInput = new MultiLineInput(&dialog);
    cfgInput->setObjectName(QStringLiteral("mqCreateTopicConfigsInput"));
    cfgInput->setPlaceholderText(quesail::trText(QStringLiteral("可选配置（每行 key=value），例如 retention.ms=604800000")));
    cfgInput->setMaximumHeight(90);
    form->addRow(quesail::trText(QStringLiteral("主题配置")), cfgInput);
    layout->addLayout(form);

    auto *buttons = new FormButtons(&dialog);
    buttons->button(QDialogButtonBox::Save)->setText(quesail::trText(QStringLiteral("创建")));
    layout->addWidget(buttons);

    quesail::MqValidatedCommand validated;
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        quesail::MqKafkaCreateTopicSpec spec;
        spec.topic = nameInput->text().trimmed();
        spec.partitions = partInput->value();
        spec.replicationFactor = rfInput->value();
        spec.configsText = cfgInput->toPlainText();
        validated = quesail::buildKafkaCreateTopicCommand(readOnly, spec);
        if (!validated.valid) {
            MessageDialog::warning(&dialog, quesail::trText(QStringLiteral("参数无效")), validated.error);
            return;
        }
        if (createdTopicOut)
            *createdTopicOut = spec.topic;
        dialog.accept();
    });
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    if (dialog.exec() != QDialog::Accepted || !validated.valid)
        return {};
    return validated;
}

quesail::MqValidatedCommand showKafkaResetOffsetDialog(QWidget *parent,
                                                       bool readOnly,
                                                       const QString &initialGroup,
                                                       const QString &initialTopic,
                                                       int initialPartition) {
    if (readOnly) {
        MessageDialog::warning(parent,
                               quesail::trText(QStringLiteral("只读连接")),
                               quesail::trText(QStringLiteral("此 Kafka 连接处于只读模式，禁止重置消费组位点。")));
        return {};
    }

    Dialog dialog(parent);
    dialog.setObjectName(QStringLiteral("kafkaResetOffsetDialog"));
    dialog.setWindowTitle(quesail::trText(QStringLiteral("Kafka 位点安全重置")));
    dialog.resize(520, 400);

    auto *layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(14, 12, 14, 12);
    layout->setSpacing(10);

    auto *warningLabel = new QLabel(
        quesail::trText(QStringLiteral("危险操作：重置位点将直接改写消费组的已提交偏移量，可能导致消息重复消费或跳过未处理消息。请在确认消费组处于安全状态后执行。")),
        &dialog);
    warningLabel->setObjectName(QStringLiteral("kafkaResetOffsetWarning"));
    warningLabel->setWordWrap(true);
    layout->addWidget(warningLabel);

    auto *form = new QFormLayout;
    form->setSpacing(8);

    auto *groupInput = new TextInput(initialGroup, &dialog);
    groupInput->setObjectName(QStringLiteral("kafkaResetGroupInput"));
    groupInput->setPlaceholderText(quesail::trText(QStringLiteral("例如 orders-consumer")));
    form->addRow(quesail::trText(QStringLiteral("消费组")), groupInput);

    auto *topicInput = new TextInput(initialTopic, &dialog);
    topicInput->setObjectName(QStringLiteral("kafkaResetTopicInput"));
    topicInput->setPlaceholderText(quesail::trText(QStringLiteral("例如 orders.events")));
    form->addRow(quesail::trText(QStringLiteral("Topic")), topicInput);

    auto *modeSelect = new Select(&dialog);
    modeSelect->setObjectName(QStringLiteral("kafkaResetModeSelect"));
    modeSelect->addItem(quesail::trText(QStringLiteral("最早位点 (earliest)")), QStringLiteral("earliest"));
    modeSelect->addItem(quesail::trText(QStringLiteral("最新位点 (latest)")), QStringLiteral("latest"));
    modeSelect->addItem(quesail::trText(QStringLiteral("按时间戳 (timestamp)")), QStringLiteral("timestamp"));
    modeSelect->addItem(quesail::trText(QStringLiteral("指定位点 (offset)")), QStringLiteral("offset"));
    form->addRow(quesail::trText(QStringLiteral("重置模式")), modeSelect);

    auto *partitionInput = new NumberInput(&dialog);
    partitionInput->setObjectName(QStringLiteral("kafkaResetPartitionInput"));
    partitionInput->setRange(-1, 999999);
    partitionInput->setValue(initialPartition >= -1 ? initialPartition : -1);
    partitionInput->setSpecialValueText(quesail::trText(QStringLiteral("全部分区 (-1)")));
    form->addRow(quesail::trText(QStringLiteral("分区")), partitionInput);

    auto *timestampInput = new TextInput(&dialog);
    timestampInput->setObjectName(QStringLiteral("kafkaResetTimestampInput"));
    timestampInput->setPlaceholderText(quesail::trText(QStringLiteral("Unix 毫秒时间戳，例如 1700000000000")));
    form->addRow(quesail::trText(QStringLiteral("时间戳 (ms)")), timestampInput);

    auto *offsetInput = new TextInput(&dialog);
    offsetInput->setObjectName(QStringLiteral("kafkaResetOffsetInput"));
    offsetInput->setPlaceholderText(quesail::trText(QStringLiteral("目标非负位点，例如 100")));
    form->addRow(quesail::trText(QStringLiteral("目标位点")), offsetInput);

    auto *confirmInput = new TextInput(&dialog);
    confirmInput->setObjectName(QStringLiteral("kafkaResetConfirmInput"));
    confirmInput->setPlaceholderText(quesail::trText(QStringLiteral("输入完整消费组名称以确认")));
    form->addRow(quesail::trText(QStringLiteral("确认消费组")), confirmInput);

    layout->addLayout(form);

    auto *confirmCheck = new CheckBox(
        quesail::trText(QStringLiteral("我已知晓此操作将修改业务消费组已提交位点")), &dialog);
    confirmCheck->setObjectName(QStringLiteral("kafkaResetConfirmCheck"));
    layout->addWidget(confirmCheck);

    auto *hintLabel = new QLabel(
        quesail::trText(QStringLiteral("提示：提交后可返回“消费组与积压”页刷新核对最新积压。")), &dialog);
    hintLabel->setWordWrap(true);
    layout->addWidget(hintLabel);

    auto *buttons = new FormButtons(&dialog);
    buttons->button(QDialogButtonBox::Save)->setText(quesail::trText(QStringLiteral("生成重置命令")));
    layout->addWidget(buttons);

    auto refreshModeFields = [modeSelect, timestampInput, offsetInput] {
        const QString mode = modeSelect->currentData().toString();
        timestampInput->setEnabled(mode == QLatin1String("timestamp"));
        offsetInput->setEnabled(mode == QLatin1String("offset"));
    };
    QObject::connect(modeSelect, QOverload<int>::of(&QComboBox::currentIndexChanged),
                     &dialog, [refreshModeFields](int) { refreshModeFields(); });
    refreshModeFields();

    auto refreshTheme = [warningLabel, hintLabel] {
        applyDangerBannerTheme(warningLabel);
        applyInfoHintTheme(hintLabel);
    };
    bindThemeRefresh(&dialog, refreshTheme);
    refreshTheme();

    quesail::MqValidatedCommand validated;
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        const QString group = groupInput->text().trimmed();
        if (!confirmCheck->isChecked()) {
            MessageDialog::warning(&dialog,
                                   quesail::trText(QStringLiteral("需要确认")),
                                   quesail::trText(QStringLiteral("请先勾选风险确认复选框。")));
            return;
        }
        if (confirmInput->text().trimmed() != group || group.isEmpty()) {
            MessageDialog::warning(&dialog,
                                   quesail::trText(QStringLiteral("确认不匹配")),
                                   quesail::trText(QStringLiteral("请在“确认消费组”中输入完整的消费组名称。")));
            return;
        }

        quesail::MqKafkaResetOffsetSpec spec;
        spec.group = group;
        spec.topic = topicInput->text().trimmed();
        spec.partition = partitionInput->value();

        const QString modeKey = modeSelect->currentData().toString();
        if (!quesail::parseKafkaResetOffsetMode(modeKey, spec.mode)) {
            MessageDialog::warning(&dialog,
                                   quesail::trText(QStringLiteral("参数无效")),
                                   quesail::trText(QStringLiteral("重置模式无效。")));
            return;
        }
        if (spec.mode == quesail::KafkaResetOffsetMode::Timestamp) {
            bool ok = false;
            spec.timestampMs = timestampInput->text().trimmed().toLongLong(&ok);
            if (!ok || spec.timestampMs < 0) {
                MessageDialog::warning(&dialog,
                                       quesail::trText(QStringLiteral("参数无效")),
                                       quesail::trText(QStringLiteral("timestampMs 必须为非负毫秒时间戳。")));
                return;
            }
        } else if (spec.mode == quesail::KafkaResetOffsetMode::Offset) {
            bool ok = false;
            spec.offset = offsetInput->text().trimmed().toLongLong(&ok);
            if (!ok || spec.offset < 0) {
                MessageDialog::warning(&dialog,
                                       quesail::trText(QStringLiteral("参数无效")),
                                       quesail::trText(QStringLiteral("offset 必须为非负整数。")));
                return;
            }
        }

        validated = quesail::buildKafkaResetOffsetCommand(readOnly, spec);
        if (!validated.valid) {
            MessageDialog::warning(&dialog, quesail::trText(QStringLiteral("参数无效")), validated.error);
            return;
        }
        dialog.accept();
    });
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    if (dialog.exec() != QDialog::Accepted || !validated.valid)
        return {};
    return validated;
}

quesail::MqValidatedCommand showKafkaReplayDlqDialog(QWidget *parent,
                                                     bool readOnly,
                                                     const QString &initialSourceTopic,
                                                     const QString &initialTargetTopic) {
    if (readOnly) {
        MessageDialog::warning(parent,
                               quesail::trText(QStringLiteral("只读连接")),
                               quesail::trText(QStringLiteral("此 Kafka 连接处于只读模式，禁止执行死信重放。")));
        return {};
    }

    Dialog dialog(parent);
    dialog.setObjectName(QStringLiteral("kafkaReplayDlqDialog"));
    dialog.setWindowTitle(quesail::trText(QStringLiteral("Kafka 死信重放")));
    dialog.resize(520, 400);

    auto *layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(14, 12, 14, 12);
    layout->setSpacing(10);

    auto *warningLabel = new QLabel(
        quesail::trText(QStringLiteral("注意：将从源死信 Topic 独立读取有限条数消息（不会加入或修改业务消费组位点），保留 Key 与 Headers 并附加 x-quesail-replayed-from 标记后重放至目标 Topic。")),
        &dialog);
    warningLabel->setObjectName(QStringLiteral("kafkaReplayDlqWarning"));
    warningLabel->setWordWrap(true);
    layout->addWidget(warningLabel);

    auto *form = new QFormLayout;
    form->setSpacing(8);

    auto *sourceInput = new TextInput(initialSourceTopic, &dialog);
    sourceInput->setObjectName(QStringLiteral("kafkaReplaySourceInput"));
    sourceInput->setPlaceholderText(quesail::trText(QStringLiteral("例如 orders.dlq")));
    form->addRow(quesail::trText(QStringLiteral("源死信 Topic")), sourceInput);

    auto *targetInput = new TextInput(initialTargetTopic, &dialog);
    targetInput->setObjectName(QStringLiteral("kafkaReplayTargetInput"));
    targetInput->setPlaceholderText(quesail::trText(QStringLiteral("例如 orders.events")));
    form->addRow(quesail::trText(QStringLiteral("目标 Topic")), targetInput);

    auto *maxInput = new NumberInput(&dialog);
    maxInput->setObjectName(QStringLiteral("kafkaReplayMaxInput"));
    maxInput->setRange(1, quesail::kMaxKafkaDlqReplayMessages);
    maxInput->setValue(50);
    form->addRow(quesail::trText(QStringLiteral("最大重放条数")), maxInput);

    auto *partitionInput = new NumberInput(&dialog);
    partitionInput->setObjectName(QStringLiteral("kafkaReplayPartitionInput"));
    partitionInput->setRange(-1, 999999);
    partitionInput->setValue(-1);
    partitionInput->setSpecialValueText(quesail::trText(QStringLiteral("全部分区 (-1)")));
    form->addRow(quesail::trText(QStringLiteral("分区")), partitionInput);

    auto *fromOffsetInput = new TextInput(&dialog);
    fromOffsetInput->setObjectName(QStringLiteral("kafkaReplayFromOffsetInput"));
    fromOffsetInput->setPlaceholderText(quesail::trText(QStringLiteral("可选，起始非负位点（留空从保留起点读取）")));
    form->addRow(quesail::trText(QStringLiteral("起始位点")), fromOffsetInput);

    auto *confirmInput = new TextInput(&dialog);
    confirmInput->setObjectName(QStringLiteral("kafkaReplayConfirmInput"));
    confirmInput->setPlaceholderText(quesail::trText(QStringLiteral("输入完整目标 Topic 名称以确认")));
    form->addRow(quesail::trText(QStringLiteral("确认目标 Topic")), confirmInput);

    layout->addLayout(form);

    auto *confirmCheck = new CheckBox(
        quesail::trText(QStringLiteral("我已核对源死信与目标 Topic，确认执行有界重放")), &dialog);
    confirmCheck->setObjectName(QStringLiteral("kafkaReplayConfirmCheck"));
    layout->addWidget(confirmCheck);

    auto *buttons = new FormButtons(&dialog);
    buttons->button(QDialogButtonBox::Save)->setText(quesail::trText(QStringLiteral("生成重放命令")));
    layout->addWidget(buttons);

    auto refreshTheme = [warningLabel] {
        applyDangerBannerTheme(warningLabel);
    };
    bindThemeRefresh(&dialog, refreshTheme);
    refreshTheme();

    quesail::MqValidatedCommand validated;
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        const QString target = targetInput->text().trimmed();
        if (!confirmCheck->isChecked()) {
            MessageDialog::warning(&dialog,
                                   quesail::trText(QStringLiteral("需要确认")),
                                   quesail::trText(QStringLiteral("请先勾选风险确认复选框。")));
            return;
        }
        if (confirmInput->text().trimmed() != target || target.isEmpty()) {
            MessageDialog::warning(&dialog,
                                   quesail::trText(QStringLiteral("确认不匹配")),
                                   quesail::trText(QStringLiteral("请在“确认目标 Topic”中输入完整的目标 Topic 名称。")));
            return;
        }

        quesail::MqKafkaReplayDlqSpec spec;
        spec.sourceTopic = sourceInput->text().trimmed();
        spec.targetTopic = target;
        spec.maxMessages = maxInput->value();
        spec.partition = partitionInput->value();
        const QString fromText = fromOffsetInput->text().trimmed();
        if (!fromText.isEmpty()) {
            bool ok = false;
            const qint64 parsed = fromText.toLongLong(&ok);
            if (!ok || parsed < 0) {
                MessageDialog::warning(&dialog,
                                       quesail::trText(QStringLiteral("参数无效")),
                                       quesail::trText(QStringLiteral("fromOffset 必须为非负整数。")));
                return;
            }
            spec.fromOffset = parsed;
        }

        validated = quesail::buildKafkaReplayDlqCommand(readOnly, spec);
        if (!validated.valid) {
            MessageDialog::warning(&dialog, quesail::trText(QStringLiteral("参数无效")), validated.error);
            return;
        }
        dialog.accept();
    });
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    if (dialog.exec() != QDialog::Accepted || !validated.valid)
        return {};
    return validated;
}

void openBrokerTopologyDlqDialog(QWidget *parent,
                                 quesail::DatabaseKind kind,
                                 const QString &vhost,
                                 const QString &target,
                                 bool readOnly,
                                 std::function<void(const QString &commandJsonText)> onExecute) {
    auto *dlg = new MqTopologyDlqDialog(kind, vhost, target, readOnly, std::move(onExecute), parent);
    dlg->setAttribute(Qt::WA_DeleteOnClose);
    dlg->show();
}

void openMqDeepOpsMenu(QWidget *parent,
                       QWidget *anchorWidget,
                       quesail::DatabaseKind kind,
                       const QString &vhost,
                       const QString &currentGroup,
                       const QString &currentTarget,
                       bool readOnly,
                       std::function<void(const QString &commandJsonText)> onExecuteDraft) {
    if (kind != quesail::DatabaseKind::Kafka) {
        openBrokerTopologyDlqDialog(parent, kind, vhost, currentTarget, readOnly, std::move(onExecuteDraft));
        return;
    }

    ContextMenu menu(parent);
    menu.setObjectName(QStringLiteral("mqDeepOpsMenu"));
    addIconAction(menu, Icon::Protection, QStringLiteral("Kafka 位点安全重置"), parent,
                  [parent, readOnly, currentGroup, currentTarget, onExecuteDraft] {
                      const auto cmd = showKafkaResetOffsetDialog(parent, readOnly, currentGroup, currentTarget, -1);
                      if (cmd.valid && onExecuteDraft)
                          onExecuteDraft(cmd.commandText);
                  })
        ->setEnabled(!readOnly);
    addIconAction(menu, Icon::Refresh, QStringLiteral("Kafka 死信重放"), parent,
                  [parent, readOnly, currentTarget, onExecuteDraft] {
                      const auto cmd = showKafkaReplayDlqDialog(parent, readOnly, currentTarget);
                      if (cmd.valid && onExecuteDraft)
                          onExecuteDraft(cmd.commandText);
                  })
        ->setEnabled(!readOnly);
    menu.addSeparator();
    addIconAction(menu, Icon::Network, QStringLiteral("拓扑与死信工具"), parent,
                  [parent, anchorWidget, kind, vhost, currentTarget, readOnly, onExecuteDraft] {
                      openMqExtendedToolsMenu(parent, anchorWidget, kind, vhost, currentTarget, readOnly, onExecuteDraft);
                  });

    const QPoint pos = anchorWidget
        ? anchorWidget->mapToGlobal(QPoint(0, anchorWidget->height()))
        : QCursor::pos();
    menu.execAt(pos, anchorWidget);
}

} // namespace quesail::ui
