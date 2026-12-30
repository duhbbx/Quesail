// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "connection_cluster_options_helper.hpp"

#include "components.hpp"
#include "quesail/i18n.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QLineEdit>
#include <QSignalBlocker>
#include <QSpinBox>

namespace quesail::ui {
namespace {

bool isPgHaUiKind(DatabaseKind kind) {
    switch (kind) {
    case DatabaseKind::PostgreSQL:
    case DatabaseKind::CustomPostgres:
    case DatabaseKind::TimescaleDb:
    case DatabaseKind::PolarDbPostgres:
    case DatabaseKind::Kingbase:
    case DatabaseKind::Vastbase:
    case DatabaseKind::HighGo:
    case DatabaseKind::IvorySql:
    case DatabaseKind::GBase8c:
    case DatabaseKind::OpenTenBase:
    case DatabaseKind::Cloudberry:
    case DatabaseKind::CockroachDb:
    case DatabaseKind::YugabyteDb:
        return true;
    default:
        return false;
    }
}

bool isMySqlHaUiKind(DatabaseKind kind) {
    switch (kind) {
    case DatabaseKind::MySQL:
    case DatabaseKind::CustomMySql:
    case DatabaseKind::MariaDB:
    case DatabaseKind::PolarDbMySql:
    case DatabaseKind::PolarDbX:
    case DatabaseKind::PolarDbXStandard:
    case DatabaseKind::GreatSql:
    case DatabaseKind::GoldenDb:
    case DatabaseKind::TdSql:
    case DatabaseKind::OceanBase:
    case DatabaseKind::TiDB:
    case DatabaseKind::Doris:
    case DatabaseKind::StarRocks:
    case DatabaseKind::SelectDb:
        return true;
    default:
        return false;
    }
}

void setRowVisibleSafe(QFormLayout *form, QWidget *field, bool visible) {
    if (!form || !field)
        return;
#if QT_VERSION >= QT_VERSION_CHECK(6, 4, 0)
    form->setRowVisible(field, visible);
#else
    field->setVisible(visible);
    if (QWidget *lbl = form->labelForField(field))
        lbl->setVisible(visible);
#endif
}

QString findPropValue(const QVector<QPair<QString, QString>> &props, const QString &key) {
    for (const auto &kv : props) {
        if (kv.first.trimmed().compare(key, Qt::CaseInsensitive) == 0)
            return kv.second.trimmed();
    }
    return {};
}

bool isBoolPropTrue(const QString &val, bool fallback) {
    const QString v = val.trimmed().toLower();
    if (v.isEmpty())
        return fallback;
    return v == QLatin1String("1") || v == QLatin1String("true") ||
           v == QLatin1String("yes") || v == QLatin1String("on");
}

Select *makeDataSelect(QFormLayout *form,
                       const QString &objName,
                       const QString &label,
                       const QVector<QPair<QString, QString>> &items,
                       const QString &tip,
                       const std::function<void()> &onChanged) {
    auto *sel = new Select;
    sel->setObjectName(objName);
    for (const auto &item : items)
        sel->addItem(item.first, item.second);
    sel->setToolTip(tip);
    form->addRow(label, sel);
    QObject::connect(sel, QOverload<int>::of(&QComboBox::currentIndexChanged), sel, [onChanged] {
        if (onChanged)
            onChanged();
    });
    return sel;
}

CheckBox *makeCheck(QFormLayout *form,
                    const QString &objName,
                    const QString &label,
                    const QString &tip,
                    const std::function<void()> &onChanged) {
    auto *chk = new CheckBox(label);
    chk->setObjectName(objName);
    chk->setToolTip(tip);
    form->addRow(chk);
    QObject::connect(chk, &QCheckBox::toggled, chk, [onChanged] {
        if (onChanged)
            onChanged();
    });
    return chk;
}

} // namespace

ConnectionClusterOptionsHelper::ConnectionClusterOptionsHelper(
    QFormLayout *advancedForm,
    std::function<void()> onChanged) {
    // PostgreSQL family
    pgTargetSessionAttrs_ = makeDataSelect(
        advancedForm,
        QStringLiteral("connection_pgTargetSessionAttrs"),
        trText(QStringLiteral("集群目标节点 (HA)")),
        {
            {trText(QStringLiteral("默认（驱动自动）")), QString{}},
            {trText(QStringLiteral("仅可写主节点 (read-write)")), QStringLiteral("read-write")},
            {trText(QStringLiteral("仅主节点 (primary)")), QStringLiteral("primary")},
            {trText(QStringLiteral("优先备节点 (prefer-standby)")), QStringLiteral("prefer-standby")},
            {trText(QStringLiteral("仅备节点 (standby)")), QStringLiteral("standby")},
            {trText(QStringLiteral("任意节点 (any)")), QStringLiteral("any")},
        },
        trText(QStringLiteral("映射 libpq target_session_attrs 参数，控制多节点主备路由。")),
        onChanged);

    pgLoadBalanceHosts_ = makeDataSelect(
        advancedForm,
        QStringLiteral("connection_pgLoadBalanceHosts"),
        trText(QStringLiteral("主机负载均衡")),
        {
            {trText(QStringLiteral("默认（按顺序）")), QString{}},
            {trText(QStringLiteral("关闭 (disable)")), QStringLiteral("disable")},
            {trText(QStringLiteral("随机均衡 (random)")), QStringLiteral("random")},
        },
        trText(QStringLiteral("映射 libpq load_balance_hosts 参数。")),
        onChanged);

    // Dameng DM8
    dmLoginMode_ = makeDataSelect(
        advancedForm,
        QStringLiteral("connection_dmLoginMode"),
        trText(QStringLiteral("达梦登录模式 (loginMode)")),
        {
            {trText(QStringLiteral("默认")), QString{}},
            {trText(QStringLiteral("仅连主库 (1)")), QStringLiteral("1")},
            {trText(QStringLiteral("仅连备库 (2)")), QStringLiteral("2")},
            {trText(QStringLiteral("优先备库 (3)")), QStringLiteral("3")},
            {trText(QStringLiteral("优先主库 (4)")), QStringLiteral("4")},
        },
        trText(QStringLiteral("映射达梦 JDBC loginMode 参数，适配数据守护与 DSC 集群。")),
        onChanged);

    dmRwSeparate_ = makeCheck(
        advancedForm,
        QStringLiteral("connection_dmRwSeparate"),
        trText(QStringLiteral("启用达梦读写分离 (rwSeparate)")),
        trText(QStringLiteral("映射达梦 JDBC rwSeparate=1 参数。")),
        onChanged);

    dmRwPercent_ = new NumberInput;
    dmRwPercent_->setObjectName(QStringLiteral("connection_dmRwPercent"));
    dmRwPercent_->setRange(0, 100);
    dmRwPercent_->setSpecialValueText(trText(QStringLiteral("默认")));
    dmRwPercent_->setMaximumWidth(120);
    dmRwPercent_->setToolTip(trText(QStringLiteral("映射达梦 JDBC rwPercent 参数（主库分配读请求比例）。")));
    advancedForm->addRow(trText(QStringLiteral("主库读比例 (%)")), dmRwPercent_);
    QObject::connect(dmRwPercent_, QOverload<int>::of(&QSpinBox::valueChanged), dmRwPercent_, [onChanged] {
        if (onChanged) onChanged();
    });

    dmSwitchTimes_ = new NumberInput;
    dmSwitchTimes_->setObjectName(QStringLiteral("connection_dmSwitchTimes"));
    dmSwitchTimes_->setRange(0, 100);
    dmSwitchTimes_->setSpecialValueText(trText(QStringLiteral("默认")));
    dmSwitchTimes_->setMaximumWidth(120);
    advancedForm->addRow(trText(QStringLiteral("故障切换重试次数")), dmSwitchTimes_);
    QObject::connect(dmSwitchTimes_, QOverload<int>::of(&QSpinBox::valueChanged), dmSwitchTimes_, [onChanged] {
        if (onChanged) onChanged();
    });

    dmSwitchInterval_ = new NumberInput;
    dmSwitchInterval_->setObjectName(QStringLiteral("connection_dmSwitchInterval"));
    dmSwitchInterval_->setRange(0, 60000);
    dmSwitchInterval_->setSingleStep(500);
    dmSwitchInterval_->setSpecialValueText(trText(QStringLiteral("默认")));
    dmSwitchInterval_->setMaximumWidth(120);
    advancedForm->addRow(trText(QStringLiteral("故障切换间隔（毫秒）")), dmSwitchInterval_);
    QObject::connect(dmSwitchInterval_, QOverload<int>::of(&QSpinBox::valueChanged), dmSwitchInterval_, [onChanged] {
        if (onChanged) onChanged();
    });

    // MySQL / MariaDB / Distributed SQL
    mysqlClusterRouting_ = makeDataSelect(
        advancedForm,
        QStringLiteral("connection_mysqlClusterRouting"),
        trText(QStringLiteral("集群种子路由策略")),
        {
            {trText(QStringLiteral("自动故障切换")), QString{}},
            {trText(QStringLiteral("仅连可写主库")), QStringLiteral("primary")},
            {trText(QStringLiteral("优先只读从库")), QStringLiteral("preferReplica")},
            {trText(QStringLiteral("仅连只读从库")), QStringLiteral("replica")},
        },
        trText(QStringLiteral("当主机栏填写多个逗号分隔节点时，按此策略探测可写主库或只读从库。")),
        onChanged);

    // Oracle RAC / DG
    oracleLoadBalance_ = makeCheck(
        advancedForm,
        QStringLiteral("connection_oracleLoadBalance"),
        trText(QStringLiteral("启用 Oracle RAC 负载均衡 (LOAD_BALANCE)")),
        trText(QStringLiteral("多节点 ADDRESS_LIST 中写入 LOAD_BALANCE=ON。")),
        onChanged);

    oracleFailover_ = makeCheck(
        advancedForm,
        QStringLiteral("connection_oracleFailover"),
        trText(QStringLiteral("启用 Oracle 故障切换 (FAILOVER)")),
        trText(QStringLiteral("多节点 ADDRESS_LIST 中写入 FAILOVER=ON。")),
        onChanged);

    // SQL Server Always On AG
    sqlServerMultiSubnet_ = makeCheck(
        advancedForm,
        QStringLiteral("connection_sqlServerMultiSubnetFailover"),
        trText(QStringLiteral("启用多子网故障转移 (MultiSubnetFailover)")),
        trText(QStringLiteral("Always On 可用性组跨子网侦听器推荐开启。")),
        onChanged);

    sqlServerAppIntent_ = makeDataSelect(
        advancedForm,
        QStringLiteral("connection_sqlServerApplicationIntent"),
        trText(QStringLiteral("应用意图 (ApplicationIntent)")),
        {
            {trText(QStringLiteral("默认")), QString{}},
            {trText(QStringLiteral("读写 (ReadWrite)")), QStringLiteral("ReadWrite")},
            {trText(QStringLiteral("只读路由 (ReadOnly)")), QStringLiteral("ReadOnly")},
        },
        trText(QStringLiteral("Always On 可用性组只读副本路由参数。")),
        onChanged);

    // MongoDB / DocumentDB
    mongoReplicaSet_ = new TextInput;
    mongoReplicaSet_->setObjectName(QStringLiteral("connection_mongoReplicaSet"));
    mongoReplicaSet_->setPlaceholderText(QStringLiteral("rs0"));
    mongoReplicaSet_->setToolTip(trText(QStringLiteral("MongoDB 副本集名称，对应 replicaSet URI 参数。")));
    advancedForm->addRow(trText(QStringLiteral("副本集名称 (replicaSet)")), mongoReplicaSet_);
    QObject::connect(mongoReplicaSet_, &QLineEdit::textChanged, mongoReplicaSet_, [onChanged] {
        if (onChanged) onChanged();
    });

    mongoReadPreference_ = makeDataSelect(
        advancedForm,
        QStringLiteral("connection_mongoReadPreference"),
        trText(QStringLiteral("读偏好 (readPreference)")),
        {
            {trText(QStringLiteral("默认")), QString{}},
            {trText(QStringLiteral("primary")), QStringLiteral("primary")},
            {trText(QStringLiteral("primaryPreferred")), QStringLiteral("primaryPreferred")},
            {trText(QStringLiteral("secondary")), QStringLiteral("secondary")},
            {trText(QStringLiteral("secondaryPreferred")), QStringLiteral("secondaryPreferred")},
            {trText(QStringLiteral("nearest")), QStringLiteral("nearest")},
        },
        trText(QStringLiteral("映射 MongoDB readPreference URI 参数。")),
        onChanged);
}

void ConnectionClusterOptionsHelper::upsertOrRemove(QVector<QPair<QString, QString>> &props,
                                                    const QString &key,
                                                    const QString &value) {
    bool found = false;
    for (int i = int(props.size()) - 1; i >= 0; --i) {
        if (props[i].first.trimmed().compare(key, Qt::CaseInsensitive) == 0) {
            if (value.isEmpty()) {
                props.removeAt(i);
            } else if (!found) {
                props[i].second = value;
                found = true;
            } else {
                props.removeAt(i);
            }
        }
    }
    if (!found && !value.isEmpty())
        props.append({key, value});
}

void ConnectionClusterOptionsHelper::loadFromExtraOptions(const QVector<QPair<QString, QString>> &props) {
    const QSignalBlocker b1(pgTargetSessionAttrs_);
    const QSignalBlocker b2(pgLoadBalanceHosts_);
    const QSignalBlocker b3(dmLoginMode_);
    const QSignalBlocker b4(dmRwSeparate_);
    const QSignalBlocker b5(dmRwPercent_);
    const QSignalBlocker b6(dmSwitchTimes_);
    const QSignalBlocker b7(dmSwitchInterval_);
    const QSignalBlocker b8(mysqlClusterRouting_);
    const QSignalBlocker b9(oracleLoadBalance_);
    const QSignalBlocker b10(oracleFailover_);
    const QSignalBlocker b11(sqlServerMultiSubnet_);
    const QSignalBlocker b12(sqlServerAppIntent_);
    const QSignalBlocker b13(mongoReplicaSet_);
    const QSignalBlocker b14(mongoReadPreference_);

    pgTargetSessionAttrs_->setCurrentIndex(qMax(0, pgTargetSessionAttrs_->findData(findPropValue(props, QStringLiteral("target_session_attrs")))));
    pgLoadBalanceHosts_->setCurrentIndex(qMax(0, pgLoadBalanceHosts_->findData(findPropValue(props, QStringLiteral("load_balance_hosts")))));

    dmLoginMode_->setCurrentIndex(qMax(0, dmLoginMode_->findData(findPropValue(props, QStringLiteral("loginMode")))));
    dmRwSeparate_->setChecked(isBoolPropTrue(findPropValue(props, QStringLiteral("rwSeparate")), false));
    dmRwPercent_->setValue(qBound(0, findPropValue(props, QStringLiteral("rwPercent")).toInt(), 100));
    dmSwitchTimes_->setValue(qBound(0, findPropValue(props, QStringLiteral("switchTimes")).toInt(), 100));
    dmSwitchInterval_->setValue(qBound(0, findPropValue(props, QStringLiteral("switchInterval")).toInt(), 60000));

    mysqlClusterRouting_->setCurrentIndex(qMax(0, mysqlClusterRouting_->findData(findPropValue(props, QStringLiteral("clusterRouting")))));

    oracleLoadBalance_->setChecked(isBoolPropTrue(findPropValue(props, QStringLiteral("loadBalance")), false));
    oracleFailover_->setChecked(isBoolPropTrue(findPropValue(props, QStringLiteral("failover")), false));

    sqlServerMultiSubnet_->setChecked(isBoolPropTrue(findPropValue(props, QStringLiteral("MultiSubnetFailover")), false));
    sqlServerAppIntent_->setCurrentIndex(qMax(0, sqlServerAppIntent_->findData(findPropValue(props, QStringLiteral("ApplicationIntent")))));

    mongoReplicaSet_->setText(findPropValue(props, QStringLiteral("replicaSet")));
    mongoReadPreference_->setCurrentIndex(qMax(0, mongoReadPreference_->findData(findPropValue(props, QStringLiteral("readPreference")))));
}

void ConnectionClusterOptionsHelper::applyToExtraOptions(DatabaseKind kind,
                                                         QVector<QPair<QString, QString>> &props) const {
    if (isPgHaUiKind(kind)) {
        upsertOrRemove(props, QStringLiteral("target_session_attrs"), pgTargetSessionAttrs_->currentData().toString().trimmed());
        upsertOrRemove(props, QStringLiteral("load_balance_hosts"), pgLoadBalanceHosts_->currentData().toString().trimmed());
    } else if (kind == DatabaseKind::Dameng) {
        upsertOrRemove(props, QStringLiteral("loginMode"), dmLoginMode_->currentData().toString().trimmed());
        upsertOrRemove(props, QStringLiteral("rwSeparate"), dmRwSeparate_->isChecked() ? QStringLiteral("1") : QString{});
        upsertOrRemove(props, QStringLiteral("rwPercent"), dmRwPercent_->value() > 0 ? QString::number(dmRwPercent_->value()) : QString{});
        upsertOrRemove(props, QStringLiteral("switchTimes"), dmSwitchTimes_->value() > 0 ? QString::number(dmSwitchTimes_->value()) : QString{});
        upsertOrRemove(props, QStringLiteral("switchInterval"), dmSwitchInterval_->value() > 0 ? QString::number(dmSwitchInterval_->value()) : QString{});
    } else if (isMySqlHaUiKind(kind)) {
        upsertOrRemove(props, QStringLiteral("clusterRouting"), mysqlClusterRouting_->currentData().toString().trimmed());
    } else if (kind == DatabaseKind::Oracle) {
        upsertOrRemove(props, QStringLiteral("loadBalance"), oracleLoadBalance_->isChecked() ? QStringLiteral("ON") : QString{});
        upsertOrRemove(props, QStringLiteral("failover"), oracleFailover_->isChecked() ? QStringLiteral("ON") : QString{});
    } else if (kind == DatabaseKind::SQLServer) {
        upsertOrRemove(props, QStringLiteral("MultiSubnetFailover"), sqlServerMultiSubnet_->isChecked() ? QStringLiteral("Yes") : QString{});
        upsertOrRemove(props, QStringLiteral("ApplicationIntent"), sqlServerAppIntent_->currentData().toString().trimmed());
    } else if (isMongoFamily(kind)) {
        upsertOrRemove(props, QStringLiteral("replicaSet"), mongoReplicaSet_->text().trimmed());
        upsertOrRemove(props, QStringLiteral("readPreference"), mongoReadPreference_->currentData().toString().trimmed());
    }
}

void ConnectionClusterOptionsHelper::updateVisibility(QFormLayout *advancedForm, DatabaseKind kind) {
    const bool pg = isPgHaUiKind(kind);
    setRowVisibleSafe(advancedForm, pgTargetSessionAttrs_, pg);
    setRowVisibleSafe(advancedForm, pgLoadBalanceHosts_, pg);

    const bool dm = (kind == DatabaseKind::Dameng);
    setRowVisibleSafe(advancedForm, dmLoginMode_, dm);
    setRowVisibleSafe(advancedForm, dmRwSeparate_, dm);
    setRowVisibleSafe(advancedForm, dmRwPercent_, dm);
    setRowVisibleSafe(advancedForm, dmSwitchTimes_, dm);
    setRowVisibleSafe(advancedForm, dmSwitchInterval_, dm);

    const bool mysql = isMySqlHaUiKind(kind);
    setRowVisibleSafe(advancedForm, mysqlClusterRouting_, mysql);

    const bool oracle = (kind == DatabaseKind::Oracle);
    setRowVisibleSafe(advancedForm, oracleLoadBalance_, oracle);
    setRowVisibleSafe(advancedForm, oracleFailover_, oracle);

    const bool mssql = (kind == DatabaseKind::SQLServer);
    setRowVisibleSafe(advancedForm, sqlServerMultiSubnet_, mssql);
    setRowVisibleSafe(advancedForm, sqlServerAppIntent_, mssql);

    const bool mongo = isMongoFamily(kind);
    setRowVisibleSafe(advancedForm, mongoReplicaSet_, mongo);
    setRowVisibleSafe(advancedForm, mongoReadPreference_, mongo);
}

} // namespace quesail::ui
