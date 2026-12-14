#include "query_safety_controller.hpp"
#include "quesail/i18n.hpp"
#include "message_dialog.hpp"
#include "quesail/database_sql.hpp"
#include <QPushButton>
#include <QRegularExpression>
#include <QRunnable>
#include <QTimer>
#include <algorithm>

namespace {
using namespace quesail;

void unavailable(QVector<QuerySafetyFinding> &findings, const QString &reason) {
    for (auto &item : findings)
        if (item.impact.status == ImpactStatus::Pending)
            item.impact = {ImpactStatus::Unavailable, 0, -1, false, reason};
}
} // namespace

QuerySafetyController::QuerySafetyController(QObject *parent) : QObject(parent) {
    analysis_.setMaxThreadCount(2);
    probes_.setMaxThreadCount(2);
}

QuerySafetyController::~QuerySafetyController() {
    analysis_.waitForDone();
    probes_.waitForDone();
}

QuerySafetyPolicy QuerySafetyController::effectivePolicy(const ConnectionProfile &target,
                                                        const QuerySafetyPolicy &policy) {
    auto effective = policy;
    if (target.advanced.restrictDdl) {
        if (!effective.enabled) {
            effective.enabled = true;
            effective.confirm = false;
            effective.warnings = false;
            effective.previewBeforeRun = false;
        }
        effective.ddlGuard = DdlGuardMode::Block;
    }
    return effective;
}

void QuerySafetyController::assess(const ConnectionProfile &target, const QString &schema, const QString &sql,
                                   const QVector<BoundQueryStatement> &bindings, const QuerySafetyPolicy &policy,
                                   bool preview, bool live, const Cancellation &stop, Delivery done,
                                   ImpactQueryTrace trace) {
    const auto effective = effectivePolicy(target, policy);
    if (!effective.enabled || !mightNeedQuerySafety(target.driver, sql)) {
        done({});
        return;
    }
    analysis_.start(QRunnable::create([this, target, schema, sql, bindings, effective, preview, live, stop,
                                       done = std::move(done), trace = std::move(trace)] {
        Findings findings;
        try {
            findings = inspectQuerySafety(target.driver, sql, effective, stop, connectionScriptDialect(target));
        } catch (const std::exception &) {
            if (!stop->load()) {
                QuerySafetyFinding unknown;
                unknown.operation = "SQL";
                unknown.risk = QueryRisk::Unverified;
                unknown.impact.detail = "本地写入风险分析未完成";
                findings << unknown;
            }
        }
        QMetaObject::invokeMethod(
            this,
            [this, target, schema, bindings, effective, preview, live, stop, findings = std::move(findings), done,
             trace]() mutable {
                if (stop->load())
                    return;
                if (preview) {
                    measure(target, schema, bindings, effective, live, std::move(findings), stop, done,
                            std::move(trace));
                } else {
                    unavailable(findings, effective.previewBeforeRun ? "当前事务或会话环境无法在独立连接中复现"
                                                                     : "执行前预查已关闭");
                    done(std::move(findings));
                }
            },
            Qt::QueuedConnection);
    }));
}

void QuerySafetyController::measure(const ConnectionProfile &target, const QString &schema,
                                    const QVector<BoundQueryStatement> &bindings, const QuerySafetyPolicy &policy,
                                    bool live, Findings findings, const Cancellation &stop, Delivery done,
                                    ImpactQueryTrace trace) {
    if (std::none_of(findings.begin(), findings.end(),
                     [](const auto &item) { return item.impact.status == ImpactStatus::Pending; })) {
        done(std::move(findings));
        return;
    }
    struct Request {
        bool delivered = false;
    };
    const auto request = std::make_shared<Request>();
    auto *task = QRunnable::create([this, target, schema, bindings, policy, live, stop, request, findings, done,
                                    trace = std::move(trace)]() mutable {
        ImpactQueryTrace onDispatch;
        if (trace)
            onDispatch = [this, trace](int index, ImpactQueryKind kind, QString command) {
                QMetaObject::invokeMethod(
                    this, [trace, index, kind, command = std::move(command)] { trace(index, kind, command); },
                    Qt::QueuedConnection);
            };
        try {
            measureQueryImpact(target, schema, policy, bindings, findings, stop, onDispatch);
        } catch (const std::exception &) {
            unavailable(findings, "预查失败");
        }
        QMetaObject::invokeMethod(
            this,
            [this, live, stop, request, findings = std::move(findings), done]() mutable {
                if (live)
                    liveProbeActive_ = false;
                if (request->delivered || stop->load())
                    return;
                request->delivered = true;
                done(std::move(findings));
            },
            Qt::QueuedConnection);
    });
    if ((live && liveProbeActive_) || !probes_.tryStart(task)) {
        delete task;
        unavailable(findings, "预查连接繁忙");
        done(std::move(findings));
        return;
    }
    if (live)
        liveProbeActive_ = true;
    QTimer::singleShot(policy.timeoutMs, this, [request, stop, findings = std::move(findings), done]() mutable {
        if (request->delivered || stop->load())
            return;
        request->delivered = true;
        stop->store(true);
        unavailable(findings, "预查超过等待时间");
        done(std::move(findings));
    });
}

bool QuerySafetyController::confirm(QWidget *anchor, const ConnectionProfile &target, const QString &schema,
                                    const QuerySafetyPolicy &policy, const Findings &findings) {
    const auto effective = effectivePolicy(target, policy);
    const auto targetLabel =
        QStringList{target.name, target.database, schema}.filter(QRegularExpression(".+")).join(" / ");
    const bool blockDdl = target.advanced.restrictDdl || effective.ddlGuard == DdlGuardMode::Block;
    QStringList blockedDdl, risks, details, unmeasured;
    for (const auto &item : findings) {
        const auto heading = quesail::trText(QString("第 %1 条（第 %2 行） · %3%4"))
                                 .arg(item.index + 1)
                                 .arg(item.line)
                                 .arg(item.operation, item.target.isEmpty() ? QString{} : " " + item.target);
        const auto risk = queryRiskMessage(item.risk);
        const auto impact = queryImpactMessage(item.impact);
        if (blockDdl && item.risk == QueryRisk::DdlRestricted) {
            blockedDdl << heading;
            if (!risk.isEmpty())
                blockedDdl << "  " + risk;
            continue;
        }
        if (requiresQueryConfirmation(item, effective)) {
            risks << heading;
            if (!risk.isEmpty())
                risks << "  " + risk;
            if (effective.previewBeforeRun &&
                (item.risk != QueryRisk::DdlRestricted || item.impact.status == ImpactStatus::Measured))
                risks << "  " + impact;
        } else if (effective.previewBeforeRun && item.impact.status == ImpactStatus::Unavailable) {
            unmeasured << heading + " · " + impact;
        }
    }
    if (!blockedDdl.isEmpty()) {
        details << blockedDdl << risks << unmeasured;
        const QString reason = target.advanced.restrictDdl
            ? quesail::trText(QString("连接 %1 已启用禁止执行 DDL 限制，已阻止以下语句执行。")).arg(targetLabel)
            : quesail::trText(QString("当前全局安全策略禁止在 %1 上执行 DDL 语句。")).arg(targetLabel);
        quesail::ui::MessageDialog dialog(QMessageBox::Warning, "已阻止执行 DDL 语句", reason,
                                          QMessageBox::NoButton, anchor);
        dialog.setObjectName("blockDdlQuerySafety");
        const auto display = blockedDdl.mid(0, 10);
        auto summary = display.join('\n');
        if (display.size() < blockedDdl.size())
            summary += "\n其余说明见详情。";
        dialog.setInformativeText(summary);
        dialog.setDetailedText(details.join('\n'));
        auto *close = dialog.addButton(QMessageBox::Ok);
        dialog.setDefaultButton(close);
        dialog.exec();
        return false;
    }
    if (risks.isEmpty())
        return true;
    details << risks << unmeasured;
    quesail::ui::MessageDialog dialog(
        QMessageBox::Warning, "确认执行危险语句",
        quesail::trText(QString("将对 %1 执行可能大范围修改数据的语句。")).arg(targetLabel),
        QMessageBox::NoButton, anchor);
    dialog.setObjectName("confirmQuerySafety");
    const auto display = risks.mid(0, 10);
    auto summary = display.join('\n');
    if (display.size() < risks.size())
        summary += "\n其余说明见详情。";
    if (effective.previewBeforeRun)
        summary += "\n预查反映检查时的可见数据，实际影响可能变化。";
    dialog.setInformativeText(summary);
    dialog.setDetailedText(details.join('\n'));
    auto *proceed = dialog.addButton("仍然执行", QMessageBox::AcceptRole);
    proceed->setObjectName("executeRiskySql");
    auto *cancel = dialog.addButton(QMessageBox::Cancel);
    dialog.setDefaultButton(cancel);
    dialog.exec();
    return dialog.clickedButton() == proceed;
}
