// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "connection_jdbc_fill.hpp"

#include "components.hpp"
#include "connection_options_editor.hpp"
#include "quesail/i18n.hpp"
#include "quesail/jdbc_url_parser.hpp"
#include "quesail/manual_jdbc_profiles.hpp"
#include "quesail/sql_dialect_override.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QSet>
#include <QSpinBox>
#include <QVBoxLayout>

namespace quesail::ui {
namespace {

bool isDefaultHost(const QString &host) {
    const QString trimmed = host.trimmed();
    return trimmed.isEmpty() || trimmed.compare(QLatin1String("localhost"), Qt::CaseInsensitive) == 0;
}

} // namespace

JdbcFormFillOutcome applyParsedJdbcUrlToMissingFields(const QString &rawUrl,
                                                      const JdbcFormFillTargets &targets) {
    JdbcFormFillOutcome outcome;
    const auto parsed = parseJdbcConnectionUrl(rawUrl, targets.kind);
    if (!parsed.valid) {
        outcome.ok = false;
        outcome.message = quesail::trText(parsed.error);
        return outcome;
    }

    outcome.ok = true;
    outcome.detectedDriver = parsed.detectedDriver;
    outcome.sanitizedUrl = parsed.sanitizedUrl;

    QStringList filled;
    QStringList kept;

    // Strip embedded credentials from the URL field whenever URL is in use.
    if (targets.jdbcUrl && parsed.hadEmbeddedSecret && !parsed.sanitizedUrl.isEmpty()) {
        targets.jdbcUrl->setPlainText(parsed.sanitizedUrl);
    } else if (targets.jdbcUrl && targets.inUrlMode && targets.jdbcUrl->toPlainText().trimmed().isEmpty()) {
        targets.jdbcUrl->setPlainText(parsed.sanitizedUrl);
    }

    if (targets.name && targets.name->text().trimmed().isEmpty() && !parsed.suggestedName.isEmpty()) {
        targets.name->setText(parsed.suggestedName);
        filled << quesail::trText(QStringLiteral("连接名称"));
    }

    if (!targets.isManualJdbc && !targets.inUrlMode) {
        if (targets.host && !parsed.host.isEmpty()) {
            if (isDefaultHost(targets.host->text())) {
                targets.host->setText(parsed.host);
                filled << quesail::trText(QStringLiteral("主机"));
            } else if (targets.host->text().trimmed() != parsed.host) {
                kept << quesail::trText(QStringLiteral("主机"));
            }
        }
        if (targets.port && parsed.port > 0) {
            if (targets.defaultPort > 0 && targets.port->value() == targets.defaultPort) {
                targets.port->setValue(parsed.port);
                filled << quesail::trText(QStringLiteral("端口"));
            } else if (targets.port->value() != parsed.port) {
                kept << quesail::trText(QStringLiteral("端口"));
            }
        }
        if (targets.database && !parsed.database.isEmpty()) {
            if (targets.database->text().trimmed().isEmpty()) {
                targets.database->setText(parsed.database);
                filled << quesail::trText(QStringLiteral("数据库"));
            } else if (targets.database->text().trimmed() != parsed.database) {
                kept << quesail::trText(QStringLiteral("数据库"));
            }
        }
    }

    if (targets.user && !parsed.user.isEmpty()) {
        if (targets.user->text().trimmed().isEmpty()) {
            targets.user->setText(parsed.user);
            filled << quesail::trText(QStringLiteral("用户名"));
        } else if (targets.user->text().trimmed() != parsed.user) {
            kept << quesail::trText(QStringLiteral("用户名"));
        }
    }

    if (targets.password && !parsed.password.isEmpty()) {
        if (targets.password->text().isEmpty()) {
            targets.password->setText(parsed.password);
            if (targets.passwordless)
                targets.passwordless->setChecked(false);
            filled << quesail::trText(QStringLiteral("密码"));
        } else {
            kept << quesail::trText(QStringLiteral("密码"));
        }
    }

    if (targets.tls && parsed.tls.has_value() && targets.tls->isEnabled() && targets.tls->isChecked() != *parsed.tls) {
        targets.tls->setChecked(*parsed.tls);
        filled << QStringLiteral("SSL");
    }

    if (targets.sqlDialect && !parsed.sqlDialectOverride.isEmpty() && supportsUserDialectSelection(targets.kind)) {
        const QString curDialect = targets.sqlDialect->currentData().toString().trimmed();
        if (curDialect.isEmpty()) {
            const int idx = targets.sqlDialect->findData(parsed.sqlDialectOverride);
            if (idx >= 0) {
                targets.sqlDialect->setCurrentIndex(idx);
                filled << quesail::trText(QStringLiteral("SQL 方言"));
            }
        } else if (curDialect != parsed.sqlDialectOverride) {
            kept << quesail::trText(QStringLiteral("SQL 方言"));
        }
    }

    if (targets.hiveHttpPath && !parsed.hiveHttpPath.isEmpty()) {
        if (targets.hiveHttpPath->text().trimmed().isEmpty()) {
            targets.hiveHttpPath->setText(parsed.hiveHttpPath);
            filled << QStringLiteral("httpPath");
        } else {
            kept << QStringLiteral("httpPath");
        }
    }

    if (targets.hivePrincipal && !parsed.hivePrincipal.isEmpty()) {
        if (targets.hivePrincipal->text().trimmed().isEmpty()) {
            targets.hivePrincipal->setText(parsed.hivePrincipal);
            filled << QStringLiteral("principal");
        } else {
            kept << QStringLiteral("principal");
        }
    }

    if (targets.connectTimeout && parsed.connectTimeoutSec.has_value() && targets.connectTimeout->value() == 10) {
        targets.connectTimeout->setValue(*parsed.connectTimeoutSec);
        filled << quesail::trText(QStringLiteral("连接超时"));
    }

    if (targets.charset && !parsed.charset.isEmpty()) {
        if (targets.charset->currentText().trimmed().isEmpty()) {
            targets.charset->setCurrentText(parsed.charset);
            filled << quesail::trText(QStringLiteral("字符集"));
        } else if (targets.charset->currentText().trimmed().compare(parsed.charset, Qt::CaseInsensitive) != 0) {
            kept << quesail::trText(QStringLiteral("字符集"));
        }
    }

    if (targets.extraOptions && !targets.inUrlMode && !parsed.extraProperties.isEmpty()) {
        auto existing = ConnectionOptionsEditor::parseJdbcDriverProperties(targets.extraOptions->toPlainText());
        QSet<QString> existingKeys;
        for (const auto &entry : existing)
            existingKeys.insert(entry.first.toLower());
        int addedCount = 0;
        for (const auto &entry : parsed.extraProperties) {
            if (!existingKeys.contains(entry.first.toLower())) {
                existing.append(entry);
                existingKeys.insert(entry.first.toLower());
                ++addedCount;
            }
        }
        if (addedCount > 0) {
            targets.extraOptions->setPlainText(ConnectionOptionsEditor::formatJdbcDriverProperties(existing));
            filled << quesail::trText(QStringLiteral("附加参数（%1 项）")).arg(addedCount);
        }
    }

    QStringList parts;
    if (!filled.isEmpty())
        parts << quesail::trText(QStringLiteral("已补全：%1")).arg(filled.join(QStringLiteral("、")));
    if (parsed.hadEmbeddedSecret)
        parts << quesail::trText(QStringLiteral("已剥离 URL 中的明文凭据"));
    if (!kept.isEmpty())
        parts << quesail::trText(QStringLiteral("已保留：%1")).arg(kept.join(QStringLiteral("、")));
    if (parsed.multiHost && !targets.inUrlMode)
        parts << quesail::trText(QStringLiteral("检测到多节点地址，仅填入首个节点；建议使用 JDBC URL 直连模式"));
    if (parts.isEmpty())
        parts << quesail::trText(QStringLiteral("URL 解析完成，表单中暂无缺失字段需要补全"));

    outcome.message = parts.join(QStringLiteral("；"));
    return outcome;
}

QString promptJdbcUrlDialog(QWidget *parent, DatabaseKind kind) {
    Dialog dialog(parent);
    dialog.setWindowTitle(quesail::trText(QStringLiteral("从 JDBC URL 补全连接参数")));
    dialog.resize(560, 220);

    auto *layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(18, 16, 18, 14);
    layout->setSpacing(10);

    auto *hint = new QLabel(quesail::trText(QStringLiteral(
                                "粘贴完整的 JDBC URL，系统仅补全当前表单中为空的字段，不会覆盖已有配置；若包含明文凭据将自动剥离至凭据栏。")),
                            &dialog);
    hint->setWordWrap(true);
    hint->setProperty("muted", true);
    layout->addWidget(hint);

    auto *edit = new MultiLineInput(&dialog);
    edit->setObjectName(QStringLiteral("jdbcUrlImportInput"));
    edit->setFixedHeight(78);
    if (const auto *manual = manualJdbcProfile(kind)) {
        edit->setPlaceholderText(QString::fromLatin1(manual->exampleUrl));
    } else if (kind == DatabaseKind::Hive || kind == DatabaseKind::SparkSql) {
        edit->setPlaceholderText(QStringLiteral("jdbc:hive2://zk1:2181,zk2:2181/default;serviceDiscoveryMode=zooKeeper;zooKeeperNamespace=hiveserver2"));
    } else if (kind == DatabaseKind::PostgreSQL || kind == DatabaseKind::GaussDb || kind == DatabaseKind::Kingbase) {
        edit->setPlaceholderText(QStringLiteral("jdbc:postgresql://host:5432/database?sslmode=require"));
    } else if (kind == DatabaseKind::Oracle) {
        edit->setPlaceholderText(QStringLiteral("jdbc:oracle:thin:@//host:1521/FREEPDB1"));
    } else if (kind == DatabaseKind::Dameng) {
        edit->setPlaceholderText(QStringLiteral("jdbc:dm://host1:5236,host2:5236/DMSERVER"));
    } else {
        edit->setPlaceholderText(QStringLiteral("jdbc:mysql://host:3306/database?useSSL=true&characterEncoding=utf8"));
    }
    layout->addWidget(edit);

    auto *buttons = new QHBoxLayout;
    buttons->addStretch();
    auto *cancelBtn = new PushButton(quesail::trText(QStringLiteral("取消")), &dialog);
    auto *okBtn = new PushButton(quesail::trText(QStringLiteral("解析补全")), &dialog);
    okBtn->setProperty("primary", true);
    okBtn->setDefault(true);
    buttons->addWidget(cancelBtn);
    buttons->addWidget(okBtn);
    layout->addLayout(buttons);

    QObject::connect(cancelBtn, &QPushButton::clicked, &dialog, &QDialog::reject);
    QObject::connect(okBtn, &QPushButton::clicked, &dialog, &QDialog::accept);

    if (dialog.exec() != QDialog::Accepted)
        return {};
    return edit->toPlainText().trimmed();
}

} // namespace quesail::ui
