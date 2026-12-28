// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/automation_pipeline.hpp"
#include "quesail/i18n.hpp"

#include <QEventLoop>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSet>
#include <QTimer>
#include <QUrl>

namespace quesail {

QString automationStepConditionKey(AutomationStepCondition cond) {
    switch (cond) {
    case AutomationStepCondition::OnSuccess: return QStringLiteral("onSuccess");
    case AutomationStepCondition::OnFailure: return QStringLiteral("onFailure");
    case AutomationStepCondition::Always: return QStringLiteral("always");
    }
    return QStringLiteral("onSuccess");
}

AutomationStepCondition automationStepConditionFromKey(const QString &key) {
    const QString lower = key.trimmed().toLower();
    if (lower == QLatin1String("onfailure") || lower == QLatin1String("on_failure"))
        return AutomationStepCondition::OnFailure;
    if (lower == QLatin1String("always"))
        return AutomationStepCondition::Always;
    return AutomationStepCondition::OnSuccess;
}

QString automationStepConditionLabel(AutomationStepCondition cond) {
    switch (cond) {
    case AutomationStepCondition::OnSuccess: return quesail::trText(QStringLiteral("上游成功时"));
    case AutomationStepCondition::OnFailure: return quesail::trText(QStringLiteral("上游失败时"));
    case AutomationStepCondition::Always: return quesail::trText(QStringLiteral("始终执行"));
    }
    return quesail::trText(QStringLiteral("上游成功时"));
}

QString substitutePipelineVariables(const QString &input, const QMap<QString, QString> &vars) {
    if (input.isEmpty() || vars.isEmpty() || !input.contains(QLatin1String("{{")))
        return input;
    static const QRegularExpression kVarRe(QStringLiteral(R"(\{\{\s*([A-Za-z0-9_.\-]+)\s*\}\})"));
    QString out;
    out.reserve(input.size());
    int lastEnd = 0;
    auto it = kVarRe.globalMatch(input);
    while (it.hasNext()) {
        const auto m = it.next();
        out += input.mid(lastEnd, int(m.capturedStart()) - lastEnd);
        const QString key = m.captured(1);
        if (vars.contains(key))
            out += vars.value(key);
        else
            out += m.captured(0);
        lastEnd = int(m.capturedEnd());
    }
    out += input.mid(lastEnd);
    return out;
}

AutomationValidationResult validateAutomationPipeline(const AutomationPipeline &pipeline,
                                                      const ProfileResolver &resolver) {
    AutomationValidationResult result;
    auto addIssue = [&](bool isError, const QString &stepId, const QString &msg) {
        if (isError)
            result.valid = false;
        result.issues.append({isError, stepId, msg});
    };

    if (pipeline.steps.isEmpty()) {
        addIssue(true, {}, quesail::trText(QStringLiteral("流水线至少需要 1 个步骤")));
        return result;
    }

    QSet<QString> seenIds;
    QHash<QString, int> idToIndex;
    for (int i = 0; i < pipeline.steps.size(); ++i) {
        const auto &step = pipeline.steps.at(i);
        const QString sid = step.id.trimmed();
        if (sid.isEmpty()) {
            addIssue(false, QString::number(i + 1), quesail::trText(QStringLiteral("第 %1 步未设置唯一 ID")).arg(i + 1));
        } else if (seenIds.contains(sid)) {
            addIssue(true, sid, quesail::trText(QStringLiteral("存在重复的步骤 ID：%1")).arg(sid));
        } else {
            seenIds.insert(sid);
            idToIndex.insert(sid, i);
        }
    }

    for (int i = 0; i < pipeline.steps.size(); ++i) {
        const auto &step = pipeline.steps.at(i);
        const QString sid = step.id.trimmed().isEmpty() ? QString::number(i + 1) : step.id.trimmed();

        const QString dep = step.dependsOnStepId.trimmed();
        if (!dep.isEmpty()) {
            if (dep == sid) {
                addIssue(true, sid, quesail::trText(QStringLiteral("步骤不能依赖自身：%1")).arg(sid));
            } else if (!idToIndex.contains(dep)) {
                addIssue(true, sid, quesail::trText(QStringLiteral("依赖的步骤 ID 不存在：%1")).arg(dep));
            } else if (idToIndex.value(dep) >= i) {
                addIssue(true, sid, quesail::trText(QStringLiteral("依赖步骤必须位于当前步骤之前：%1")).arg(dep));
            }
        }

        if (!step.enabled)
            continue;

        if (step.kind == AutomationStepKind::WebhookNotify) {
            const QUrl url(step.webhookUrl.trimmed());
            const QString scheme = url.scheme().toLower();
            if (!url.isValid() || (scheme != QLatin1String("http") && scheme != QLatin1String("https"))) {
                addIssue(true, sid, quesail::trText(QStringLiteral("Webhook URL 必须以 http:// 或 https:// 开头")));
            }
            continue;
        }

        if (step.connectionId.trimmed().isEmpty()) {
            addIssue(true, sid, quesail::trText(QStringLiteral("缺少源连接 ID")));
        } else if (resolver) {
            ConnectionProfile p;
            if (!resolver(step.connectionId, p))
                addIssue(true, sid, quesail::trText(QStringLiteral("无法解析源连接：%1")).arg(step.connectionId));
        }

        if (step.kind == AutomationStepKind::SchemaCompareCheck ||
            step.kind == AutomationStepKind::DataCompareCheck ||
            step.kind == AutomationStepKind::DataTransfer) {
            if (step.targetConnectionId.trimmed().isEmpty()) {
                addIssue(true, sid, quesail::trText(QStringLiteral("缺少目标连接 ID")));
            } else if (resolver) {
                ConnectionProfile p;
                if (!resolver(step.targetConnectionId, p))
                    addIssue(true, sid, quesail::trText(QStringLiteral("无法解析目标连接：%1")).arg(step.targetConnectionId));
            }
        }
        if (step.kind == AutomationStepKind::RunSqlScript && step.sqlOrPath.trimmed().isEmpty()) {
            addIssue(true, sid, quesail::trText(QStringLiteral("SQL 脚本内容或文件路径不能为空")));
        }
        if (step.kind == AutomationStepKind::ExportQueryResult && step.exportPath.trimmed().isEmpty()) {
            addIssue(true, sid, quesail::trText(QStringLiteral("导出步骤未指定输出文件路径")));
        }
    }

    return result;
}

QString buildAutomationCliCommand(const QString &pipelineFilePath,
                                  const AutomationPipeline &pipeline,
                                  bool markdownOutput) {
    const QString file = pipelineFilePath.trimmed().isEmpty()
                             ? QStringLiteral("pipeline.json")
                             : pipelineFilePath.trimmed();
    QStringList parts;
    parts << QStringLiteral("quesail-cli pipeline --file \"%1\"").arg(file);
    for (auto it = pipeline.variables.constBegin(); it != pipeline.variables.constEnd(); ++it) {
        if (!it.key().trimmed().isEmpty())
            parts << QStringLiteral("--var \"%1=%2\"").arg(it.key(), it.value());
    }
    if (markdownOutput)
        parts << QStringLiteral("--format markdown --report-out pipeline-report.md");
    else
        parts << QStringLiteral("--format json --report-out pipeline-report.json");
    return parts.join(QLatin1Char(' '));
}

QString buildAutomationGithubActionsYaml(const QString &pipelineFilePath,
                                         const AutomationPipeline &pipeline) {
    const QString name = pipeline.name.trimmed().isEmpty() ? QStringLiteral("Quesail Pipeline") : pipeline.name.trimmed();
    const QString cron = pipeline.scheduleCron.trimmed();
    const QString cliCmd = buildAutomationCliCommand(pipelineFilePath, pipeline, true);

    QStringList lines;
    lines << QStringLiteral("name: %1").arg(name);
    lines << QStringLiteral("on:");
    lines << QStringLiteral("  workflow_dispatch:");
    if (!cron.isEmpty()) {
        lines << QStringLiteral("  schedule:");
        lines << QStringLiteral("    - cron: \"%1\"").arg(cron);
    }
    lines << QString();
    lines << QStringLiteral("jobs:");
    lines << QStringLiteral("  run-pipeline:");
    lines << QStringLiteral("    runs-on: ubuntu-latest");
    lines << QStringLiteral("    steps:");
    lines << QStringLiteral("      - uses: actions/checkout@v4");
    lines << QStringLiteral("      - name: Validate pipeline");
    lines << QStringLiteral("        run: quesail-cli pipeline --file \"%1\" --validate")
                 .arg(pipelineFilePath.trimmed().isEmpty() ? QStringLiteral("pipeline.json") : pipelineFilePath.trimmed());
    lines << QStringLiteral("      - name: Execute pipeline");
    lines << QStringLiteral("        run: |");
    lines << QStringLiteral("          %1").arg(cliCmd);
    lines << QStringLiteral("          cat pipeline-report.md >> \"$GITHUB_STEP_SUMMARY\"");
    return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

bool postAutomationWebhook(const QString &webhookUrl,
                           const QJsonObject &payload,
                           QString &summaryOut,
                           QString &errorOut) {
    const QUrl url(webhookUrl.trimmed());
    const QString scheme = url.scheme().toLower();
    if (!url.isValid() || (scheme != QLatin1String("http") && scheme != QLatin1String("https"))) {
        errorOut = quesail::trText(QStringLiteral("无效的 Webhook URL：%1")).arg(webhookUrl);
        return false;
    }
    QNetworkAccessManager mgr;
    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    const QByteArray body = QJsonDocument(payload).toJson(QJsonDocument::Compact);

    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    bool timedOut = false;
    QNetworkReply *reply = mgr.post(req, body);
    QObject::connect(&timer, &QTimer::timeout, &loop, [&] {
        timedOut = true;
        reply->abort();
        loop.quit();
    });
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    timer.start(10000);
    loop.exec();

    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QString netErr = reply->error() == QNetworkReply::NoError ? QString{} : reply->errorString();
    reply->deleteLater();

    if (timedOut) {
        errorOut = quesail::trText(QStringLiteral("Webhook 请求超时（10 秒）"));
        return false;
    }
    if (!netErr.isEmpty() || (status > 0 && status >= 400)) {
        errorOut = netErr.isEmpty()
                       ? quesail::trText(QStringLiteral("Webhook 返回 HTTP %1")).arg(status)
                       : quesail::trText(QStringLiteral("Webhook 发送失败：%1")).arg(netErr);
        return false;
    }
    summaryOut = quesail::trText(QStringLiteral("已发送 Webhook 通知（HTTP %1）")).arg(status > 0 ? status : 200);
    return true;
}

} // namespace quesail
