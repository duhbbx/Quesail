// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "driver_error_action.hpp"

#include "quesail/database.hpp"
#include "quesail/i18n.hpp"

#include <QRegularExpression>
#include <QVector>
#include <algorithm>
#include <utility>

namespace quesail::ui {
namespace {

bool containsAnyInsensitive(const QString &text, const QStringList &needles) {
    for (const QString &needle : needles) {
        if (!needle.isEmpty() && text.contains(needle, Qt::CaseInsensitive))
            return true;
    }
    return false;
}

bool isJavaRuntimeError(const QString &text) {
    static const QStringList kJavaSignals = {
        QStringLiteral("Java 运行时"),
        QStringLiteral("Java 17"),
        QStringLiteral("无法启动 Java 辅助进程"),
        QStringLiteral("Java 辅助进程已退出"),
        QStringLiteral("Java runtime"),
        QStringLiteral("Java helper process"),
    };
    if (containsAnyInsensitive(text, kJavaSignals))
        return true;
    const QString trMissing = quesail::trText(
        QStringLiteral("请在「工具 → 驱动与运行时」选择并保存可用的 Java 运行时"));
    const QString trJava17 = quesail::trText(
        QStringLiteral("自选 JDBC 运行时需要 Java 17"));
    return containsAnyInsensitive(text, {trMissing, trJava17});
}

bool hasMissingDriverSignal(const QString &text) {
    static const QStringList kSignals = {
        QStringLiteral("驱动与运行时"),
        QStringLiteral("驱动管理"),
        QStringLiteral("未配置 JDBC 驱动"),
        QStringLiteral("独立驱动组件"),
        QStringLiteral("原生驱动"),
        QStringLiteral("官方 JDBC JAR"),
        QStringLiteral("自定义 JAR"),
        QStringLiteral("下载或导入"),
        QStringLiteral("下载安装"),
        QStringLiteral("Drivers & Runtimes"),
        QStringLiteral("Driver Manager"),
        QStringLiteral("JDBC driver"),
        QStringLiteral("driver component"),
        QStringLiteral("custom JAR"),
        QStringLiteral("native driver"),
    };
    if (containsAnyInsensitive(text, kSignals))
        return true;
    static const QRegularExpression kPatterns[] = {
        QRegularExpression(QStringLiteral("未找到.*驱动"), QRegularExpression::CaseInsensitiveOption),
        QRegularExpression(QStringLiteral("未安装.*驱动"), QRegularExpression::CaseInsensitiveOption),
        QRegularExpression(QStringLiteral("driver.*not\\s+found"), QRegularExpression::CaseInsensitiveOption),
        QRegularExpression(QStringLiteral("missing.*driver"), QRegularExpression::CaseInsensitiveOption),
    };
    for (const auto &re : kPatterns) {
        if (re.match(text).hasMatch())
            return true;
    }
    return false;
}

bool matchesName(const QString &text, const QString &name) {
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty())
        return false;
    bool allAscii = true;
    for (const QChar ch : trimmed) {
        if (ch.unicode() >= 128) {
            allAscii = false;
            break;
        }
    }
    if (allAscii && trimmed.size() <= 2) {
        const QRegularExpression re(
            QStringLiteral("(?<![A-Za-z0-9_])") + QRegularExpression::escape(trimmed) +
                QStringLiteral("(?![A-Za-z0-9_])"),
            QRegularExpression::CaseInsensitiveOption);
        return re.match(text).hasMatch();
    }
    return text.contains(trimmed, Qt::CaseInsensitive);
}

DatabaseKind detectDriverKind(const QString &text, DatabaseKind contextDriver) {
    struct TokenMatch {
        const char *token;
        DatabaseKind kind;
    };
    static constexpr TokenMatch kExplicitTokens[] = {
        {"oceanbase-client", DatabaseKind::OceanBaseOracle},
        {"OceanBase", DatabaseKind::OceanBaseOracle},
        {"ojdbc", DatabaseKind::Oracle},
        {"mssql-jdbc", DatabaseKind::SQLServer},
        {"SQL Server", DatabaseKind::SQLServer},
        {"jaybird", DatabaseKind::Firebird},
        {"Firebird", DatabaseKind::Firebird},
        {"Ignite 3", DatabaseKind::Ignite3},
        {"Ignite", DatabaseKind::Ignite3},
        {"IoTDB", DatabaseKind::IoTDb},
        {"Redis", DatabaseKind::Redis},
        {"PostgreSQL", DatabaseKind::PostgreSQL},
        {"HSQLDB", DatabaseKind::HsqlDb},
        {"Derby", DatabaseKind::Derby},
    };
    for (const auto &entry : kExplicitTokens) {
        if (text.contains(QLatin1String(entry.token), Qt::CaseInsensitive))
            return entry.kind;
    }
    static const QRegularExpression kH2Re(
        QStringLiteral("\\bH2\\b"), QRegularExpression::CaseInsensitiveOption);
    if (kH2Re.match(text).hasMatch())
        return DatabaseKind::H2;

    QVector<QPair<QString, DatabaseKind>> candidates;
    for (const auto &entry : quesail::driverRegistry()) {
        if (entry.id == DatabaseKind::Unknown)
            continue;
        candidates.append({entry.name, entry.id});
        candidates.append({quesail::trText(entry.name), entry.id});
        candidates.append({quesail::databaseKindName(entry.id), entry.id});
    }
    std::sort(candidates.begin(), candidates.end(),
              [](const auto &a, const auto &b) { return a.first.size() > b.first.size(); });
    for (const auto &cand : candidates) {
        if (matchesName(text, cand.first))
            return cand.second;
    }
    return contextDriver;
}

} // namespace

std::optional<DriverErrorHint> detectMissingDriverError(const QString &errorText,
                                                        DatabaseKind contextDriver) {
    const QString trimmed = errorText.trimmed();
    if (trimmed.isEmpty())
        return std::nullopt;

    if (isJavaRuntimeError(trimmed)) {
        DriverErrorHint hint;
        hint.driver = DatabaseKind::Unknown;
        hint.javaRuntime = true;
        hint.buttonLabel = quesail::trText(QStringLiteral("前往配置 Java 运行时"));
        hint.subtitle = quesail::trText(
            QStringLiteral("检测到缺少或无法启动 Java 运行时，可点击下方按钮前往下载或配置。"));
        return hint;
    }

    if (!hasMissingDriverSignal(trimmed))
        return std::nullopt;

    DriverErrorHint hint;
    hint.driver = detectDriverKind(trimmed, contextDriver);
    if (hint.driver != DatabaseKind::Unknown) {
        const QString name = quesail::databaseKindName(hint.driver);
        hint.buttonLabel = quesail::trText(QStringLiteral("前往下载 %1 驱动")).arg(name);
        hint.subtitle = quesail::trText(
            QStringLiteral("检测到缺少 %1 驱动，可点击下方按钮前往下载安装或导入本地 JAR。"))
                            .arg(name);
    } else {
        hint.buttonLabel = quesail::trText(QStringLiteral("前往驱动与运行时"));
        hint.subtitle = quesail::trText(
            QStringLiteral("检测到缺少数据库驱动，可点击下方按钮前往下载安装或导入。"));
    }
    return hint;
}

} // namespace quesail::ui
