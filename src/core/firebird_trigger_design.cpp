// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "firebird_trigger_design.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"
#include "quesail/trigger_metadata.hpp"
#include <QRegularExpression>
#include <stdexcept>

namespace quesail {
namespace {
using K = DatabaseKind;

[[noreturn]] void fail(const QString &msg) {
    throw std::runtime_error(msg.toStdString());
}

QString fbLit(QString value) {
    value.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + value + QLatin1Char('\'');
}

QueryResult runFb(Database &db, const QString &sql, const Cancellation &c, int rows = 2) {
    if (c->load())
        fail(QStringLiteral("操作已停止"));
    auto r = db.executeDefinition(sql, {rows, 4 * 1024 * 1024, 1024 * 1024}, c);
    if (r.cancelled)
        fail(QStringLiteral("操作已停止"));
    if (!r.error.isEmpty())
        fail(r.error);
    if (r.truncated || r.cellTruncated)
        fail(QStringLiteral("触发器定义或目录超过完整读取上限"));
    return r;
}

int firebirdMajorVersion(const QString &serverVersion) {
    static const QRegularExpression re(QStringLiteral("(?:V|^)([0-9]+)\\."));
    const auto match = re.match(serverVersion.trimmed());
    return match.hasMatch() ? match.captured(1).toInt() : 0;
}

QString stripLeadingAs(const QString &raw) {
    static const QRegularExpression re(QStringLiteral("^AS\\b\\s*"),
                                       QRegularExpression::CaseInsensitiveOption);
    QString body = raw.trimmed();
    body.remove(re);
    return body;
}

} // namespace

SourceDefinition readFirebirdTriggerDefinition(Database &db, const ConnectionProfile &p,
                                               const CatalogNode &input, const Cancellation &c,
                                               const QString &rawSource) {
    Q_UNUSED(p);
    SourceDefinition d;
    d.node = input;
    d.node.schema.clear();

    const QString metaSql =
        QStringLiteral("SELECT COALESCE(TRIM(RDB$RELATION_NAME),''),"
                       "RDB$TRIGGER_INACTIVE,RDB$TRIGGER_TYPE,RDB$TRIGGER_SEQUENCE,"
                       "RDB$VALID_BLR,COALESCE(CAST(RDB$DESCRIPTION AS VARCHAR(4000)),'') "
                       "FROM RDB$TRIGGERS WHERE RDB$TRIGGER_NAME=") +
        fbLit(input.object) + QStringLiteral(" AND COALESCE(RDB$SYSTEM_FLAG,0)=0");
    const auto r = runFb(db, metaSql, c, 2);
    if (r.rows.size() != 1)
        fail(QStringLiteral("触发器不存在或身份发生变化"));

    const auto &row = r.rows.at(0);
    const QString relationName = row.value(0).toString().trimmed();
    const bool active = row.value(1).toInt() == 0;
    const int rawType = row.value(2).toInt();
    const int position = row.value(3).toInt();
    const QString validText = row.value(4).toString();
    const QString comment = row.value(5).toString().trimmed();

    d.node.key = relationName;
    d.node.comment = comment;

    FirebirdTriggerTypeInfo typeInfo = decodeFirebirdTriggerType(rawType);
    if (typeInfo.scope == TriggerScopeKind::Table && relationName.isEmpty()) {
        typeInfo.scope = TriggerScopeKind::Unknown;
        typeInfo.readOnly = true;
        typeInfo.readOnlyReason = quesail::trText(
            QStringLiteral("此 Firebird 表触发器缺少关联表信息，已以只读方式保护。"));
    }

    QString sqlSecurityText;
    if (firebirdMajorVersion(db.serverVersion()) >= 4) {
        const auto r2 = runFb(
            db,
            QStringLiteral("SELECT RDB$SQL_SECURITY FROM RDB$TRIGGERS WHERE RDB$TRIGGER_NAME=") +
                fbLit(input.object),
            c, 2);
        if (r2.rows.size() != 1)
            fail(QStringLiteral("未能读取触发器 SQL SECURITY"));
        if (!r2.rows.at(0).value(0).isNull()) {
            sqlSecurityText = r2.rows.at(0).value(0).toBool()
                ? QStringLiteral("DEFINER")
                : QStringLiteral("INVOKER");
        }
    }

    const QString body = stripLeadingAs(rawSource);
    d.creationContext = QJsonObject{
        {QStringLiteral("table"), relationName},
        {QStringLiteral("tableSchema"), QString{}},
        {QStringLiteral("scope"), triggerScopeKey(typeInfo.scope)},
        {QStringLiteral("enabled"), active},
        {QStringLiteral("timing"), typeInfo.timing},
        {QStringLiteral("event"), typeInfo.eventLabel},
        {QStringLiteral("position"), QString::number(position)},
        {QStringLiteral("sqlSecurity"), sqlSecurityText},
        {QStringLiteral("valid"), validText},
        {QStringLiteral("comment"), comment},
        {QStringLiteral("body"), body},
        {QStringLiteral("rawType"), rawType},
    };

    if (typeInfo.readOnly) {
        d.creationContext[QStringLiteral("readOnlyDefinition")] = true;
        d.creationContext[QStringLiteral("readOnlyReason")] = typeInfo.readOnlyReason;
        const QString trigName = quoteIdentifier(input.object, K::Firebird);
        QStringList previewLines;
        previewLines.append(QStringLiteral("-- ") + typeInfo.readOnlyReason);
        previewLines.append(
            QStringLiteral("-- %1 · %2 · POSITION %3%4")
                .arg(typeInfo.eventLabel,
                     active ? QStringLiteral("ACTIVE") : QStringLiteral("INACTIVE"),
                     QString::number(position),
                     sqlSecurityText.isEmpty()
                         ? QString{}
                         : (QStringLiteral(" · SQL SECURITY ") + sqlSecurityText)));
        previewLines.append(QStringLiteral("-- TRIGGER ") + trigName);
        previewLines.append(QStringLiteral("AS"));
        previewLines.append(body);
        d.sql = previewLines.join(QLatin1Char('\n'));
    } else {
        TriggerHeaderSpec spec;
        spec.scope = typeInfo.scope;
        spec.name = input.object;
        spec.tableName = relationName;
        spec.timing = typeInfo.timing;
        spec.events = typeInfo.events;
        spec.position = position;
        spec.active = active;
        spec.sqlSecurity = triggerSqlSecurityFromKey(sqlSecurityText);
        spec.comment = comment;
        spec.body = body;
        d.sql = composeFirebirdTriggerDdl(spec, true);
    }

    d.exists = true;
    return d;
}

bool prepareFirebirdTriggerSave(const SourceDefinition &before, CatalogNode &desired,
                                const QString &text, QStringList &outStatements) {
    TriggerHeaderSpec spec;
    QString parseError;
    if (!parseFirebirdTriggerDdl(text, spec, &parseError))
        fail(parseError);

    if (spec.scope == TriggerScopeKind::Ddl || spec.scope == TriggerScopeKind::Unknown)
        fail(quesail::trText(
            QStringLiteral("Firebird DDL 或未知类型触发器当前仅支持只读查看。")));

    if (spec.name != desired.object)
        fail(QStringLiteral("定义中的触发器名称或 Schema 与当前对象不一致"));

    if (before.exists) {
        const QString beforeScope = before.creationContext.value(QStringLiteral("scope")).toString();
        const bool wasDb = (beforeScope == QStringLiteral("database")) ||
                           (beforeScope.isEmpty() && before.node.key.isEmpty());
        const bool isDb = (spec.scope == TriggerScopeKind::Database);
        if (wasDb != isDb)
            fail(quesail::trText(
                QStringLiteral("已有触发器不能在表触发器与数据库触发器之间切换，请新建触发器")));
        if (!isDb && spec.tableName != before.node.key)
            fail(QStringLiteral("已有触发器不能更换所属表，请新建触发器"));
    }

    if (spec.scope == TriggerScopeKind::Database) {
        desired.key.clear();
    } else {
        desired.key = spec.tableName;
    }

    outStatements = QStringList{composeFirebirdTriggerDdl(spec, before.exists)};

    const bool commentEdited = desired.tableProperties.value(QStringLiteral("triggerCommentEdited")).toBool();
    const QString prevComment = before.creationContext.value(QStringLiteral("comment")).toString();
    if (!before.exists)
        return !desired.comment.trimmed().isEmpty();
    return commentEdited && desired.comment != prevComment;
}

} // namespace quesail
