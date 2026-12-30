// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "application_settings_editor_behavior.hpp"

#include "application_settings_editor_prefs.hpp"
#include "components.hpp"
#include "preferences_widgets.hpp"
#include "quesail/database_types.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QSignalBlocker>
#include <QSpinBox>
#include <memory>

using quesail::ui::PreferenceSwitch;

namespace {

const QVector<quesail::DatabaseKind> &sqlParamDialectChoices() {
    static const QVector<quesail::DatabaseKind> kKinds = {
        quesail::DatabaseKind::MySQL,
        quesail::DatabaseKind::MariaDB,
        quesail::DatabaseKind::PostgreSQL,
        quesail::DatabaseKind::SQLite,
        quesail::DatabaseKind::SQLServer,
        quesail::DatabaseKind::Oracle,
        quesail::DatabaseKind::Dameng,
        quesail::DatabaseKind::ClickHouse,
        quesail::DatabaseKind::Doris,
        quesail::DatabaseKind::StarRocks,
        quesail::DatabaseKind::DuckDb,
        quesail::DatabaseKind::OceanBase,
        quesail::DatabaseKind::TiDB,
        quesail::DatabaseKind::Kingbase,
        quesail::DatabaseKind::GaussDb,
        quesail::DatabaseKind::Snowflake,
        quesail::DatabaseKind::Trino,
        quesail::DatabaseKind::Hive,
        quesail::DatabaseKind::Kyuubi,
    };
    return kKinds;
}

} // namespace

EditorBehaviorSettingsSectionHandle buildEditorBehaviorSettingsSection(
    quesail::ui::PreferenceForm *editor,
    QDialog *dialog,
    const ApplicationSettings &settings,
    quesail::ui::PreferenceSwitch *minimalQuotingSwitch,
    QCheckBox *formatOnSaveCheck) {
    editor->section("编辑与保存行为");

    auto *maxMultiCursors = new quesail::ui::NumberInput;
    maxMultiCursors->setObjectName(QStringLiteral("settingsMultiCursorMaxSelections"));
    maxMultiCursors->setRange(100, 10000);
    maxMultiCursors->setSingleStep(100);
    maxMultiCursors->setValue(qBound(100, settings.multiCursorMaxSelections, 10000));
    editor->addRow("全部选中最大数量", maxMultiCursors,
                   "限制“全部选中”一次创建的选区数量（100–10000）。");

    auto *savedSqlTarget = new quesail::ui::Select;
    savedSqlTarget->setObjectName(QStringLiteral("settingsSavedSqlOpenTarget"));
    savedSqlTarget->addItem("保存时的目标", QStringLiteral("saved"));
    savedSqlTarget->addItem("当前连接", QStringLiteral("current"));
    savedSqlTarget->setCurrentIndex(qMax(0, savedSqlTarget->findData(normalizeSavedSqlOpenTarget(settings.savedSqlOpenTarget))));
    editor->addRow("打开已保存 SQL 时的默认目标", savedSqlTarget,
                   "使用 SQL 文件保存时记录的连接、数据库和 Schema；切换为“当前连接”则始终绑定当前活动目标。");

    auto *aiSqlTarget = new quesail::ui::Select;
    aiSqlTarget->setObjectName(QStringLiteral("settingsAiGeneratedSqlTarget"));
    aiSqlTarget->addItem("当前编辑器（推荐）", QStringLiteral("current"));
    aiSqlTarget->addItem("新建标签页", QStringLiteral("newTab"));
    aiSqlTarget->setCurrentIndex(qMax(0, aiSqlTarget->findData(normalizeAiGeneratedSqlTarget(settings.aiGeneratedSqlTarget))));
    editor->addRow("AI 生成 SQL 的目标编辑器", aiSqlTarget,
                   "优先应用到当前处于活动状态且连接、数据库和模式匹配的编辑器；若不匹配则使用首个匹配的编辑器或新建标签页。");

    auto *confirmCloseUnsaved = new PreferenceSwitch("关闭未保存 SQL 前弹出确认");
    confirmCloseUnsaved->setObjectName(QStringLiteral("settingsConfirmCloseUnsavedQueryTab"));
    confirmCloseUnsaved->setChecked(settings.confirmCloseUnsavedQueryTab);
    editor->addRow(confirmCloseUnsaved,
                   "关闭后，有未保存内容的 SQL 标签页会直接关闭，不再弹出保存确认。");

    auto *unsavedOnExit = new quesail::ui::Select;
    unsavedOnExit->setObjectName(QStringLiteral("settingsUnsavedSqlOnExit"));
    unsavedOnExit->addItem("保留草稿（下次启动恢复）", QStringLiteral("keep"));
    unsavedOnExit->addItem("退出前询问是否保存", QStringLiteral("ask"));
    unsavedOnExit->addItem("直接丢弃", QStringLiteral("discard"));
    unsavedOnExit->setCurrentIndex(qMax(0, unsavedOnExit->findData(normalizeUnsavedSqlOnExit(settings.unsavedSqlOnExit))));
    editor->addRow("退出时的未保存 SQL", unsavedOnExit,
                   "保留的草稿将在下次启动时恢复，需允许启动时恢复工作区标签。");

    auto *includeDbInSql = new PreferenceSwitch("生成 SQL 时包含数据库名");
    includeDbInSql->setObjectName(QStringLiteral("settingsIncludeDatabaseInGeneratedSql"));
    includeDbInSql->setChecked(settings.includeDatabaseInGeneratedSql);
    editor->addRow(includeDbInSql,
                   "数据库支持时，生成的表 SQL 将使用限定名（如 SQL Server 为“数据库名.schema.表名”），而不只包含表名。");

    auto *quoteGeneratedIdents = new PreferenceSwitch("生成 SQL 时为标识符添加引号");
    quoteGeneratedIdents->setObjectName(QStringLiteral("settingsQuoteGeneratedSqlIdentifiers"));
    quoteGeneratedIdents->setChecked(!settings.minimalSqlIdentifierQuoting);
    editor->addRow(quoteGeneratedIdents,
                   "关闭后，生成 SQL 中的普通标识符将不再使用数据库方言引号。保留字、特殊字符或大小写敏感名称仍自动添加引号。");

    auto *formatSqlOnSave = new PreferenceSwitch("保存 SQL 文件时格式化 SQL");
    formatSqlOnSave->setObjectName(QStringLiteral("settingsEditorFormatSqlOnSave"));
    formatSqlOnSave->setChecked(settings.formatSqlOnSave);
    editor->addRow(formatSqlOnSave,
                   "保存 SQL 文件时自动格式化 SQL，包括通过查询库保存的文件以及将新查询保存为 .sql 文件等场景。");

    if (minimalQuotingSwitch) {
        QObject::connect(quoteGeneratedIdents, &QCheckBox::toggled, dialog,
                         [minimalQuotingSwitch](bool checked) {
                             const QSignalBlocker blocker(minimalQuotingSwitch);
                             minimalQuotingSwitch->setChecked(!checked);
                         });
        QObject::connect(minimalQuotingSwitch, &QCheckBox::toggled, dialog,
                         [quoteGeneratedIdents](bool minimal) {
                             const QSignalBlocker blocker(quoteGeneratedIdents);
                             quoteGeneratedIdents->setChecked(!minimal);
                         });
    }
    if (formatOnSaveCheck) {
        QObject::connect(formatSqlOnSave, &QCheckBox::toggled, dialog,
                         [formatOnSaveCheck](bool checked) {
                             const QSignalBlocker blocker(formatOnSaveCheck);
                             formatOnSaveCheck->setChecked(checked);
                         });
        QObject::connect(formatOnSaveCheck, &QCheckBox::toggled, dialog,
                         [formatSqlOnSave](bool checked) {
                             const QSignalBlocker blocker(formatSqlOnSave);
                             formatSqlOnSave->setChecked(checked);
                         });
    }

    editor->section("SQL 变量与占位符替换");
    auto draft = std::make_shared<SqlParamSubstitutionSettings>(settings.sqlParamSubstitution);
    auto updatingUi = std::make_shared<bool>(false);

    auto *paramSubEnabled = new PreferenceSwitch("启用替换");
    paramSubEnabled->setObjectName(QStringLiteral("settingsSqlParamSubEnabled"));
    paramSubEnabled->setChecked(draft->enabled);
    editor->addRow(paramSubEnabled,
                   "按数据库类型选择执行 SQL 前替换哪些变量与占位符语法，默认全部开启。");

    auto *paramDialect = new quesail::ui::Select;
    paramDialect->setObjectName(QStringLiteral("settingsSqlParamSubDialect"));
    paramDialect->addItem("默认（全部数据库）", QString());
    for (quesail::DatabaseKind kind : sqlParamDialectChoices())
        paramDialect->addItem(quesail::databaseKindName(kind), quesail::databaseKindKey(kind));
    editor->addRow("数据库范围", paramDialect);

    auto *allowPositional = new PreferenceSwitch("? 位置占位符");
    allowPositional->setObjectName(QStringLiteral("settingsSqlParamPositional"));
    editor->addRow(allowPositional, "关闭后保留 SQL 中的原始 ? 字符（例如 JSONB 运算符）。");

    auto *allowColon = new PreferenceSwitch(":name 命名占位符");
    allowColon->setObjectName(QStringLiteral("settingsSqlParamColon"));
    editor->addRow(allowColon, "关闭后不再将 :name 识别为查询参数。");

    auto *allowMustache = new PreferenceSwitch("{{name}} 模板占位符");
    allowMustache->setObjectName(QStringLiteral("settingsSqlParamMustache"));
    editor->addRow(allowMustache, "控制执行前是否提示并替换 {{name}} 模板变量。");

    auto *allowDollarBrace = new PreferenceSwitch("${name} 变量占位符");
    allowDollarBrace->setObjectName(QStringLiteral("settingsSqlParamDollarBrace"));
    editor->addRow(allowDollarBrace, "控制执行前是否提示并替换 ${name} 变量。");

    const auto syncSyntaxControls = [draft, updatingUi, paramSubEnabled, paramDialect,
                                     allowPositional, allowColon, allowMustache, allowDollarBrace] {
        *updatingUi = true;
        const bool enabled = paramSubEnabled->isChecked();
        paramDialect->setEnabled(enabled);
        allowPositional->setEnabled(enabled);
        allowColon->setEnabled(enabled);
        allowMustache->setEnabled(enabled);
        allowDollarBrace->setEnabled(enabled);

        const QString key = paramDialect->currentData().toString().trimmed().toLower();
        const SqlParamSyntaxPolicy policy = key.isEmpty()
            ? draft->defaultPolicy
            : draft->perDialect.value(key, draft->defaultPolicy);
        const QSignalBlocker b1(allowPositional), b2(allowColon), b3(allowMustache), b4(allowDollarBrace);
        allowPositional->setChecked(policy.positional);
        allowColon->setChecked(policy.colon);
        allowMustache->setChecked(policy.mustache);
        allowDollarBrace->setChecked(policy.dollarBrace);
        *updatingUi = false;
    };

    const auto storeCurrentScope = [draft, updatingUi, paramSubEnabled, paramDialect,
                                    allowPositional, allowColon, allowMustache, allowDollarBrace] {
        if (*updatingUi)
            return;
        draft->enabled = paramSubEnabled->isChecked();
        SqlParamSyntaxPolicy policy;
        policy.positional = allowPositional->isChecked();
        policy.colon = allowColon->isChecked();
        policy.mustache = allowMustache->isChecked();
        policy.dollarBrace = allowDollarBrace->isChecked();
        const QString key = paramDialect->currentData().toString().trimmed().toLower();
        if (key.isEmpty())
            draft->defaultPolicy = policy;
        else
            draft->perDialect.insert(key, policy);
    };

    QObject::connect(paramSubEnabled, &QCheckBox::toggled, dialog, [storeCurrentScope, syncSyntaxControls](bool) {
        storeCurrentScope();
        syncSyntaxControls();
    });
    QObject::connect(paramDialect, qOverload<int>(&QComboBox::currentIndexChanged), dialog,
                     [syncSyntaxControls](int) { syncSyntaxControls(); });
    for (PreferenceSwitch *sw : {allowPositional, allowColon, allowMustache, allowDollarBrace}) {
        QObject::connect(sw, &QCheckBox::toggled, dialog, [storeCurrentScope](bool) {
            storeCurrentScope();
        });
    }
    syncSyntaxControls();

    editor->section("表别名自动补全");
    auto *autoAliasMode = new quesail::ui::Select;
    autoAliasMode->setObjectName(QStringLiteral("settingsCompletionAutoTableAlias"));
    autoAliasMode->addItem("关闭（默认）", QStringLiteral("off"));
    autoAliasMode->addItem("仅多表 JOIN 时", QStringLiteral("join_only"));
    autoAliasMode->addItem("所有允许别名的查询源", QStringLiteral("always"));
    autoAliasMode->setCurrentIndex(qMax(0, autoAliasMode->findData(normalizeCompletionAutoTableAlias(settings.completionAutoTableAlias))));
    editor->addRow("补全表名时自动添加别名", autoAliasMode,
                   "仅在语法允许别名的 FROM、JOIN、MERGE 等查询源位置生效；不会为 SHOW COLUMNS、DDL、INSERT INTO 或 MySQL 单表 DELETE FROM 追加别名。");

    auto *aliasStyle = new quesail::ui::Select;
    aliasStyle->setObjectName(QStringLiteral("settingsCompletionTableAliasStyle"));
    aliasStyle->addItem("首字母缩写（如 order_items → oi）", QStringLiteral("initials"));
    aliasStyle->addItem("前缀简写（如 students → st）", QStringLiteral("short_prefix"));
    aliasStyle->setCurrentIndex(qMax(0, aliasStyle->findData(normalizeCompletionTableAliasStyle(settings.completionTableAliasStyle))));
    editor->addRow("自动别名生成规则", aliasStyle);

    auto *aliasUseAs = new PreferenceSwitch("自动别名时添加 AS 关键字");
    aliasUseAs->setObjectName(QStringLiteral("settingsCompletionTableAliasUseAs"));
    aliasUseAs->setChecked(settings.completionTableAliasUseAs);
    editor->addRow(aliasUseAs, "开启后生成如 students AS s；Oracle 表别名不支持 AS，将自动省略。");

    auto syncAliasControls = [autoAliasMode, aliasStyle, aliasUseAs] {
        const bool active = normalizeCompletionAutoTableAlias(autoAliasMode->currentData().toString()) != QLatin1String("off");
        aliasStyle->setEnabled(active);
        aliasUseAs->setEnabled(active);
    };
    QObject::connect(autoAliasMode, qOverload<int>(&QComboBox::currentIndexChanged), dialog,
                     [syncAliasControls](int) { syncAliasControls(); });
    syncAliasControls();

    EditorBehaviorSettingsSectionHandle handle;
    handle.load = [maxMultiCursors, savedSqlTarget, aiSqlTarget, confirmCloseUnsaved, unsavedOnExit,
                   includeDbInSql, quoteGeneratedIdents, formatSqlOnSave,
                   autoAliasMode, aliasStyle, aliasUseAs, syncAliasControls,
                   draft, paramSubEnabled, paramDialect, syncSyntaxControls](const ApplicationSettings &s) {
        maxMultiCursors->setValue(qBound(100, s.multiCursorMaxSelections, 10000));
        savedSqlTarget->setCurrentIndex(qMax(0, savedSqlTarget->findData(normalizeSavedSqlOpenTarget(s.savedSqlOpenTarget))));
        aiSqlTarget->setCurrentIndex(qMax(0, aiSqlTarget->findData(normalizeAiGeneratedSqlTarget(s.aiGeneratedSqlTarget))));
        confirmCloseUnsaved->setChecked(s.confirmCloseUnsavedQueryTab);
        unsavedOnExit->setCurrentIndex(qMax(0, unsavedOnExit->findData(normalizeUnsavedSqlOnExit(s.unsavedSqlOnExit))));
        includeDbInSql->setChecked(s.includeDatabaseInGeneratedSql);
        {
            const QSignalBlocker b1(quoteGeneratedIdents), b2(formatSqlOnSave);
            quoteGeneratedIdents->setChecked(!s.minimalSqlIdentifierQuoting);
            formatSqlOnSave->setChecked(s.formatSqlOnSave);
        }
        {
            const QSignalBlocker ba(autoAliasMode), bs(aliasStyle), bas(aliasUseAs);
            autoAliasMode->setCurrentIndex(qMax(0, autoAliasMode->findData(normalizeCompletionAutoTableAlias(s.completionAutoTableAlias))));
            aliasStyle->setCurrentIndex(qMax(0, aliasStyle->findData(normalizeCompletionTableAliasStyle(s.completionTableAliasStyle))));
            aliasUseAs->setChecked(s.completionTableAliasUseAs);
        }
        syncAliasControls();
        *draft = s.sqlParamSubstitution;
        const QSignalBlocker bEnabled(paramSubEnabled), bDialect(paramDialect);
        paramSubEnabled->setChecked(draft->enabled);
        paramDialect->setCurrentIndex(0);
        syncSyntaxControls();
    };
    handle.commit = [maxMultiCursors, savedSqlTarget, aiSqlTarget, confirmCloseUnsaved, unsavedOnExit,
                     includeDbInSql, quoteGeneratedIdents, formatSqlOnSave,
                     autoAliasMode, aliasStyle, aliasUseAs,
                     draft, storeCurrentScope](ApplicationSettings &s) {
        s.multiCursorMaxSelections = qBound(100, maxMultiCursors->value(), 10000);
        s.savedSqlOpenTarget = normalizeSavedSqlOpenTarget(savedSqlTarget->currentData().toString());
        s.aiGeneratedSqlTarget = normalizeAiGeneratedSqlTarget(aiSqlTarget->currentData().toString());
        s.confirmCloseUnsavedQueryTab = confirmCloseUnsaved->isChecked();
        s.unsavedSqlOnExit = normalizeUnsavedSqlOnExit(unsavedOnExit->currentData().toString());
        s.includeDatabaseInGeneratedSql = includeDbInSql->isChecked();
        s.minimalSqlIdentifierQuoting = !quoteGeneratedIdents->isChecked();
        s.formatSqlOnSave = formatSqlOnSave->isChecked();
        s.completionAutoTableAlias = normalizeCompletionAutoTableAlias(autoAliasMode->currentData().toString());
        s.completionTableAliasStyle = normalizeCompletionTableAliasStyle(aliasStyle->currentData().toString());
        s.completionTableAliasUseAs = aliasUseAs->isChecked();
        storeCurrentScope();
        s.sqlParamSubstitution = *draft;
    };
    return handle;
}
