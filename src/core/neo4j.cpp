#include "quesail/neo4j.hpp"
#include "quesail/i18n.hpp"

#include <QRegularExpression>
#include <QSaveFile>
#include <stdexcept>

namespace quesail {
namespace {
[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }
}

QString neo4jIdentifier(const QString& name) {
    if (name.trimmed().isEmpty() || name.size()>1024 || name.contains(QChar(0)) ||
        name.contains('\\') || name.contains('\n') || name.contains('\r'))
        fail("请输入完整的 Neo4j 标识符。");
    return quoteIdentifier(name,DatabaseKind::Neo4j);
}

QString neo4jDatabaseDdl(const QString& name,bool drop,bool cascadeAliases) {
    static const QRegularExpression valid(R"(\A[a-z][a-z0-9.-]{2,62}\z)");
    if (!valid.match(name).hasMatch() || name.startsWith("system"))
        fail("Neo4j 数据库名为 3 至 63 位小写英文字母、数字、点或连字符，并以字母开头。");
    const auto target=neo4jIdentifier(name);
    if (!drop) return "CREATE DATABASE "+target+" WAIT 30 SECONDS";
    return "DROP DATABASE "+target+(cascadeAliases?" CASCADE ALIASES":" RESTRICT")+" DESTROY DATA WAIT 30 SECONDS";
}

QString neo4jSchemaDdl(Neo4jSchemaAction action,bool relationship,const QString& token,
                       const QString& name,const QStringList& properties) {
    const auto quoted=neo4jIdentifier(name);
    if (action==Neo4jSchemaAction::DropIndex) return "DROP INDEX "+quoted;
    if (action==Neo4jSchemaAction::DropConstraint) return "DROP CONSTRAINT "+quoted;
    if (properties.isEmpty() || properties.size()>16 ||
        (properties.size()!=1 && (action==Neo4jSchemaAction::Exists || action==Neo4jSchemaAction::TextIndex)))
        fail("请选择数量合适的属性。");
    QStringList keys;
    for (const auto& property : properties) {
        const auto key="item."+neo4jIdentifier(property);
        if (keys.contains(key)) fail("属性不能重复。");
        keys<<key;
    }
    const auto label=neo4jIdentifier(token);
    const auto match=relationship ? "()-[item:"+label+"]-()" : "(item:"+label+")";
    const auto list="("+keys.join(", ")+")";
    if (action==Neo4jSchemaAction::RangeIndex || action==Neo4jSchemaAction::TextIndex)
        return (action==Neo4jSchemaAction::RangeIndex?"CREATE RANGE INDEX ":"CREATE TEXT INDEX ")+quoted+
            " FOR "+match+" ON "+list;
    return "CREATE CONSTRAINT "+quoted+" FOR "+match+" REQUIRE "+
        (keys.size()==1?keys.front():list)+(action==Neo4jSchemaAction::Unique?" IS UNIQUE":" IS NOT NULL");
}

QString exportNeo4jStructure(const ConnectionProfile& profile,const CatalogNode& node,const QString& output,
                             const TaskContext& context) {
    try {
        if (profile.driver!=DatabaseKind::Neo4j || node.kind!="database" || node.database.isEmpty() ||
            node.database=="system" || context.cancel->load())
            fail("请选择用户图数据库。");
        auto scoped=profile;
        scoped.database=node.database;
        scoped.advanced.initialSql.clear();
        auto db=connectDatabase(scoped);
        const auto read=[&](const QString& statement) {
            const auto rows=db->execute(statement,{20000,16*1024*1024,65536},context.cancel);
            if (!rows.error.isEmpty()) fail(rows.error);
            if (rows.cancelled || context.cancel->load()) fail("导出已停止。");
            if (rows.truncated || rows.cellTruncated) fail("图定义超过完整导出上限。");
            return rows.rows;
        };
        const auto constraints=read("SHOW CONSTRAINTS YIELD name, createStatement RETURN name, createStatement ORDER BY name");
        const auto indexes=read("SHOW INDEXES YIELD name, type, owningConstraint, createStatement "
                                "WHERE owningConstraint IS NULL AND type <> 'LOOKUP' RETURN name, createStatement ORDER BY name");
        QSaveFile file(output);
        if (!file.open(QIODevice::WriteOnly)) fail(file.errorString());
        const auto write=[&](const QByteArray& data) {
            if (context.cancel->load()) fail("导出已停止。");
            if (file.write(data)!=data.size()) fail(file.errorString());
        };
        write("// Neo4j schema. Select the target database before running the statements.\n\n");
        qint64 count=0;
        for (const auto& rows : {constraints,indexes})
            for (const auto& row : rows) {
                auto definition=row.value(1).toString().trimmed();
                if (definition.isEmpty())
                    fail(quesail::trText(QStringLiteral("Neo4j 未返回对象 %1 的可重放定义。")).arg(row.value(0).toString()));
                if (!definition.endsWith(';')) definition+=';';
                write((definition+"\n\n").toUtf8());
                ++count;
                if (context.report) context.report({count,constraints.size()+indexes.size(),TaskUnit::Items,"导出 Neo4j 图结构"});
            }
        if (context.cancel->load()) fail("导出已停止。");
        if (!file.commit()) fail(file.errorString());
        return {};
    } catch (const std::exception& error) {
        return QString::fromUtf8(error.what());
    }
}

bool cypherReturnsOnlyNodesHint(const QString& cypher) {
    const QString text = cypher.simplified();
    if (text.isEmpty())
        return false;
    if (text.contains(QStringLiteral("-[")) || text.contains(QStringLiteral("->")) ||
        text.contains(QStringLiteral("<-"))) {
        return false;
    }
    static const QRegularExpression matchReturnRe(
        QStringLiteral("\\bMATCH\\s*\\([^)]*\\)\\s+RETURN\\b"),
        QRegularExpression::CaseInsensitiveOption);
    return matchReturnRe.match(text).hasMatch();
}

QString buildNeo4jGraphPreviewCypher(const QString& label, int limit) {
    const int capped = qBound(1, limit, 1000);
    const QString trimmed = label.trimmed();
    const QString nodePattern = trimmed.isEmpty()
        ? QStringLiteral("(n)")
        : QStringLiteral("(n:%1)").arg(neo4jIdentifier(trimmed));
    return QStringLiteral("MATCH %1 OPTIONAL MATCH (n)-[r]-(m) RETURN n, r, m LIMIT %2")
        .arg(nodePattern)
        .arg(capped);
}

Neo4jBoltHandshakePlan resolveNeo4jBoltCompatibility(const QString& serverVersion) {
    Neo4jBoltHandshakePlan plan;
    QString v = serverVersion.trimmed();
    if (v.startsWith(QLatin1Char('v'), Qt::CaseInsensitive))
        v.remove(0, 1);

    const QString majorPart = v.split(QLatin1Char('.')).first();
    bool ok = false;
    const int major = majorPart.toInt(&ok);
    if (ok && major > 0 && major < 4) {
        plan.majorProtocol = 3;
        plan.supportsMultiDatabase = false;
        plan.defaultDatabase.clear();
    } else {
        plan.majorProtocol = 4;
        plan.supportsMultiDatabase = true;
        plan.defaultDatabase = QStringLiteral("neo4j");
    }
    return plan;
}
}
