// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cassandra_tracing.hpp"

#include "quesail/i18n.hpp"
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {

int parseTombstoneCount(const QString &activity) {
    static const QRegularExpression re(
        QStringLiteral(R"((\d+)\s+tombstone)"),
        QRegularExpression::CaseInsensitiveOption);
    const auto m = re.match(activity);
    if (!m.hasMatch())
        return 0;
    return m.captured(1).toInt();
}

} // namespace

QueryResult encodeCassandraTracePlanResult(const CqlTraceResult &trace) {
    QueryResult out;
    out.cancelled = trace.result.cancelled;
    out.error = trace.result.error;
    out.elapsedMs = trace.result.elapsedMs;
    if (out.cancelled || !out.error.isEmpty())
        return out;

    QJsonObject doc{
        {QStringLiteral("format"), QStringLiteral("cassandra-trace")},
        {QStringLiteral("traceId"), trace.traceId},
        {QStringLiteral("session"), trace.session},
        {QStringLiteral("events"), trace.events},
    };
    const QString json = QString::fromUtf8(QJsonDocument(doc).toJson(QJsonDocument::Compact));
    out.columns = QStringList{QStringLiteral("cql_trace_plan")};
    out.columnTypes = QStringList{QStringLiteral("text")};
    out.rows.append(QVector<QVariant>{json});
    out.cachedBytes = json.toUtf8().size();
    return out;
}

EstimatedPlan decodeCassandraTracePlan(DatabaseKind kind, const QueryResult &result,
                                       PlanParseLimits limits) {
    EstimatedPlan plan;
    plan.driver = kind;
    plan.format = QStringLiteral("cassandra-trace");
    try {
        if (result.rows.isEmpty() || result.rows.front().isEmpty())
            throw std::runtime_error("CQL 追踪结果为空");
        const QByteArray raw = result.rows.front().front().toString().toUtf8();
        if (raw.size() > limits.maxBytes)
            throw std::runtime_error("CQL 追踪计划超过大小上限");
        plan.raw = raw;

        const QJsonDocument doc = QJsonDocument::fromJson(raw);
        if (!doc.isObject())
            throw std::runtime_error("CQL 追踪计划 JSON 格式无效");
        const QJsonObject obj = doc.object();
        const QString traceId = obj.value(QStringLiteral("traceId")).toString();
        const QJsonObject session = obj.value(QStringLiteral("session")).toObject();
        const QJsonArray events = obj.value(QStringLiteral("events")).toArray();

        const double totalUs = session.value(QStringLiteral("duration")).toDouble(0.0);
        const QString coordinator = session.value(QStringLiteral("coordinator")).toString();
        const QString requestName = session.value(QStringLiteral("request")).toString();

        EstimatedPlanNode root;
        root.operation = requestName.isEmpty() ? QStringLiteral("CQL Coordinator") : requestName;
        root.object = coordinator;
        if (totalUs > 0.0) {
            root.totalCost = totalUs;
            root.estimatedTimeUs = totalUs;
        }
        if (!traceId.isEmpty())
            root.properties.insert(QStringLiteral("trace_id"), traceId);
        if (!coordinator.isEmpty())
            root.properties.insert(QStringLiteral("coordinator"), coordinator);
        const QString startedAt = session.value(QStringLiteral("started_at")).toString();
        if (!startedAt.isEmpty())
            root.properties.insert(QStringLiteral("started_at"), startedAt);
        const QString command = session.value(QStringLiteral("command")).toString();
        if (!command.isEmpty())
            root.properties.insert(QStringLiteral("command"), command);
        plan.nodes.append(std::move(root));
        plan.roots.append(0);

        struct EventItem {
            qint64 elapsed = 0;
            int order = 0;
            QJsonObject obj;
        };
        QVector<EventItem> ordered;
        ordered.reserve(events.size());
        for (int i = 0; i < events.size(); ++i) {
            const QJsonObject ev = events.at(i).toObject();
            ordered.append(EventItem{ev.value(QStringLiteral("source_elapsed")).toVariant().toLongLong(), i, ev});
        }
        std::sort(ordered.begin(), ordered.end(), [](const EventItem &a, const EventItem &b) {
            return a.elapsed != b.elapsed ? a.elapsed < b.elapsed : a.order < b.order;
        });

        QStringList warnings;
        QSet<QString> hosts;
        if (!coordinator.isEmpty())
            hosts.insert(coordinator);
        int maxTombstones = 0;
        qint64 prevElapsed = 0;
        const int maxNodes = std::max(2, limits.maxNodes);
        for (const auto &item : ordered) {
            if (plan.nodes.size() >= maxNodes) {
                warnings << QStringLiteral("追踪事件数超出显示上限，已截断。");
                break;
            }
            const QString activity = item.obj.value(QStringLiteral("activity")).toString();
            const QString source = item.obj.value(QStringLiteral("source")).toString();
            const QString thread = item.obj.value(QStringLiteral("thread")).toString();
            if (!source.isEmpty())
                hosts.insert(source);
            const int tombstones = parseTombstoneCount(activity);
            if (tombstones > maxTombstones)
                maxTombstones = tombstones;
            const qint64 deltaUs = std::max<qint64>(0, item.elapsed - prevElapsed);
            prevElapsed = std::max(prevElapsed, item.elapsed);

            EstimatedPlanNode child;
            child.operation = activity.isEmpty() ? QStringLiteral("Trace Event") : activity;
            child.object = source;
            child.estimatedTimeUs = double(deltaUs);
            child.totalCost = double(item.elapsed);
            child.properties.insert(QStringLiteral("source_elapsed_us"), QString::number(item.elapsed));
            child.properties.insert(QStringLiteral("delta_us"), QString::number(deltaUs));
            if (!thread.isEmpty())
                child.properties.insert(QStringLiteral("thread"), thread);
            if (!source.isEmpty())
                child.properties.insert(QStringLiteral("source"), source);
            const int childIndex = int(plan.nodes.size());
            plan.nodes.append(std::move(child));
            plan.nodes[0].children.append(childIndex);
        }

        if (maxTombstones > 100)
            warnings << quesail::trText(QStringLiteral("检测到高墓碑扫描（约 %1 个 tombstones），可能影响查询延迟。")).arg(maxTombstones);
        if (hosts.size() > 1)
            warnings << quesail::trText(QStringLiteral("本次查询涉及 %1 个节点协作，请注意跨节点/跨机房网络延迟。")).arg(hosts.size());
        if (events.isEmpty())
            warnings << QStringLiteral("未能读取到追踪事件明细（system_traces.events 可能尚未刷新或无权限）。");
        plan.warning = warnings.join(QStringLiteral("\n"));
        plan.complete = true;
    } catch (const std::exception &e) {
        plan.complete = false;
        plan.nodes.clear();
        plan.roots.clear();
        plan.warning = QString::fromUtf8(e.what());
    }
    return plan;
}

} // namespace quesail
