#include "debug_start_dialog.hpp"
#include "components.hpp"
#include "debug_controller.hpp"
#include "debug_timeline_bar.hpp"
#include "editor.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/debug_input_suggester.hpp"
#include "quesail/i18n.hpp"
#include "quesail/jdbc_routine_call.hpp"
#include "quesail/postgres_routine.hpp"
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QStandardItemModel>
#include <QTreeView>
#include <QVBoxLayout>
#include <cmath>

namespace {
QString formatNativeDebugArgSql(const QVariant &val,
                                const QString &paramDetail,
                                quesail::DatabaseKind driver) {
    Q_UNUSED(driver);
    if (!val.isValid() || val.isNull())
        return QStringLiteral("NULL");
    const QString text = val.toString();
    const QString upper = paramDetail.toUpper();
    static const QRegularExpression numericType(
        QStringLiteral("\\b(?:INT|INTEGER|BIGINT|SMALLINT|TINYINT|NUMBER|"
                       "NUMERIC|DECIMAL|FLOAT|DOUBLE|REAL|BINARY_INTEGER|"
                       "PLS_INTEGER|SERIAL)\\b"));
    if (numericType.match(upper).hasMatch()) {
        bool ok = false;
        const double num = text.toDouble(&ok);
        if (ok && std::isfinite(num))
            return text.trimmed();
    }
    static const QRegularExpression boolType(
        QStringLiteral("\\b(?:BOOL|BOOLEAN)\\b"));
    if (boolType.match(upper).hasMatch()) {
        const QString low = text.trimmed().toLower();
        if (low == QLatin1String("true") || low == QLatin1String("t") ||
            low == QLatin1String("1"))
            return QStringLiteral("TRUE");
        if (low == QLatin1String("false") || low == QLatin1String("f") ||
            low == QLatin1String("0"))
            return QStringLiteral("FALSE");
    }
    QString escaped = text;
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}
} // namespace

MySqlDebugLaunchResult showMySqlDebugStartDialog(
    QWidget *parent, DebugController *controller,
    const quesail::ConnectionProfile &activeProfile, const QString &dbName,
    const quesail::SourceDefinition &definition, bool defaultRecordTrace) {
    using quesail::ui::debug_helpers::makeCell;
    MySqlDebugLaunchResult out;

    quesail::ui::Dialog dialog(parent);
    dialog.setObjectName(QStringLiteral("mysqlTestCopyStart"));
    dialog.setWindowTitle(QStringLiteral("启动调试"));
    dialog.resize(620, 440);
    auto *layout = new QVBoxLayout(&dialog);

    auto *headerRow = new QHBoxLayout;
    auto *target = new QLabel(
        quesail::trText(QStringLiteral("当前调试库：%1 / %2"))
            .arg(activeProfile.name, dbName));
    target->setTextFormat(Qt::PlainText);
    auto *switchDb = new quesail::ui::Button(
        QStringLiteral("切换测试库"), QStringLiteral("mysqlStartSwitchDb"),
        quesail::ui::QuickActionIcon::Database);
    headerRow->addWidget(target, 1);
    headerRow->addWidget(switchDb);
    layout->addLayout(headerRow);
    QObject::connect(switchDb, &QToolButton::clicked, &dialog, [&] {
        out.switchDbRequested = true;
        dialog.reject();
    });

    auto *help = new QLabel(
        QStringLiteral("独立事务自动创建并清理临时调试对象，结束或停止后回滚未提交事务。"));
    help->setWordWrap(true);
    layout->addWidget(help);

    const auto suggestions =
        quesail::analyzeRoutineDebugInputs(definition, activeProfile.driver);

    auto *params = new QStandardItemModel(&dialog);
    params->setHorizontalHeaderLabels(QStringList{
        QStringLiteral("参数"), QStringLiteral("类型 / 模式"),
        QStringLiteral("输入值"), QStringLiteral("NULL")});
    for (const auto &parameter : definition.parameters) {
        if (parameter.detail.startsWith(QStringLiteral("RETURN ")))
            continue;
        auto *value = new QStandardItem;
        auto *nullItem = makeCell({});
        nullItem->setCheckable(true);
        nullItem->setCheckState(Qt::Checked);
        const bool output =
            parameter.detail.startsWith(QStringLiteral("OUT "));
        value->setEditable(!output);
        nullItem->setEnabled(!output);
        params->appendRow(
            {makeCell(parameter.name), makeCell(parameter.detail), value, nullItem});
    }

    // Input preset & real-table sampling bar.
    QVector<quesail::DebugInputPreset> presets = suggestions.presets;
    auto *presetRow = new QHBoxLayout;
    auto *presetLabel = new QLabel(QStringLiteral("推荐入参"));
    auto *presetSelect = new quesail::ui::Select;
    presetSelect->setObjectName(QStringLiteral("mysqlInputPresetSelect"));
    presetSelect->addItem(QStringLiteral("手动输入"));
    for (const auto &preset : presets)
        presetSelect->addItem(preset.label, preset.reason);
    auto *sampleBtn = new quesail::ui::Button(
        QStringLiteral("实表采样"), QStringLiteral("mysqlSampleInputsButton"),
        quesail::ui::QuickActionIcon::Refresh);
    sampleBtn->setToolTip(
        QStringLiteral("从关联表采样最多 5 条真实非空值作为调试入参"));
    presetRow->addWidget(presetLabel);
    presetRow->addWidget(presetSelect, 1);
    presetRow->addWidget(sampleBtn);
    if (!presets.isEmpty() || !suggestions.tableRefs.isEmpty())
        layout->addLayout(presetRow);
    sampleBtn->setVisible(!suggestions.tableRefs.isEmpty() && controller != nullptr);

    auto *view = new QTreeView;
    view->setObjectName(QStringLiteral("mysqlTestCopyParameters"));
    view->setModel(params);
    view->setRootIsDecorated(false);
    view->setAlternatingRowColors(true);
    view->header()->setSectionResizeMode(2, QHeaderView::Stretch);
    layout->addWidget(view, 1);

    bool updatingParams = false;
    auto applyPreset = [&](int presetIndex) {
        if (presetIndex < 0 || presetIndex >= int(presets.size()))
            return;
        const auto &preset = presets.at(presetIndex);
        updatingParams = true;
        for (int row = 0; row < params->rowCount(); ++row) {
            const QString pName = params->item(row, 0)->text();
            auto *valItem = params->item(row, 2);
            auto *nullItem = params->item(row, 3);
            if (!valItem->isEditable())
                continue;
            QVariant found;
            bool hasMatch = false;
            for (auto it = preset.values.constBegin();
                 it != preset.values.constEnd(); ++it) {
                if (it.key().compare(pName, Qt::CaseInsensitive) == 0) {
                    found = it.value();
                    hasMatch = true;
                    break;
                }
            }
            if (!hasMatch)
                continue;
            if (!found.isValid() || found.isNull()) {
                valItem->setText({});
                nullItem->setCheckState(Qt::Checked);
            } else {
                valItem->setText(found.toString());
                nullItem->setCheckState(Qt::Unchecked);
            }
        }
        updatingParams = false;
    };

    QObject::connect(presetSelect, qOverload<int>(&QComboBox::currentIndexChanged),
            &dialog, [&](int idx) {
                if (idx > 0)
                    applyPreset(idx - 1);
            });
    QObject::connect(params, &QStandardItemModel::itemChanged, &dialog,
            [params, &updatingParams](QStandardItem *item) {
                if (!updatingParams && item->column() == 2)
                    params->item(item->row(), 3)->setCheckState(Qt::Unchecked);
            });

    if (controller && !suggestions.tableRefs.isEmpty()) {
        QObject::connect(sampleBtn, &QToolButton::clicked, &dialog, [&] {
            sampleBtn->setEnabled(false);
            sampleBtn->setText(QStringLiteral("采样中"));
            controller->sampleInputs(activeProfile, dbName,
                                     suggestions.tableRefs);
        });
        QObject::connect(
            controller, &DebugController::inputSamplesReady, &dialog,
            [&](const DebugSampleResult &res) {
                sampleBtn->setEnabled(true);
                sampleBtn->setText(QStringLiteral("实表采样"));
                if (!res.error.isEmpty() || res.values.isEmpty())
                    return;
                const int firstNew = int(presets.size());
                for (auto it = res.values.constBegin();
                     it != res.values.constEnd(); ++it) {
                    for (const auto &val : it.value()) {
                        quesail::DebugInputPreset p;
                        p.label = quesail::trText(QStringLiteral("实表: %1 = %2"))
                                      .arg(it.key(), val.toString().left(24));
                        p.reason = QStringLiteral("实表 DISTINCT 采样");
                        p.values.insert(it.key(), val);
                        presets.push_back(p);
                        presetSelect->addItem(p.label, p.reason);
                    }
                }
                if (firstNew < int(presets.size()))
                    presetSelect->setCurrentIndex(firstNew + 1);
            });
    }

    const bool singleSessionReplay =
        quesail::mySqlCopyRequiresSingleSessionReplay(activeProfile.driver);
    auto *recordCheck = new QCheckBox(
        singleSessionReplay
            ? QStringLiteral("单会话插桩回放（当前分布式引擎自动启用）")
            : QStringLiteral("录制完整轨迹（时间旅行回放）"),
        &dialog);
    recordCheck->setObjectName(QStringLiteral("mysqlRecordTraceCheck"));
    recordCheck->setChecked(singleSessionReplay || defaultRecordTrace);
    recordCheck->setEnabled(!singleSessionReplay);
    layout->addWidget(recordCheck);

    auto *buttons =
        new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("启动调试"));
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);

    const QPointer<QWidget> guard(parent);
    if (dialog.exec() != QDialog::Accepted || !guard)
        return out;

    out.accepted = true;
    out.recordTrace = singleSessionReplay || recordCheck->isChecked();
    out.invocationSummary =
        quesail::trText(QStringLiteral("调试库 %1 / %2"))
            .arg(activeProfile.name, dbName);
    for (int i = 0; i < params->rowCount(); ++i) {
        const bool isNull = params->item(i, 3)->checkState() == Qt::Checked;
        const auto value = params->item(i, 2)->text();
        out.arguments << (isNull ? QVariant{} : QVariant(value));
        out.invocationSummary += QLatin1Char('\n') +
                                 params->item(i, 0)->text() +
                                 QStringLiteral(" = ") +
                                 (isNull ? QStringLiteral("NULL")
                                         : value.left(4096));
    }
    return out;
}

NativeDebugLaunchResult showNativeDebugStartDialog(
    QWidget *parent, DebugController *controller,
    const quesail::ConnectionProfile &profile,
    const quesail::DebugCapabilities &capabilities,
    const quesail::SourceDefinition &definition) {
    using quesail::ui::debug_helpers::makeCell;
    NativeDebugLaunchResult out;

    quesail::ui::Dialog dialog(parent);
    dialog.setObjectName(QStringLiteral("debugStartDialog"));
    dialog.setWindowTitle(QStringLiteral("启动例程调试"));
    dialog.resize(740, 580);
    auto *layout = new QVBoxLayout(&dialog);
    auto *mode = new quesail::ui::Select;
    mode->addItems(QStringList{QStringLiteral("直接调试：在独立会话调用例程"),
                               QStringLiteral("上下文调试：等待 / 附加其他会话")});
    if (!capabilities.context)
        mode->removeItem(1);
    else
        layout->addWidget(mode);

    const auto suggestions =
        quesail::analyzeRoutineDebugInputs(definition, profile.driver);
    QVector<quesail::DebugInputPreset> presets = suggestions.presets;
    auto *presetHost = new QWidget(&dialog);
    auto *presetRow = new QHBoxLayout(presetHost);
    presetRow->setContentsMargins(0, 0, 0, 0);
    auto *presetLabel = new QLabel(QStringLiteral("推荐入参"), presetHost);
    auto *presetSelect = new quesail::ui::Select;
    presetSelect->setObjectName(QStringLiteral("nativeInputPresetSelect"));
    presetSelect->addItem(QStringLiteral("手动输入"));
    for (const auto &preset : presets)
        presetSelect->addItem(preset.label, preset.reason);
    auto *sampleBtn = new quesail::ui::Button(
        QStringLiteral("实表采样"), QStringLiteral("nativeSampleInputsButton"),
        quesail::ui::QuickActionIcon::Refresh);
    sampleBtn->setToolTip(
        QStringLiteral("从关联表采样最多 5 条真实非空值作为调试入参"));
    presetRow->addWidget(presetLabel);
    presetRow->addWidget(presetSelect, 1);
    presetRow->addWidget(sampleBtn);
    layout->addWidget(presetHost);
    presetHost->setVisible(!presets.isEmpty() || !suggestions.tableRefs.isEmpty());
    sampleBtn->setVisible(!suggestions.tableRefs.isEmpty() && controller != nullptr);

    auto *params = new QStandardItemModel(&dialog);
    params->setHorizontalHeaderLabels(QStringList{
        QStringLiteral("参数"), QStringLiteral("类型 / 模式"),
        QStringLiteral("SQL 值 / 表达式")});
    auto *paramView = new QTreeView;
    paramView->setObjectName(QStringLiteral("debugStartParameters"));
    paramView->setModel(params);
    paramView->header()->setStretchLastSection(true);
    const bool oracle = profile.driver == quesail::DatabaseKind::Oracle;
    const bool dameng = capabilities.backend == quesail::DebugBackend::Dameng;
    const bool yashan = capabilities.backend == quesail::DebugBackend::YashanDb;
    const bool jdbc = dameng || yashan ||
                      profile.driver == quesail::DatabaseKind::Oscar; // longtail-ok: existing JDBC debugger invocation path
    const bool postgres =
        (quesail::usesPostgresCatalogDdl(profile.driver) ||
         profile.driver == quesail::DatabaseKind::YugabyteDb) && // longtail-ok: existing PG overload invocation path
        definition.creationContext.contains(QStringLiteral("pgCallOverloaded"));
    for (int index = 0; index < int(definition.parameters.size()); ++index) {
        const auto &p = definition.parameters[index];
        if (p.name != QLatin1String("RETURN")) {
            const bool input = (jdbc || postgres)
                                   ? quesail::jdbcRoutineInput(p)
                                   : (!oracle || quesail::oracleRoutineInput(p));
            auto *value = new QStandardItem(
                input ? ((oracle || jdbc) &&
                                 p.tableProperties.value(QStringLiteral("defaulted")).toBool()
                             ? QStringLiteral("DEFAULT")
                             : QStringLiteral("NULL"))
                      : QStringLiteral("调用后返回"));
            value->setEditable(input);
            if (input)
                value->setData(index, Qt::UserRole);
            params->appendRow({makeCell(p.name), makeCell(p.detail), value});
        }
    }
    layout->addWidget(paramView);

    auto *invocation = new SqlEditor;
    invocation->setSqlToolsEnabled(false, false);
    invocation->setHighlightDialect(
        quesail::compilerDialectFor(profile.driver)
            .value_or(quesail::sql::compiler::Dialect::PostgreSQL));
    invocation->setObjectName(QStringLiteral("debugInvocation"));
    const auto postgresInvocation = [&] {
        using Mode = quesail::JdbcRoutineArgumentMode;
        QHash<int, quesail::JdbcRoutineArgument> args;
        for (int row = 0; row < params->rowCount(); ++row) {
            const auto *value = params->item(row, 2);
            if (!value->isEditable())
                continue;
            const auto text = value->text();
            const auto marker = text.trimmed().toUpper();
            args.insert(value->data(Qt::UserRole).toInt(),
                        {marker == QLatin1String("NULL")      ? Mode::Null
                         : marker == QLatin1String("DEFAULT") ? Mode::Default
                                                              : Mode::Value,
                         text});
        }
        return quesail::postgresRoutineCallSql(definition, args);
    };
    QString templateSql;
    try {
        if (quesail::usesGaussJdbc(profile.driver)) {
            const auto quote = [&](const QString &name) {
                return quesail::quoteIdentifier(name, profile.driver);
            };
            QStringList args;
            for (const auto &type :
                 definition.node.detail.split(QLatin1Char(','), Qt::SkipEmptyParts))
                args << QStringLiteral("NULL::") + type.trimmed();
            templateSql =
                (definition.node.kind == QLatin1String("procedure")
                     ? QStringLiteral("CALL ")
                     : QStringLiteral("SELECT ")) +
                quote(definition.node.schema) + QLatin1Char('.') +
                quote(definition.node.object) + QLatin1Char('(') +
                args.join(QStringLiteral(", ")) + QStringLiteral(");");
        } else if (oracle || jdbc) {
            QHash<int, QString> inputs;
            for (int row = 0; row < params->rowCount(); ++row) {
                const auto *value = params->item(row, 2);
                if (value->isEditable())
                    inputs.insert(value->data(Qt::UserRole).toInt(), value->text());
            }
            templateSql = jdbc ? quesail::jdbcDebugCallSql(profile.driver, definition, inputs)
                               : quesail::oracleRoutineCallSql(profile, definition, inputs);
        } else if (postgres) {
            templateSql = postgresInvocation();
        } else {
            templateSql = quesail::sourceCallSql(profile, definition);
        }
    } catch (...) {
        templateSql = quesail::usesGaussJdbc(profile.driver)
                          ? QStringLiteral("CALL ") + definition.node.object + QStringLiteral("();")
                          : QString{};
    }
    invocation->setPlainText(templateSql);
    layout->addWidget(new QLabel(QStringLiteral("调用 SQL（可直接编辑）")));
    layout->addWidget(invocation, 1);
    auto *invocationError = new QLabel;
    invocationError->setTextFormat(Qt::PlainText);
    invocationError->setWordWrap(true);
    invocationError->hide();
    layout->addWidget(invocationError);

    auto regenerateInvocation = [&] {
        if (postgres) {
            try {
                invocation->setPlainText(postgresInvocation());
                invocationError->hide();
            } catch (const std::exception &error) {
                invocation->clear();
                invocationError->setText(QString::fromUtf8(error.what()));
                invocationError->show();
            }
            return;
        }
        if (oracle || jdbc) {
            QHash<int, QString> inputs;
            for (int row = 0; row < params->rowCount(); ++row) {
                const auto *value = params->item(row, 2);
                if (value->isEditable())
                    inputs.insert(value->data(Qt::UserRole).toInt(), value->text());
            }
            try {
                invocation->setPlainText(
                    jdbc ? quesail::jdbcDebugCallSql(profile.driver, definition, inputs)
                         : quesail::oracleRoutineCallSql(profile, definition, inputs));
                invocationError->hide();
            } catch (const std::exception &error) {
                invocation->clear();
                invocationError->setText(QString::fromUtf8(error.what()));
                invocationError->show();
            }
            return;
        }
        auto sql = templateSql;
        int search = 0;
        for (int i = 0; i < params->rowCount(); ++i) {
            const auto value = params->item(i, 2)->text().trimmed();
            const int pos = sql.indexOf(QStringLiteral("NULL"), search, Qt::CaseSensitive);
            if (pos < 0)
                break;
            sql.replace(pos, 4, value.isEmpty() ? QStringLiteral("NULL") : value);
            search = pos + int(value.size());
        }
        invocation->setPlainText(sql);
    };

    bool updatingParams = false;
    QObject::connect(params, &QStandardItemModel::itemChanged, &dialog,
                     [&](QStandardItem *item) {
                         if (!updatingParams && item->column() == 2)
                             regenerateInvocation();
                     });

    auto applyPreset = [&](int presetIndex) {
        if (presetIndex < 0 || presetIndex >= int(presets.size()))
            return;
        const auto &preset = presets.at(presetIndex);
        updatingParams = true;
        for (int row = 0; row < params->rowCount(); ++row) {
            const QString pName = params->item(row, 0)->text();
            const QString detail = params->item(row, 1)->text();
            auto *valItem = params->item(row, 2);
            if (!valItem->isEditable())
                continue;
            for (auto it = preset.values.constBegin();
                 it != preset.values.constEnd(); ++it) {
                if (it.key().compare(pName, Qt::CaseInsensitive) == 0) {
                    valItem->setText(
                        formatNativeDebugArgSql(it.value(), detail, profile.driver));
                    break;
                }
            }
        }
        updatingParams = false;
        regenerateInvocation();
    };
    QObject::connect(presetSelect, qOverload<int>(&QComboBox::currentIndexChanged),
                     &dialog, [&](int idx) {
                         if (idx > 0)
                             applyPreset(idx - 1);
                     });

    const QString sampleSchema =
        !definition.node.schema.isEmpty()     ? definition.node.schema
        : !definition.node.database.isEmpty() ? definition.node.database
                                              : profile.database;
    if (controller && !suggestions.tableRefs.isEmpty()) {
        QObject::connect(sampleBtn, &QToolButton::clicked, &dialog, [&] {
            sampleBtn->setEnabled(false);
            sampleBtn->setText(QStringLiteral("采样中"));
            controller->sampleInputs(profile, sampleSchema, suggestions.tableRefs);
        });
        QObject::connect(
            controller, &DebugController::inputSamplesReady, &dialog,
            [&](const DebugSampleResult &res) {
                sampleBtn->setEnabled(true);
                sampleBtn->setText(QStringLiteral("实表采样"));
                if (!res.error.isEmpty() || res.values.isEmpty())
                    return;
                const int firstNew = int(presets.size());
                for (auto it = res.values.constBegin();
                     it != res.values.constEnd(); ++it) {
                    for (const auto &val : it.value()) {
                        quesail::DebugInputPreset p;
                        p.label = quesail::trText(QStringLiteral("实表: %1 = %2"))
                                      .arg(it.key(), val.toString().left(24));
                        p.reason = QStringLiteral("实表 DISTINCT 采样");
                        p.values.insert(it.key(), val);
                        presets.push_back(p);
                        presetSelect->addItem(p.label, p.reason);
                    }
                }
                if (firstNew < int(presets.size()))
                    presetSelect->setCurrentIndex(firstNew + 1);
            });
    }

    auto *attach = new quesail::ui::TextInput;
    attach->setObjectName(QStringLiteral("debugAttachId"));
    attach->setPlaceholderText(
        capabilities.backend == quesail::DebugBackend::Oracle
            ? QStringLiteral("外部会话调试 ID（INITIALIZE 返回值）")
        : capabilities.backend == quesail::DebugBackend::OpenGauss
            ? QStringLiteral("turn_on 返回的节点名")
            : QStringLiteral("目标 backend PID（可空；空表示任意调用会话）"));
    auto *port = new quesail::ui::NumberInput;
    port->setRange(0, 65535);
    port->setPrefix(QStringLiteral("端口 "));
    port->setVisible(false);
    attach->hide();
    layout->addWidget(attach);
    layout->addWidget(port);
    auto *help = new QLabel(
        yashan ? QStringLiteral("崖山 JDBC 独立会话会回滚未提交的事务。")
        : dameng ? QStringLiteral("dmdbg 在独立会话执行调用。例程可以提交事务。")
                 : QStringLiteral("直接调试使用独立目标连接，完成或停止后回滚未提交事务；显式提交与 DDL 无法撤销。"));
    help->setWordWrap(true);
    help->setTextFormat(Qt::PlainText);
    layout->addWidget(help);
    QObject::connect(mode, qOverload<int>(&QComboBox::currentIndexChanged),
                     &dialog, [&](int index) {
                         attach->setVisible(index == 1);
                         port->setVisible(index == 1 &&
                                          capabilities.backend == quesail::DebugBackend::OpenGauss);
                         paramView->setEnabled(index == 0);
                         invocation->setEnabled(index == 0);
                         presetSelect->setEnabled(index == 0);
                         sampleBtn->setEnabled(index == 0);
                     });
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setText(QStringLiteral("启动调试"));
    layout->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    const QPointer<QWidget> guard(parent);
    if (dialog.exec() != QDialog::Accepted || !guard)
        return out;
    out.accepted = true;
    out.invocation = invocation->toPlainText();
    out.inContext = capabilities.context && mode->currentIndex() == 1;
    out.attachId = attach->text().trimmed();
    out.attachNode = attach->text().trimmed();
    out.attachPort = port->value();
    out.targetPid = attach->text().toInt();
    return out;
}
