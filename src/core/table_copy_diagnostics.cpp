#include "quesail/table_copy_diagnostics.hpp"

#include "quesail/i18n.hpp"

namespace quesail {

namespace {

QString tableObjectKindLabel(TableObjectKind kind) {
    switch (kind) {
    case TableObjectKind::Index:
        return quesail::trText(QStringLiteral("索引"));
    case TableObjectKind::ForeignKey:
        return quesail::trText(QStringLiteral("外键"));
    case TableObjectKind::Check:
        return quesail::trText(QStringLiteral("检查约束"));
    case TableObjectKind::Trigger:
        return quesail::trText(QStringLiteral("触发器"));
    }
    return quesail::trText(QStringLiteral("对象"));
}

} // namespace

QStringList explainCatalogTableCopyBlockers(DatabaseKind driver, const TableDefinition &base) {
    QStringList reasons;
    if (base.columns.isEmpty())
        reasons << quesail::trText(QStringLiteral("未读取到表字段定义"));
    if (driver == DatabaseKind::YashanDb && base.engine != QLatin1String("HEAP")) {
        const QString engine = base.engine.isEmpty() ? quesail::trText(QStringLiteral("未知")) : base.engine;
        reasons << quesail::trText(QStringLiteral("YashanDB 仅支持复制 HEAP 存储引擎的表（当前引擎：%1）"))
                       .arg(engine);
    }
    if (base.node.tableProperties.value(QStringLiteral("partitionedTable")).toBool())
        reasons << quesail::trText(QStringLiteral("此表为分区表"));
    if (base.node.tableProperties.value(QStringLiteral("db2SpecialTable")).toBool())
        reasons << quesail::trText(QStringLiteral("此表包含 Db2 特殊表结构"));
    for (const auto &column : base.columns) {
        if (!column.protectedReason.isEmpty()) {
            reasons << quesail::trText(QStringLiteral("字段 %1：%2"))
                           .arg(column.name, column.protectedReason);
        }
        if ((driver == DatabaseKind::Dameng || driver == DatabaseKind::Db2) && column.autoIncrement) {
            reasons << quesail::trText(QStringLiteral("字段 %1 使用自增（IDENTITY）定义"))
                           .arg(column.name);
        }
    }
    for (const auto &object : base.objects) {
        if (object.kind == TableObjectKind::Trigger) {
            reasons << quesail::trText(QStringLiteral("触发器 %1（复制表不自动迁移触发器）"))
                           .arg(object.name);
        } else if (!object.protectedReason.isEmpty()) {
            reasons << quesail::trText(QStringLiteral("%1 %2：%3"))
                           .arg(tableObjectKindLabel(object.kind), object.name, object.protectedReason);
        }
    }
    return reasons;
}

QString formatCatalogTableCopyBlockerError(DatabaseKind driver, const TableDefinition &base,
                                           bool db2DumpHint) {
    const QStringList reasons = explainCatalogTableCopyBlockers(driver, base);
    if (reasons.isEmpty())
        return {};
    constexpr int kMaxListedReasons = 12;
    QStringList bullets;
    const int shown = qMin(reasons.size(), kMaxListedReasons);
    bullets.reserve(shown + 1);
    for (int i = 0; i < shown; ++i)
        bullets << QStringLiteral("• ") + reasons.at(i);
    if (reasons.size() > kMaxListedReasons) {
        bullets << quesail::trText(QStringLiteral("• 其余 %1 项未展开"))
                       .arg(reasons.size() - kMaxListedReasons);
    }
    const QString headline = db2DumpHint
        ? quesail::trText(QStringLiteral("此 Db2 表包含特殊结构，完整定义请使用 Schema 原生 SQL 转储。"))
        : quesail::trText(QStringLiteral("此表含有需要单独迁移的结构，请先导出原生 DDL。"));
    return quesail::trText(QStringLiteral("%1\n具体原因：\n%2"))
        .arg(headline, bullets.join(QLatin1Char('\n')));
}

} // namespace quesail
