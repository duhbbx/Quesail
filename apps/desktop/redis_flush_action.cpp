// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "redis_flush_action.hpp"
#include "background_job.hpp"
#include "message_dialog.hpp"
#include "quesail/database.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sql/compiler/worker_stack.hpp"
#include "task_tracker.hpp"

#include <QAction>
#include <QMenu>
#include <QPointer>
#include <QThread>
#include <QTimer>
#include <memory>

namespace quesail::ui {

QString normalizeRedisDbIndex(const QString &raw, const QString &fallback) {
    QString value = raw.trimmed();
    if (value.startsWith(QLatin1String("db"), Qt::CaseInsensitive))
        value = value.mid(2).trimmed();
    if (!value.isEmpty())
        return value;
    QString fb = fallback.trimmed();
    if (fb.startsWith(QLatin1String("db"), Qt::CaseInsensitive))
        fb = fb.mid(2).trimmed();
    return fb.isEmpty() ? QStringLiteral("0") : fb;
}

RedisFlushConfirmation buildRedisFlushConfirmation(const quesail::ConnectionProfile &profile,
                                                   bool flushAll,
                                                   const QString &dbIndex) {
    RedisFlushConfirmation out;
    out.command = flushAll ? QStringLiteral("FLUSHALL") : QStringLiteral("FLUSHDB");
    out.dbIndex = flushAll ? QString{} : normalizeRedisDbIndex(dbIndex, profile.database);
    out.title = flushAll ? quesail::trText(QStringLiteral("确认清空所有 Redis 数据库"))
                         : quesail::trText(QStringLiteral("确认清空 Redis 数据库"));

    const QString nodeQualifier =
        profile.redis.mode == quesail::RedisMode::Cluster
            ? quesail::trText(QStringLiteral("集群命令连接所在节点的"))
            : (profile.redis.mode == quesail::RedisMode::Sentinel
                   ? quesail::trText(QStringLiteral("当前主节点的"))
                   : QString{});

    const QString scope =
        flushAll ? quesail::trText(QStringLiteral("清空%1所有逻辑库（db0–dbN）的全部键。")).arg(nodeQualifier)
                 : quesail::trText(QStringLiteral("清空%1db%2 中的所有键。")).arg(nodeQualifier, out.dbIndex);

    const bool isProd = profile.environment == quesail::ConnectionEnvironment::Production ||
                        profile.ssh.environment == quesail::SshEnvironment::Production;
    const QString envPrefix = isProd ? quesail::trText(QStringLiteral("【生产环境】")) : QString{};
    const QString displayName = profile.name.isEmpty() ? profile.host : profile.name;

    out.message = quesail::trText(QStringLiteral("%1%2（%3:%4）\n%5 将%6\n此操作不可撤销，请谨慎确认。"))
                      .arg(envPrefix, displayName, profile.host)
                      .arg(profile.port)
                      .arg(out.command, scope);
    return out;
}

QAction *addRedisFlushContextAction(
    QMenu &menu,
    QWidget *parent,
    bool flushAll,
    const QString &profileId,
    const quesail::CatalogNode &node,
    bool enabled,
    std::function<std::optional<quesail::ConnectionProfile>()> resolveProfile,
    std::function<void(const QString &dbIndex)> onSucceeded,
    std::function<void(const QString &status)> notifyStatus) {
    Q_UNUSED(profileId);
    const QString label = flushAll ? quesail::trText(QStringLiteral("清空所有数据库"))
                                   : quesail::trText(QStringLiteral("清空数据库"));
    QAction *action = menu.addAction(label);
    action->setObjectName(flushAll ? QStringLiteral("contextFlushRedisAllDatabases")
                                   : QStringLiteral("contextFlushRedisDatabase"));
    action->setEnabled(enabled);

    QObject::connect(action, &QAction::triggered, parent,
                     [parent, flushAll, node,
                      resolveProfile = std::move(resolveProfile),
                      onSucceeded = std::move(onSucceeded),
                      notifyStatus = std::move(notifyStatus)] {
                         QTimer::singleShot(0, parent, [parent, flushAll, node, resolveProfile, onSucceeded, notifyStatus] {
                             if (!parent || !resolveProfile)
                                 return;
                             const auto targetOpt = resolveProfile();
                             if (!targetOpt)
                                 return;
                             if (targetOpt->readOnly) {
                                 MessageDialog::warning(parent,
                                                        quesail::trText(QStringLiteral("无法执行清库")),
                                                        quesail::trText(QStringLiteral("Redis 只读连接不能执行清库。")));
                                 return;
                             }
                             const QString dbIndex = normalizeRedisDbIndex(node.database, targetOpt->database);
                             const auto conf = buildRedisFlushConfirmation(*targetOpt, flushAll, dbIndex);
                             if (MessageDialog::warning(parent, conf.title, conf.message,
                                                        QMessageBox::Yes | QMessageBox::Cancel,
                                                        QMessageBox::Cancel) != QMessageBox::Yes) {
                                 if (notifyStatus)
                                     notifyStatus(quesail::trText(QStringLiteral("已取消清库")));
                                 return;
                             }

                             quesail::ConnectionProfile work = *targetOpt;
                             if (!flushAll)
                                 work.database = dbIndex;
                             const QString displayName = work.name.isEmpty() ? work.host : work.name;
                             const QString taskTitle = flushAll
                                                           ? quesail::trText(QStringLiteral("清空所有 Redis 数据库"))
                                                           : quesail::trText(QStringLiteral("清空 Redis 数据库"));
                             const QString taskScope = flushAll
                                                           ? displayName
                                                           : quesail::trText(QStringLiteral("%1 · db%2")).arg(displayName, dbIndex);

                             struct FlushOutcome {
                                 QString error;
                                 bool cancelled = false;
                             };
                             auto out = std::make_shared<FlushOutcome>();
                             auto cancel = quesail::cancellation();
                             const auto tracked = trackBackgroundTask(parent, quesail::TaskSpec{taskTitle, taskScope, {}, {}}, cancel);
                             QPointer<QWidget> guard(parent);

                             auto *thread = createGuardedThread(
                                 "redis-flush",
                                 [work, flushAll, cancel, out] {
                                     auto db = quesail::connectDatabase(work);
                                     if (!db) {
                                         out->error = quesail::trText(QStringLiteral("无法建立 Redis 连接。"));
                                         return;
                                     }
                                     quesail::RedisOperationRequest req;
                                     req.operation = flushAll ? quesail::RedisOperation::FlushInstance
                                                              : quesail::RedisOperation::FlushDatabase;
                                     const auto res = db->redisOperation(req, {}, cancel);
                                     out->cancelled = res.cancelled;
                                     out->error = res.error;
                                 },
                                 [out](const QString &err) { out->error = err; });

                             QObject::connect(thread, &QThread::finished, parent,
                                              [guard, out, cancel, tracked, flushAll, displayName, dbIndex, onSucceeded, notifyStatus] {
                                                  if (!guard)
                                                      return;
                                                  if (out->cancelled || cancel->load()) {
                                                      const QString msg = quesail::trText(QStringLiteral("已取消清库"));
                                                      tracked->finish({msg, {}, {}, {}, true, {}});
                                                      if (notifyStatus)
                                                          notifyStatus(msg);
                                                      return;
                                                  }
                                                  if (!out->error.isEmpty()) {
                                                      tracked->finish({{}, out->error, {}, {}, false, {}});
                                                      if (notifyStatus)
                                                          notifyStatus(quesail::trText(QStringLiteral("清空 Redis 数据库失败：%1")).arg(out->error));
                                                      MessageDialog::warning(guard,
                                                                             quesail::trText(QStringLiteral("清空 Redis 数据库失败")),
                                                                             out->error);
                                                      return;
                                                  }
                                                  const QString okMsg = flushAll
                                                                            ? quesail::trText(QStringLiteral("已清空连接 %1 的所有 Redis 数据库")).arg(displayName)
                                                                            : quesail::trText(QStringLiteral("已清空 Redis 数据库 db%1")).arg(dbIndex);
                                                  tracked->finish({okMsg, {}, {}, {}, false, {}});
                                                  if (notifyStatus)
                                                      notifyStatus(okMsg);
                                                  if (onSucceeded)
                                                      onSucceeded(dbIndex);
                                              });
                             QObject::connect(thread, &QThread::finished, thread, &QObject::deleteLater);
                             thread->setStackSize(quesail::sql::compiler::workerStackBytes);
                             thread->start();
                         });
                     });
    return action;
}

} // namespace quesail::ui
