#include "application_settings_safety.hpp"
#include "application_settings_applock.hpp"

#include "components.hpp"
#include "env_watermark_overlay.hpp"
#include "preferences_widgets.hpp"
#include "quesail/driver_host_client.hpp"
#include "quesail/driver_isolation.hpp"
#include "quesail/i18n.hpp"

#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QFrame>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QVBoxLayout>
#include <memory>

void applyDriverIsolationSetting(bool enabled) {
    if (enabled) {
        quesail::registerNativeDriverIsolationHost(
            std::make_shared<quesail::OutOfProcessDriverHost>());
    } else {
        quesail::resetNativeDriverIsolationHost();
    }
}

SqlSafetySettingsSectionHandle buildSqlSafetySettingsSection(
    quesail::ui::PreferenceForm *safety,
    QDialog *dialog,
    const ApplicationSettings &settings) {
    safety->section("执行保护");
    const auto safetyToggle = [&](const QString &text, const char *name, bool checked) {
        auto *box = new quesail::ui::PreferenceSwitch(text);
        box->setObjectName(name);
        box->setChecked(checked);
        safety->addRow(box);
        return box;
    };
    const auto safetyNumber = [&](const QString &label, const char *name, int value,
                                  int minimum, int maximum, const QString &suffix) {
        auto *input = new quesail::ui::NumberInput;
        input->setObjectName(name);
        input->setRange(minimum, maximum);
        input->setValue(value);
        input->setSuffix(suffix);
        safety->addRow(label, input);
        return input;
    };

    const auto &risk = settings.querySafety;
    auto *safetyEnabled = safetyToggle("启用写入风险检查", "settingsSqlSafetyEnabled", risk.enabled);
    auto *safetyWarnings = safetyToggle("在编辑器显示波浪线和行号标记", "settingsSqlSafetyWarnings", risk.warnings);
    auto *safetyConfirm = safetyToggle("危险语句执行前要求确认", "settingsSqlSafetyConfirm", risk.confirm);
    auto *safetyBeforeRun = safetyToggle("执行前只读预查影响范围", "settingsSqlSafetyBeforeRun", risk.previewBeforeRun);
    auto *safetyWhileEditing = safetyToggle("停止输入后预查当前已连接的查询", "settingsSqlSafetyWhileEditing", risk.previewWhileEditing);
    auto *safetyUnmeasured = safetyToggle("范围无法预查时也要求确认", "settingsSqlSafetyUnmeasured", risk.confirmUnmeasured);
    auto *dropNameConfirm = safetyToggle("删除对象时要求输入名称确认", "settingsRequireNameConfirmOnDrop", settings.requireNameConfirmOnDrop);
    auto *checkExtDepsOnSave = safetyToggle("保存表结构前检查跨表外部依赖", "settingsCheckExternalDepsOnTableSave", settings.checkExternalDepsOnTableSave);
    auto *isolateDrivers = safetyToggle("在独立子进程中隔离高风险原生驱动", "settingsIsolateHighRiskNativeDrivers", settings.isolateHighRiskNativeDrivers);

    safety->section("预查阈值");
    auto *safetyRows = safetyNumber("匹配行数达到", "settingsSqlSafetyRows", risk.rowThreshold, 1, 10000, " 行");
    auto *safetyPercent = safetyNumber("匹配比例达到", "settingsSqlSafetyPercent", risk.percentThreshold, 50, 100, " %");
    auto *safetyTimeout = safetyNumber("本次预查最多等待", "settingsSqlSafetyTimeout", risk.timeoutMs, 250, 10000, " ms");
    auto *ddlGuard = new quesail::ui::Select;
    ddlGuard->setObjectName("settingsSqlSafetyDdlGuard");
    ddlGuard->addItem("允许执行", int(quesail::DdlGuardMode::Allow));
    ddlGuard->addItem("执行前确认", int(quesail::DdlGuardMode::Confirm));
    ddlGuard->addItem("禁止执行", int(quesail::DdlGuardMode::Block));
    const int ddlIdx = ddlGuard->findData(int(risk.ddlGuard));
    ddlGuard->setCurrentIndex(ddlIdx >= 0 ? ddlIdx : 0);
    safety->addRow("DDL 语句保护", ddlGuard, "检测 CREATE / ALTER / DROP / TRUNCATE / RENAME 等结构变更语句。");
    auto *safetyNote = new QLabel("预查使用独立会话，结果可能随并发写入变化。含前序语句、临时对象或未提交事务时，只做能确认的静态检查。");
    safetyNote->setWordWrap(true);
    safety->addNote(safetyNote);

    const auto updateSafety = [=] {
        const bool enabled = safetyEnabled->isChecked();
        const bool probe = enabled && (safetyBeforeRun->isChecked() || safetyWhileEditing->isChecked());
        for (auto *control : {safetyWarnings, safetyConfirm, safetyBeforeRun, safetyWhileEditing})
            control->setEnabled(enabled);
        safetyUnmeasured->setEnabled(enabled && safetyConfirm->isChecked() && safetyBeforeRun->isChecked());
        safetyRows->setEnabled(enabled);
        safetyPercent->setEnabled(probe);
        safetyTimeout->setEnabled(probe);
        ddlGuard->setEnabled(enabled);
    };
    for (auto *box : {safetyEnabled, safetyConfirm, safetyBeforeRun, safetyWhileEditing})
        QObject::connect(box, &QCheckBox::toggled, dialog, updateSafety);
    updateSafety();

    safety->section("生产环境水印");
    const auto wm = normalizedProductionWatermarkSettings(settings.productionWatermark);

    auto *previewCard = new QFrame(dialog);
    previewCard->setObjectName(QStringLiteral("settingsPreviewCard"));
    previewCard->setMinimumHeight(132);
    auto *previewLayout = new QVBoxLayout(previewCard);
    previewLayout->setContentsMargins(14, 12, 14, 12);
    previewLayout->setSpacing(6);
    auto *sampleSql = new QLabel(
        QStringLiteral("SELECT order_id, user_id, total_amount, status\n"
                       "FROM prod_orders\n"
                       "WHERE status = 'PAID'\n"
                       "ORDER BY created_at DESC LIMIT 50;"),
        previewCard);
    sampleSql->setProperty("i18nSkip", true);
    sampleSql->setObjectName(QStringLiteral("preferenceHelp"));
    sampleSql->setWordWrap(true);
    previewLayout->addWidget(sampleSql);
    auto *disabledLabel = new QLabel(quesail::trText(QStringLiteral("生产环境水印已关闭")), previewCard);
    disabledLabel->setObjectName(QStringLiteral("preferenceHelp"));
    disabledLabel->setAlignment(Qt::AlignCenter);
    disabledLabel->setVisible(false);
    previewLayout->addWidget(disabledLabel);
    previewLayout->addStretch(1);
    auto *previewOverlay = new quesail::ui::EnvWatermarkOverlay(previewCard);
    previewOverlay->setObjectName(QStringLiteral("settingsWatermarkPreviewOverlay"));
    previewOverlay->configure(quesail::ConnectionEnvironment::Production,
                              QStringLiteral("prod-orders-db"),
                              QStringLiteral("ops_admin"));
    safety->addRow("效果预览", previewCard, "修改下方参数后可在此实时预览生产环境水印效果。", true);

    auto *wmEnabled = safetyToggle("启用生产环境水印", "settingsProdWatermarkEnabled", wm.enabled);
    auto *wmText = new quesail::ui::TextInput;
    wmText->setObjectName(QStringLiteral("settingsProdWatermarkText"));
    wmText->setMaxLength(128);
    wmText->setPlaceholderText(QStringLiteral("生产环境 · PRODUCTION"));
    wmText->setText(wm.customText);
    safety->addRow("自定义水印文案", wmText, "留空时默认显示「生产环境 · PRODUCTION」。");
    auto *wmShowConn = safetyToggle("显示连接与用户名", "settingsProdWatermarkShowConnection", wm.showConnectionInfo);
    auto *wmShowTime = safetyToggle("显示时间戳", "settingsProdWatermarkShowTimestamp", wm.showTimestamp);

    auto *wmTone = new quesail::ui::Select;
    wmTone->setObjectName(QStringLiteral("settingsProdWatermarkTone"));
    wmTone->addItem("警示红", QStringLiteral("danger"));
    wmTone->addItem("提醒橙", QStringLiteral("warning"));
    wmTone->addItem("主题强调色", QStringLiteral("accent"));
    wmTone->addItem("中性灰", QStringLiteral("neutral"));
    const int toneIdx = wmTone->findData(wm.tone);
    wmTone->setCurrentIndex(toneIdx >= 0 ? toneIdx : 0);
    safety->addRow("水印色调", wmTone, "跟随当前界面主题语义色自动适配浅色与深色模式。");

    auto *wmFontSize = safetyNumber("字体大小", "settingsProdWatermarkFontSize", wm.fontSize, 8, 32, " pt");
    auto *wmOpacity = safetyNumber("不透明度", "settingsProdWatermarkOpacity", wm.opacityPercent, 2, 45, " %");
    auto *wmAngle = safetyNumber("倾斜角度", "settingsProdWatermarkAngle", wm.angle, -90, 90, " °");
    auto *wmGapX = safetyNumber("水平间距", "settingsProdWatermarkGapX", wm.gapX, 20, 400, " px");
    auto *wmGapY = safetyNumber("垂直间距", "settingsProdWatermarkGapY", wm.gapY, 20, 400, " px");

    auto *wmReset = new quesail::ui::PushButton(quesail::trText(QStringLiteral("恢复默认样式")), dialog);
    wmReset->setObjectName(QStringLiteral("settingsProdWatermarkReset"));
    safety->addRow("水印样式预设", wmReset, "将生产环境水印恢复为默认文案、色调、字号、透明度、角度与间距。");

    const auto readDraft = [=] {
        ProductionWatermarkSettings draft;
        draft.enabled = wmEnabled->isChecked();
        draft.customText = wmText->text();
        draft.showConnectionInfo = wmShowConn->isChecked();
        draft.showTimestamp = wmShowTime->isChecked();
        draft.tone = wmTone->currentData().toString();
        draft.fontSize = wmFontSize->value();
        draft.opacityPercent = wmOpacity->value();
        draft.angle = wmAngle->value();
        draft.gapX = wmGapX->value();
        draft.gapY = wmGapY->value();
        return normalizedProductionWatermarkSettings(draft);
    };

    const auto refreshPreview = [=] {
        const ProductionWatermarkSettings draft = readDraft();
        const bool enabled = draft.enabled;
        for (QWidget *control : {static_cast<QWidget *>(wmText),
                                 static_cast<QWidget *>(wmShowConn),
                                 static_cast<QWidget *>(wmShowTime),
                                 static_cast<QWidget *>(wmTone),
                                 static_cast<QWidget *>(wmFontSize),
                                 static_cast<QWidget *>(wmOpacity),
                                 static_cast<QWidget *>(wmAngle),
                                 static_cast<QWidget *>(wmGapX),
                                 static_cast<QWidget *>(wmGapY)}) {
            control->setEnabled(enabled);
        }
        disabledLabel->setVisible(!enabled);
        previewOverlay->setStyleOverride(draft);
    };

    const auto applyWatermarkToControls = [=](const ProductionWatermarkSettings &raw) {
        const ProductionWatermarkSettings next = normalizedProductionWatermarkSettings(raw);
        const QSignalBlocker b1(wmEnabled);
        const QSignalBlocker b2(wmText);
        const QSignalBlocker b3(wmShowConn);
        const QSignalBlocker b4(wmShowTime);
        const QSignalBlocker b5(wmTone);
        const QSignalBlocker b6(wmFontSize);
        const QSignalBlocker b7(wmOpacity);
        const QSignalBlocker b8(wmAngle);
        const QSignalBlocker b9(wmGapX);
        const QSignalBlocker b10(wmGapY);
        wmEnabled->setChecked(next.enabled);
        wmText->setText(next.customText);
        wmShowConn->setChecked(next.showConnectionInfo);
        wmShowTime->setChecked(next.showTimestamp);
        const int idx = wmTone->findData(next.tone);
        wmTone->setCurrentIndex(idx >= 0 ? idx : 0);
        wmFontSize->setValue(next.fontSize);
        wmOpacity->setValue(next.opacityPercent);
        wmAngle->setValue(next.angle);
        wmGapX->setValue(next.gapX);
        wmGapY->setValue(next.gapY);
        refreshPreview();
    };

    QObject::connect(wmEnabled, &QCheckBox::toggled, dialog, refreshPreview);
    QObject::connect(wmText, &QLineEdit::textChanged, dialog, refreshPreview);
    QObject::connect(wmShowConn, &QCheckBox::toggled, dialog, refreshPreview);
    QObject::connect(wmShowTime, &QCheckBox::toggled, dialog, refreshPreview);
    QObject::connect(wmTone, qOverload<int>(&QComboBox::currentIndexChanged), dialog, refreshPreview);
    for (auto *spin : {wmFontSize, wmOpacity, wmAngle, wmGapX, wmGapY})
        QObject::connect(spin, qOverload<int>(&QSpinBox::valueChanged), dialog, refreshPreview);
    QObject::connect(wmReset, &QPushButton::clicked, dialog, [applyWatermarkToControls] {
        applyWatermarkToControls(ProductionWatermarkSettings{});
    });

    refreshPreview();

    auto appLockSection = buildAppLockSettingsSection(
        safety, dialog, settings, [dialog] {
            QWidget *owner = dialog ? dialog->parentWidget() : nullptr;
            if (dialog)
                dialog->accept();
            if (owner) {
                if (auto *act = owner->findChild<QAction *>(QStringLiteral("actionLockWorkspace")))
                    act->trigger();
            }
        });

    SqlSafetySettingsSectionHandle handle;
    handle.load = [=](const ApplicationSettings &next) {
        const auto &r = next.querySafety;
        {
            const QSignalBlocker b1(safetyEnabled);
            const QSignalBlocker b2(safetyWarnings);
            const QSignalBlocker b3(safetyConfirm);
            const QSignalBlocker b4(safetyBeforeRun);
            const QSignalBlocker b5(safetyWhileEditing);
            const QSignalBlocker b6(safetyUnmeasured);
            const QSignalBlocker b7(dropNameConfirm);
            const QSignalBlocker b8(safetyRows);
            const QSignalBlocker b9(safetyPercent);
            const QSignalBlocker b10(safetyTimeout);
            const QSignalBlocker b11(ddlGuard);
            safetyEnabled->setChecked(r.enabled);
            safetyWarnings->setChecked(r.warnings);
            safetyConfirm->setChecked(r.confirm);
            safetyBeforeRun->setChecked(r.previewBeforeRun);
            safetyWhileEditing->setChecked(r.previewWhileEditing);
            safetyUnmeasured->setChecked(r.confirmUnmeasured);
            dropNameConfirm->setChecked(next.requireNameConfirmOnDrop);
            checkExtDepsOnSave->setChecked(next.checkExternalDepsOnTableSave);
            isolateDrivers->setChecked(next.isolateHighRiskNativeDrivers);
            safetyRows->setValue(r.rowThreshold);
            safetyPercent->setValue(r.percentThreshold);
            safetyTimeout->setValue(r.timeoutMs);
            const int dIdx = ddlGuard->findData(int(r.ddlGuard));
            ddlGuard->setCurrentIndex(dIdx >= 0 ? dIdx : 0);
        }
        updateSafety();
        applyWatermarkToControls(next.productionWatermark);
        if (appLockSection.load)
            appLockSection.load(next);
    };
    handle.commit = [=](ApplicationSettings &target) {
        target.querySafety = {
            safetyEnabled->isChecked(),
            safetyConfirm->isChecked(),
            safetyWarnings->isChecked(),
            safetyBeforeRun->isChecked(),
            safetyWhileEditing->isChecked(),
            safetyUnmeasured->isChecked(),
            safetyRows->value(),
            safetyPercent->value(),
            safetyTimeout->value(),
            quesail::DdlGuardMode(ddlGuard->currentData().toInt()),
        };
        target.requireNameConfirmOnDrop = dropNameConfirm->isChecked();
        target.checkExternalDepsOnTableSave = checkExtDepsOnSave->isChecked();
        target.isolateHighRiskNativeDrivers = isolateDrivers->isChecked();
        target.productionWatermark = readDraft();
        if (appLockSection.commit)
            appLockSection.commit(target);
    };
    return handle;
}
