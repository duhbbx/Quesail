// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "application_settings_editor_prefs.hpp"

#include "components.hpp"
#include "preferences_widgets.hpp"
#include "quesail/database_types.hpp"
#include "quesail/i18n.hpp"

#include <QJsonObject>

namespace {

SqlParamSyntaxPolicy readSyntaxPolicy(const QJsonObject &obj, const SqlParamSyntaxPolicy &fallback) {
    SqlParamSyntaxPolicy policy = fallback;
    if (obj.contains(QStringLiteral("positional")) && obj.value(QStringLiteral("positional")).isBool())
        policy.positional = obj.value(QStringLiteral("positional")).toBool();
    if (obj.contains(QStringLiteral("colon")) && obj.value(QStringLiteral("colon")).isBool())
        policy.colon = obj.value(QStringLiteral("colon")).toBool();
    if (obj.contains(QStringLiteral("mustache")) && obj.value(QStringLiteral("mustache")).isBool())
        policy.mustache = obj.value(QStringLiteral("mustache")).toBool();
    if (obj.contains(QStringLiteral("dollarBrace")) && obj.value(QStringLiteral("dollarBrace")).isBool())
        policy.dollarBrace = obj.value(QStringLiteral("dollarBrace")).toBool();
    return policy;
}

QJsonObject writeSyntaxPolicy(const SqlParamSyntaxPolicy &policy) {
    QJsonObject obj;
    obj.insert(QStringLiteral("positional"), policy.positional);
    obj.insert(QStringLiteral("colon"), policy.colon);
    obj.insert(QStringLiteral("mustache"), policy.mustache);
    obj.insert(QStringLiteral("dollarBrace"), policy.dollarBrace);
    return obj;
}

QJsonObject writeSqlParamSubstitution(const SqlParamSubstitutionSettings &sub) {
    QJsonObject obj;
    obj.insert(QStringLiteral("enabled"), sub.enabled);
    obj.insert(QStringLiteral("default"), writeSyntaxPolicy(sub.defaultPolicy));
    QJsonObject dialects;
    for (auto it = sub.perDialect.cbegin(); it != sub.perDialect.cend(); ++it) {
        if (!it.key().trimmed().isEmpty())
            dialects.insert(it.key().trimmed().toLower(), writeSyntaxPolicy(it.value()));
    }
    if (!dialects.isEmpty())
        obj.insert(QStringLiteral("perDialect"), dialects);
    return obj;
}

void readSqlParamSubstitution(const QJsonObject &obj, SqlParamSubstitutionSettings &sub) {
    if (obj.contains(QStringLiteral("enabled")) && obj.value(QStringLiteral("enabled")).isBool())
        sub.enabled = obj.value(QStringLiteral("enabled")).toBool();
    if (obj.value(QStringLiteral("default")).isObject())
        sub.defaultPolicy = readSyntaxPolicy(obj.value(QStringLiteral("default")).toObject(), sub.defaultPolicy);
    if (obj.value(QStringLiteral("perDialect")).isObject()) {
        sub.perDialect.clear();
        const QJsonObject dialects = obj.value(QStringLiteral("perDialect")).toObject();
        for (auto it = dialects.constBegin(); it != dialects.constEnd(); ++it) {
            if (!it.value().isObject())
                continue;
            const QString key = it.key().trimmed().toLower();
            if (!key.isEmpty() && int(sub.perDialect.size()) < 128)
                sub.perDialect.insert(key, readSyntaxPolicy(it.value().toObject(), sub.defaultPolicy));
        }
    }
}

} // namespace

QString normalizeSavedSqlOpenTarget(const QString &value) {
    const QString v = value.trimmed().toLower();
    if (v == QLatin1String("current"))
        return QStringLiteral("current");
    return QStringLiteral("saved");
}

QString normalizeAiGeneratedSqlTarget(const QString &value) {
    const QString v = value.trimmed().toLower();
    if (v == QLatin1String("newtab"))
        return QStringLiteral("newTab");
    return QStringLiteral("current");
}

QString normalizeUnsavedSqlOnExit(const QString &value) {
    const QString v = value.trimmed().toLower();
    if (v == QLatin1String("ask") || v == QLatin1String("discard"))
        return v;
    return QStringLiteral("keep");
}

QString normalizeCompletionAutoTableAlias(const QString &value) {
    const QString v = value.trimmed().toLower();
    if (v == QLatin1String("join_only") || v == QLatin1String("joinonly"))
        return QStringLiteral("join_only");
    if (v == QLatin1String("always") || v == QLatin1String("always_dml_source"))
        return QStringLiteral("always");
    return QStringLiteral("off");
}

QString normalizeCompletionTableAliasStyle(const QString &value) {
    const QString v = value.trimmed().toLower();
    if (v == QLatin1String("short_prefix") || v == QLatin1String("shortprefix"))
        return QStringLiteral("short_prefix");
    return QStringLiteral("initials");
}

SqlParamSyntaxPolicy effectiveSqlParamPolicy(const SqlParamSubstitutionSettings &settings,
                                             quesail::DatabaseKind kind) {
    if (!settings.enabled) {
        SqlParamSyntaxPolicy off;
        off.positional = false;
        off.colon = false;
        off.mustache = false;
        off.dollarBrace = false;
        return off;
    }
    const QString key = quesail::databaseKindKey(kind).trimmed().toLower();
    const auto it = settings.perDialect.constFind(key);
    if (it != settings.perDialect.constEnd())
        return it.value();
    return settings.defaultPolicy;
}

void readEditorBehaviorSettings(ApplicationSettings &s, const QJsonObject &root) {
    if (root.contains(QStringLiteral("multiCursorMaxSelections")))
        s.multiCursorMaxSelections = qBound(100, root.value(QStringLiteral("multiCursorMaxSelections")).toInt(1000), 10000);
    s.savedSqlOpenTarget = normalizeSavedSqlOpenTarget(
        root.value(QStringLiteral("savedSqlOpenTarget")).toString(QStringLiteral("saved")));
    s.aiGeneratedSqlTarget = normalizeAiGeneratedSqlTarget(
        root.value(QStringLiteral("aiGeneratedSqlTarget")).toString(QStringLiteral("current")));
    s.unsavedSqlOnExit = normalizeUnsavedSqlOnExit(
        root.value(QStringLiteral("unsavedSqlOnExit")).toString(QStringLiteral("keep")));
    if (root.contains(QStringLiteral("includeDatabaseInGeneratedSql")))
        s.includeDatabaseInGeneratedSql = root.value(QStringLiteral("includeDatabaseInGeneratedSql")).toBool(false);
    if (root.contains(QStringLiteral("completionAutoTableAlias")))
        s.completionAutoTableAlias = normalizeCompletionAutoTableAlias(root.value(QStringLiteral("completionAutoTableAlias")).toString());
    if (root.contains(QStringLiteral("completionTableAliasStyle")))
        s.completionTableAliasStyle = normalizeCompletionTableAliasStyle(root.value(QStringLiteral("completionTableAliasStyle")).toString());
    if (root.contains(QStringLiteral("completionTableAliasUseAs")))
        s.completionTableAliasUseAs = root.value(QStringLiteral("completionTableAliasUseAs")).toBool(false);
    if (root.value(QStringLiteral("sqlParamSubstitution")).isObject())
        readSqlParamSubstitution(root.value(QStringLiteral("sqlParamSubstitution")).toObject(), s.sqlParamSubstitution);
    if (root.contains(QStringLiteral("idleSessionTimeoutMinutes")))
        s.idleSessionTimeoutMinutes = qBound(0, root.value(QStringLiteral("idleSessionTimeoutMinutes")).toInt(15), 240);
}

void writeEditorBehaviorSettings(const ApplicationSettings &s, QJsonObject &data) {
    data.insert(QStringLiteral("multiCursorMaxSelections"), qBound(100, s.multiCursorMaxSelections, 10000));
    data.insert(QStringLiteral("savedSqlOpenTarget"), normalizeSavedSqlOpenTarget(s.savedSqlOpenTarget));
    data.insert(QStringLiteral("aiGeneratedSqlTarget"), normalizeAiGeneratedSqlTarget(s.aiGeneratedSqlTarget));
    data.insert(QStringLiteral("unsavedSqlOnExit"), normalizeUnsavedSqlOnExit(s.unsavedSqlOnExit));
    data.insert(QStringLiteral("includeDatabaseInGeneratedSql"), s.includeDatabaseInGeneratedSql);
    data.insert(QStringLiteral("completionAutoTableAlias"), normalizeCompletionAutoTableAlias(s.completionAutoTableAlias));
    data.insert(QStringLiteral("completionTableAliasStyle"), normalizeCompletionTableAliasStyle(s.completionTableAliasStyle));
    data.insert(QStringLiteral("completionTableAliasUseAs"), s.completionTableAliasUseAs);
    data.insert(QStringLiteral("sqlParamSubstitution"), writeSqlParamSubstitution(s.sqlParamSubstitution));
    data.insert(QStringLiteral("idleSessionTimeoutMinutes"), qBound(0, s.idleSessionTimeoutMinutes, 240));
}

void exportEditorBehaviorSettings(const ApplicationSettings &s, QJsonObject &obj) {
    writeEditorBehaviorSettings(s, obj);
}

void importEditorBehaviorSettings(const QJsonObject &obj, ApplicationSettings &target) {
    if (obj.contains(QStringLiteral("multiCursorMaxSelections")))
        target.multiCursorMaxSelections = qBound(100, obj.value(QStringLiteral("multiCursorMaxSelections")).toInt(target.multiCursorMaxSelections), 10000);
    if (obj.contains(QStringLiteral("savedSqlOpenTarget")))
        target.savedSqlOpenTarget = normalizeSavedSqlOpenTarget(obj.value(QStringLiteral("savedSqlOpenTarget")).toString());
    if (obj.contains(QStringLiteral("aiGeneratedSqlTarget")))
        target.aiGeneratedSqlTarget = normalizeAiGeneratedSqlTarget(obj.value(QStringLiteral("aiGeneratedSqlTarget")).toString());
    if (obj.contains(QStringLiteral("unsavedSqlOnExit")))
        target.unsavedSqlOnExit = normalizeUnsavedSqlOnExit(obj.value(QStringLiteral("unsavedSqlOnExit")).toString());
    if (obj.contains(QStringLiteral("includeDatabaseInGeneratedSql")))
        target.includeDatabaseInGeneratedSql = obj.value(QStringLiteral("includeDatabaseInGeneratedSql")).toBool(target.includeDatabaseInGeneratedSql);
    if (obj.contains(QStringLiteral("completionAutoTableAlias")))
        target.completionAutoTableAlias = normalizeCompletionAutoTableAlias(obj.value(QStringLiteral("completionAutoTableAlias")).toString());
    if (obj.contains(QStringLiteral("completionTableAliasStyle")))
        target.completionTableAliasStyle = normalizeCompletionTableAliasStyle(obj.value(QStringLiteral("completionTableAliasStyle")).toString());
    if (obj.contains(QStringLiteral("completionTableAliasUseAs")))
        target.completionTableAliasUseAs = obj.value(QStringLiteral("completionTableAliasUseAs")).toBool(target.completionTableAliasUseAs);
    if (obj.value(QStringLiteral("sqlParamSubstitution")).isObject())
        readSqlParamSubstitution(obj.value(QStringLiteral("sqlParamSubstitution")).toObject(), target.sqlParamSubstitution);
    if (obj.contains(QStringLiteral("idleSessionTimeoutMinutes")))
        target.idleSessionTimeoutMinutes = qBound(0, obj.value(QStringLiteral("idleSessionTimeoutMinutes")).toInt(target.idleSessionTimeoutMinutes), 240);
}

quesail::ui::NumberInput *addIdleSessionTimeoutRow(quesail::ui::PreferenceForm *form,
                                                   const ApplicationSettings &settings) {
    auto *input = new quesail::ui::NumberInput;
    input->setObjectName(QStringLiteral("settingsIdleSessionTimeoutMinutes"));
    input->setRange(0, 240);
    input->setSpecialValueText(quesail::trText(QStringLiteral("关闭")));
    input->setSuffix(quesail::trText(QStringLiteral(" 分钟")));
    input->setValue(qBound(0, settings.idleSessionTimeoutMinutes, 240));
    form->addRow(quesail::trText(QStringLiteral("空闲会话自动释放")), input,
                 quesail::trText(QStringLiteral("超时后仅释放空闲的底层数据库连接，保留目录树和标签页，下次操作无感重连。")));
    return input;
}
