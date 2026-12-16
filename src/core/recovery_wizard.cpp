#include "quesail/recovery_wizard.hpp"

#include "quesail/catalog.hpp"
#include "quesail/i18n.hpp"

#include <QDate>
#include <QDateTime>
#include <QRegularExpression>
#include <QTime>

namespace quesail {
namespace {

bool isOracleRecoveryFamily(DatabaseKind kind) {
    return usesOracleSql(kind) || kind == DatabaseKind::Dameng ||
           kind == DatabaseKind::Kingbase || kind == DatabaseKind::YashanDb;
}

bool isMysqlRecoveryFamily(DatabaseKind kind) {
    return isMySqlFamily(kind);
}

bool isPostgresRecoveryFamily(DatabaseKind kind) {
    return usesPostgresCompatibleSql(kind) || kind == DatabaseKind::CustomPostgres ||
           kind == DatabaseKind::OpenGauss || kind == DatabaseKind::GaussDb ||
           kind == DatabaseKind::MogDb;
}

bool isValidIdentifier(const QString &raw) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty() || trimmed.size() > 128)
        return false;
    static const QRegularExpression re(
        QRegularExpression::anchoredPattern(QStringLiteral(R"([A-Za-z_][A-Za-z0-9_$#]{0,127})")));
    return re.match(trimmed).hasMatch();
}

bool validateOptionalSchemaAndTable(const RecoveryPlanRequest &req,
                                    bool tableRequired,
                                    QString &schemaOut,
                                    QString &tableOut,
                                    QString *errorOut) {
    schemaOut = req.schema.trimmed();
    tableOut = req.tableName.trimmed();

    if (!schemaOut.isEmpty() && !isValidIdentifier(schemaOut)) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("Schema 名称包含非法字符（仅允许字母、数字、下划线、$、#，且不能含引号、分号或空格）"));
        return false;
    }
    if (tableRequired && tableOut.isEmpty()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("请填写需要恢复的目标表名"));
        return false;
    }
    if (!tableOut.isEmpty() && !isValidIdentifier(tableOut)) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("表名包含非法字符（仅允许字母、数字、下划线、$、#，且不能含引号、分号或空格）"));
        return false;
    }
    return true;
}

bool validateAndFormatTimestamp(const QString &raw, QString &normalizedOut, QString *errorOut) {
    const QString s = raw.trimmed();
    if (s.isEmpty()) {
        normalizedOut.clear();
        return true;
    }

    static const QRegularExpression re(QRegularExpression::anchoredPattern(
        QStringLiteral(R"((\d{4})-(\d{2})-(\d{2})[T ](\d{2}):(\d{2}):(\d{2})(?:\.\d{1,6})?(?:Z|[+-]\d{2}:\d{2})?)")));
    const QRegularExpressionMatch m = re.match(s);
    if (!m.hasMatch()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("时间格式无效，请使用 YYYY-MM-DD HH:MM:SS 或 ISO-8601 格式"));
        return false;
    }

    const int year = m.captured(1).toInt();
    const int month = m.captured(2).toInt();
    const int day = m.captured(3).toInt();
    const int hour = m.captured(4).toInt();
    const int minute = m.captured(5).toInt();
    const int second = m.captured(6).toInt();

    const QDate date(year, month, day);
    const QTime time(hour, minute, second);
    if (!date.isValid() || !time.isValid()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("时间戳包含无效的日历日期或时间值"));
        return false;
    }

    normalizedOut = QStringLiteral("%1-%2-%3 %4:%5:%6")
                        .arg(year, 4, 10, QLatin1Char('0'))
                        .arg(month, 2, 10, QLatin1Char('0'))
                        .arg(day, 2, 10, QLatin1Char('0'))
                        .arg(hour, 2, 10, QLatin1Char('0'))
                        .arg(minute, 2, 10, QLatin1Char('0'))
                        .arg(second, 2, 10, QLatin1Char('0'));
    return true;
}

bool validateScn(const QString &raw, QString &scnOut, QString *errorOut) {
    const QString s = raw.trimmed();
    if (s.isEmpty()) {
        scnOut.clear();
        return true;
    }
    static const QRegularExpression re(QRegularExpression::anchoredPattern(QStringLiteral(R"(\d{1,20})")));
    if (!re.match(s).hasMatch()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("SCN / 事务号格式无效，仅允许正整数数字"));
        return false;
    }
    bool ok = false;
    const quint64 val = s.toULongLong(&ok);
    if (!ok || val == 0) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("SCN / 事务号必须为大于 0 的整数"));
        return false;
    }
    scnOut = QString::number(val);
    return true;
}

bool validateBinlogFiles(const QString &raw, QStringList &filesOut, QString *errorOut) {
    filesOut.clear();
    const QString s = raw.trimmed();
    if (s.isEmpty())
        return true;

    static const QRegularExpression fileRe(
        QRegularExpression::anchoredPattern(QStringLiteral(R"([A-Za-z0-9][A-Za-z0-9._/-]{0,254})")));
    const QStringList parts = s.split(QRegularExpression(QStringLiteral(R"([,\s]+)")), Qt::SkipEmptyParts);
    for (const QString &part : parts) {
        if (part.contains(QStringLiteral("..")) || part.contains(QStringLiteral("//")) ||
            !fileRe.match(part).hasMatch()) {
            if (errorOut)
                *errorOut = quesail::trText(QStringLiteral("Binlog 文件名 \"%1\" 包含非法字符或路径穿越序列").arg(part));
            return false;
        }
        filesOut.append(part);
    }
    return true;
}

QString qualifiedTableName(DatabaseKind driver, const QString &schema, const QString &table) {
    if (table.isEmpty())
        return {};
    if (schema.isEmpty())
        return quoteIdentifier(table, driver);
    return quoteIdentifier(schema, driver) + QLatin1Char('.') + quoteIdentifier(table, driver);
}

QString oracleAsOfClause(const QString &formattedTs, const QString &scn) {
    if (!scn.isEmpty())
        return QStringLiteral("AS OF SCN %1").arg(scn);
    return QStringLiteral("AS OF TIMESTAMP TO_TIMESTAMP('%1', 'YYYY-MM-DD HH24:MI:SS')").arg(formattedTs);
}

QString oracleToTargetClause(const QString &formattedTs, const QString &scn) {
    if (!scn.isEmpty())
        return QStringLiteral("TO SCN %1").arg(scn);
    return QStringLiteral("TO TIMESTAMP TO_TIMESTAMP('%1', 'YYYY-MM-DD HH24:MI:SS')").arg(formattedTs);
}

} // namespace

QVector<RecoveryMode> supportedRecoveryModes(DatabaseKind kind) {
    if (kind == DatabaseKind::Kingbase) {
        return {
            RecoveryMode::PostgresWalPitr,
            RecoveryMode::OracleFlashbackTable,
            RecoveryMode::OracleFlashbackQuery,
            RecoveryMode::OracleRecycleBin,
        };
    }
    if (isOracleRecoveryFamily(kind)) {
        return {
            RecoveryMode::OracleFlashbackTable,
            RecoveryMode::OracleFlashbackQuery,
            RecoveryMode::OracleRecycleBin,
        };
    }
    if (isMysqlRecoveryFamily(kind)) {
        return {RecoveryMode::MysqlBinlogPitr};
    }
    if (isPostgresRecoveryFamily(kind)) {
        return {RecoveryMode::PostgresWalPitr};
    }
    return {};
}

QString recoveryModeLabel(RecoveryMode mode) {
    switch (mode) {
    case RecoveryMode::OracleFlashbackTable:
        return quesail::trText(QStringLiteral("Flashback Table 表级闪回"));
    case RecoveryMode::OracleFlashbackQuery:
        return quesail::trText(QStringLiteral("Flashback Query 历史快照找回"));
    case RecoveryMode::OracleRecycleBin:
        return quesail::trText(QStringLiteral("RecycleBin 回收站还原"));
    case RecoveryMode::MysqlBinlogPitr:
        return quesail::trText(QStringLiteral("MySQL Binlog 时间点恢复 (PITR)"));
    case RecoveryMode::PostgresWalPitr:
        return quesail::trText(QStringLiteral("PostgreSQL WAL 时间点恢复 (PITR)"));
    }
    return {};
}

RecoveryPlan buildRecoveryPlan(const RecoveryPlanRequest &req) {
    RecoveryPlan plan;

    const QVector<RecoveryMode> allowedModes = supportedRecoveryModes(req.driver);
    if (!allowedModes.contains(req.mode)) {
        plan.error = quesail::trText(QStringLiteral("%1 引擎不支持恢复模式「%2」"))
                         .arg(databaseKindName(req.driver), recoveryModeLabel(req.mode));
        return plan;
    }

    QString schema;
    QString table;
    const bool tableRequired = (req.mode == RecoveryMode::OracleFlashbackTable ||
                                req.mode == RecoveryMode::OracleFlashbackQuery ||
                                req.mode == RecoveryMode::OracleRecycleBin);
    if (!validateOptionalSchemaAndTable(req, tableRequired, schema, table, &plan.error))
        return plan;

    QString startTs;
    QString stopTs;
    QString scn;
    if (!validateAndFormatTimestamp(req.timestampIso, startTs, &plan.error))
        return plan;
    if (!validateAndFormatTimestamp(req.stopTimestampIso, stopTs, &plan.error))
        return plan;
    if (!validateScn(req.scn, scn, &plan.error))
        return plan;

    QStringList binlogFiles;
    if (!validateBinlogFiles(req.binlogFiles, binlogFiles, &plan.error))
        return plan;

    const QString qTable = qualifiedTableName(req.driver, schema, table);

    switch (req.mode) {
    case RecoveryMode::OracleFlashbackTable: {
        if (startTs.isEmpty() && scn.isEmpty()) {
            plan.error = quesail::trText(QStringLiteral("Flashback Table 需要填写目标时间戳或 SCN"));
            return plan;
        }
        const QString asOf = oracleAsOfClause(startTs, scn);
        const QString toTarget = oracleToTargetClause(startTs, scn);
        const QString tableUpper = table.toUpper();
        const QString ownerFilter = schema.isEmpty()
            ? QStringLiteral("USER_TABLES WHERE UPPER(table_name) = '%1'").arg(tableUpper)
            : QStringLiteral("ALL_TABLES WHERE UPPER(owner) = '%1' AND UPPER(table_name) = '%2'")
                  .arg(schema.toUpper(), tableUpper);

        plan.supported = true;
        plan.title = quesail::trText(QStringLiteral("%1 · Flashback Table 闪回预案"))
                         .arg(databaseKindName(req.driver));
        plan.preflightSql = QStringLiteral(
                                "-- %1\n"
                                "SELECT SYSTIMESTAMP AS current_ts FROM DUAL;\n"
                                "SELECT table_name, row_movement FROM %2;\n"
                                "-- %3\n"
                                "SELECT name, value FROM v$parameter WHERE name IN ('undo_retention', 'undo_tablespace');")
                                .arg(quesail::trText(QStringLiteral("1. 检查当前系统时间、SCN 与表行移动状态")),
                                     ownerFilter,
                                     quesail::trText(QStringLiteral("2. 检查 UNDO 保留期（秒）")));
        plan.previewSql = QStringLiteral(
                              "-- %1\n"
                              "SELECT COUNT(*) AS target_point_rows FROM %2 %3;\n"
                              "SELECT * FROM %2 %3 FETCH FIRST 50 ROWS ONLY;")
                              .arg(quesail::trText(QStringLiteral("预览目标时间点的数据行数与样本")),
                                   qTable, asOf);
        plan.recoveryScript = QStringLiteral(
                                  "-- %1\n"
                                  "ALTER TABLE %2 ENABLE ROW MOVEMENT;\n"
                                  "FLASHBACK TABLE %2 %3;")
                                  .arg(quesail::trText(QStringLiteral("建议先创建当前态临时备份后再执行表级闪回")),
                                       qTable, toTarget);
        plan.verificationSql = QStringLiteral(
                                   "SELECT COUNT(*) AS restored_rows FROM %1;\n"
                                   "SELECT * FROM %1 FETCH FIRST 20 ROWS ONLY;")
                                   .arg(qTable);
        plan.warnings.append(quesail::trText(QStringLiteral("若表中发生过 DDL 结构变更（如 TRUNCATE 或 ALTER TABLE DROP COLUMN），Flashback Table 可能报 ORA-01466。")));
        if (req.driver == DatabaseKind::Dameng) {
            plan.warnings.append(quesail::trText(QStringLiteral("达梦数据库需确认 INI 参数 ENABLE_FLASHBACK=1 且在 UNDO_RETENTION 保留窗口内。")));
        }
        return plan;
    }

    case RecoveryMode::OracleFlashbackQuery: {
        if (startTs.isEmpty() && scn.isEmpty()) {
            plan.error = quesail::trText(QStringLiteral("Flashback Query 需要填写目标时间戳或 SCN"));
            return plan;
        }
        const QString asOf = oracleAsOfClause(startTs, scn);
        const QString snapName = table.left(96) + QStringLiteral("_fb_snap");
        const QString qSnap = qualifiedTableName(req.driver, schema, snapName);

        plan.supported = true;
        plan.title = quesail::trText(QStringLiteral("%1 · Flashback Query 快照恢复预案"))
                         .arg(databaseKindName(req.driver));
        plan.preflightSql = QStringLiteral(
                                "SELECT SYSTIMESTAMP AS current_ts FROM DUAL;\n"
                                "SELECT name, value FROM v$parameter WHERE name = 'undo_retention';");
        plan.previewSql = QStringLiteral(
                              "-- %1\n"
                              "SELECT * FROM %2 %3\n"
                              "MINUS\n"
                              "SELECT * FROM %2;")
                              .arg(quesail::trText(QStringLiteral("对比历史时间点与当前表的数据差异")),
                                   qTable, asOf);
        plan.recoveryScript = QStringLiteral(
                                  "-- %1\n"
                                  "CREATE TABLE %2 AS\n"
                                  "SELECT * FROM %3 %4;\n\n"
                                  "-- %5\n"
                                  "-- INSERT INTO %3\n"
                                  "-- SELECT * FROM %2\n"
                                  "-- MINUS\n"
                                  "-- SELECT * FROM %3;")
                                  .arg(quesail::trText(QStringLiteral("步骤 1: 将历史时刻数据安全固化到快照表")),
                                       qSnap, qTable, asOf,
                                       quesail::trText(QStringLiteral("步骤 2: 按需将缺失行回填到原表（请按业务主键去重核对）")));
        plan.verificationSql = QStringLiteral(
                                   "SELECT COUNT(*) AS snapshot_rows FROM %1;\n"
                                   "SELECT COUNT(*) AS current_rows FROM %2;")
                                   .arg(qSnap, qTable);
        plan.warnings.append(quesail::trText(QStringLiteral("Flashback Query 不会直接覆盖在线表，适合精准抽样与局部误删/误改行恢复。")));
        return plan;
    }

    case RecoveryMode::OracleRecycleBin: {
        const QString tableUpper = table.toUpper();
        const QString recycleView = schema.isEmpty()
            ? QStringLiteral("user_recyclebin WHERE UPPER(original_name) = '%1'").arg(tableUpper)
            : QStringLiteral("dba_recyclebin WHERE UPPER(owner) = '%1' AND UPPER(original_name) = '%2'")
                  .arg(schema.toUpper(), tableUpper);

        plan.supported = true;
        plan.title = quesail::trText(QStringLiteral("%1 · 回收站恢复预案"))
                         .arg(databaseKindName(req.driver));
        plan.preflightSql = QStringLiteral(
                                "-- %1\n"
                                "SELECT object_name, original_name, operation, type, droptime, can_undrop\n"
                                "FROM %2\n"
                                "ORDER BY droptime DESC;")
                                .arg(quesail::trText(QStringLiteral("查询回收站中匹配的可恢复对象（确认最近一次 DROP 时间与 CAN_UNDROP 状态）")),
                                     recycleView);
        plan.previewSql = QStringLiteral(
                              "-- %1\n"
                              "SELECT object_name, object_type, status\n"
                              "FROM user_objects\n"
                              "WHERE UPPER(object_name) = '%2';")
                              .arg(quesail::trText(QStringLiteral("确认当前同命名对象是否已被重建（若已存在同名表，恢复时需使用 RENAME TO）")),
                                   tableUpper);
        plan.recoveryScript = QStringLiteral(
                                  "-- %1\n"
                                  "FLASHBACK TABLE %2 TO BEFORE DROP;\n"
                                  "-- %3\n"
                                  "-- FLASHBACK TABLE %2 TO BEFORE DROP RENAME TO %4;")
                                  .arg(quesail::trText(QStringLiteral("直接从回收站还原最近一次被 DROP 的表")),
                                       qTable,
                                       quesail::trText(QStringLiteral("若同名表已存在，请改用以下重命名还原语句：")),
                                       qualifiedTableName(req.driver, schema, table.left(96) + QStringLiteral("_restored")));
        plan.verificationSql = QStringLiteral(
                                   "SELECT COUNT(*) AS restored_rows FROM %1;")
                                   .arg(qTable);
        plan.warnings.append(quesail::trText(QStringLiteral("若删除时使用了 DROP TABLE ... PURGE，或表空间已发生清理覆写，回收站将无法找回。")));
        return plan;
    }

    case RecoveryMode::MysqlBinlogPitr: {
        if (startTs.isEmpty() && stopTs.isEmpty()) {
            plan.error = quesail::trText(QStringLiteral("MySQL Binlog 时间点恢复需要至少填写起始时间或截止时间"));
            return plan;
        }
        if (binlogFiles.isEmpty()) {
            binlogFiles.append(QStringLiteral("mysql-bin.000001"));
            plan.warnings.append(quesail::trText(QStringLiteral("未指定 Binlog 文件名，已使用占位文件名 mysql-bin.000001，请根据 SHOW BINARY LOGS 输出替换。")));
        }

        QStringList args;
        args.append(QStringLiteral("--no-defaults"));
        if (!startTs.isEmpty())
            args.append(QStringLiteral("--start-datetime=\"%1\"").arg(startTs));
        if (!stopTs.isEmpty())
            args.append(QStringLiteral("--stop-datetime=\"%1\"").arg(stopTs));
        if (!schema.isEmpty())
            args.append(QStringLiteral("--database=\"%1\"").arg(schema));
        const QString commonArgs = args.join(QLatin1Char(' '));
        const QString fileList = binlogFiles.join(QLatin1Char(' '));

        plan.supported = true;
        plan.title = quesail::trText(QStringLiteral("%1 · Binlog PITR 时间点恢复预案"))
                         .arg(databaseKindName(req.driver));
        plan.preflightSql = QStringLiteral(
                                "-- 检查 Binlog 开关、格式与现有日志文件列表\n"
                                "SHOW VARIABLES WHERE Variable_name IN ('log_bin', 'binlog_format', 'binlog_row_image', 'gtid_mode');\n"
                                "SHOW BINARY LOGS;");
        plan.previewSql = QStringLiteral(
                              "# %1\n"
                              "mysqlbinlog %2 --base64-output=DECODE-ROWS -v %3 | head -n 200")
                              .arg(quesail::trText(QStringLiteral("在安全临时实例或运维跳板机上解码预览指定时间窗口的 SQL/ROW 事件（只读查看，不直接执行）")),
                                   commonArgs, fileList);
        plan.recoveryScript = QStringLiteral(
                                  "# %1\n"
                                  "# %2\n"
                                  "mysqlbinlog %3 %4 > pitr_replay.sql\n"
                                  "# %5\n"
                                  "mysql -h <host> -P <port> -u <user> -p < pitr_replay.sql")
                                  .arg(quesail::trText(QStringLiteral("步骤 1: 先将目标时间窗口前的最近全量物理备份恢复到临时隔离实例")),
                                       quesail::trText(QStringLiteral("步骤 2: 导出指定时间窗口的增量日志脚本并人工核验（剔除误操作语句）")),
                                       commonArgs, fileList,
                                       quesail::trText(QStringLiteral("步骤 3: 核验 pitr_replay.sql 后再导入临时恢复库或目标库（命令行交互输入密码，不在脚本中保存明文口令）")));
        plan.verificationSql = qTable.isEmpty()
            ? QStringLiteral("SHOW MASTER STATUS;")
            : QStringLiteral("SELECT COUNT(*) AS row_count FROM %1;").arg(qTable);
        plan.warnings.append(quesail::trText(QStringLiteral("请先在隔离测试实例重放验证并核对误操作精确位点/时间，再将修复数据回灌生产库。")));
        return plan;
    }

    case RecoveryMode::PostgresWalPitr: {
        if (startTs.isEmpty() && scn.isEmpty()) {
            plan.error = quesail::trText(QStringLiteral("PostgreSQL WAL PITR 需要填写恢复目标时间或目标事务 ID (XID)"));
            return plan;
        }
        const QString targetLine = !startTs.isEmpty()
            ? QStringLiteral("recovery_target_time = '%1'").arg(startTs)
            : QStringLiteral("recovery_target_xid = '%1'").arg(scn);

        plan.supported = true;
        plan.title = quesail::trText(QStringLiteral("%1 · WAL PITR 时间点恢复预案"))
                         .arg(databaseKindName(req.driver));
        plan.preflightSql = QStringLiteral(
                                "-- 检查 WAL 级别、归档模式及当前 WAL 位点\n"
                                "SELECT pg_is_in_recovery() AS in_recovery,\n"
                                "       current_setting('wal_level') AS wal_level,\n"
                                "       current_setting('archive_mode') AS archive_mode,\n"
                                "       pg_current_wal_lsn() AS current_wal_lsn;\n"
                                "SELECT archived_count, last_archived_wal, last_archived_time, failed_count FROM pg_stat_archiver;");
        plan.previewSql = QStringLiteral(
                              "-- %1\n"
                              "-- %2\n"
                              "SELECT * FROM pg_stat_archiver;")
                              .arg(quesail::trText(QStringLiteral("恢复目标配置核对（只读）")),
                                   targetLine);
        plan.recoveryScript = QStringLiteral(
                                  "# %1\n"
                                  "# %2\n"
                                  "touch \"$PGDATA/recovery.signal\"\n\n"
                                  "# %3\n"
                                  "# restore_command = 'cp /var/lib/postgresql/wal_archive/%%f %%p'\n"
                                  "# %4\n"
                                  "# recovery_target_action = 'pause'\n\n"
                                  "# %5\n"
                                  "-- SELECT pg_wal_replay_resume();")
                                  .arg(quesail::trText(QStringLiteral("1. 停止恢复用实例并恢复最近一次基准备份（pg_basebackup）至 $PGDATA")),
                                       quesail::trText(QStringLiteral("2. 创建恢复信号文件（PostgreSQL 12+）")),
                                       quesail::trText(QStringLiteral("3. 在 postgresql.auto.conf 或 postgresql.conf 中追加 PITR 参数：")),
                                       targetLine,
                                       quesail::trText(QStringLiteral("4. 启动实例并确认处于恢复暂停状态后校验数据，确认无误再提升为主库：")));
        plan.verificationSql = qTable.isEmpty()
            ? QStringLiteral("SELECT pg_is_in_recovery() AS in_recovery, pg_last_wal_replay_lsn() AS replay_lsn, now();")
            : QStringLiteral(
                  "SELECT pg_is_in_recovery() AS in_recovery, pg_last_wal_replay_lsn() AS replay_lsn;\n"
                  "SELECT COUNT(*) AS row_count FROM %1;")
                  .arg(qTable);
        plan.warnings.append(quesail::trText(QStringLiteral("WAL PITR 必须基于有效基准备份与完整连续 WAL 归档执行，切勿直接在生产主库数据目录覆盖恢复。")));
        return plan;
    }
    }

    return plan;
}

} // namespace quesail
