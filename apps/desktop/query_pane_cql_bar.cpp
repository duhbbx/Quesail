// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "query_pane_cql_bar.hpp"

#include "components.hpp"
#include "quesail/i18n.hpp"

#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QSignalBlocker>
#include <QWidget>

namespace quesail {
namespace {

constexpr const char *kCqlConsistencySelectorName = "cqlConsistencySelector";
constexpr const char *kCqlConsistencyLabelName = "cqlConsistencyLabel";

const QStringList &allConsistencyLevels() {
    static const QStringList levels{
        QStringLiteral("LOCAL_ONE"),
        QStringLiteral("ONE"),
        QStringLiteral("TWO"),
        QStringLiteral("THREE"),
        QStringLiteral("QUORUM"),
        QStringLiteral("ALL"),
        QStringLiteral("LOCAL_QUORUM"),
        QStringLiteral("EACH_QUORUM"),
        QStringLiteral("SERIAL"),
        QStringLiteral("LOCAL_SERIAL"),
        QStringLiteral("ANY"),
    };
    return levels;
}

} // namespace

void attachCqlConsistencyControl(QWidget *toolbar, QHBoxLayout *tools) {
    if (!toolbar || !tools)
        return;
    if (toolbar->findChild<QComboBox *>(QString::fromLatin1(kCqlConsistencySelectorName)))
        return;
    auto *label = new QLabel(QStringLiteral("一致性"), toolbar);
    label->setObjectName(QString::fromLatin1(kCqlConsistencyLabelName));
    label->setProperty("muted", true);
    label->setVisible(false);

    auto *selector = new ui::Select(toolbar);
    selector->setObjectName(QString::fromLatin1(kCqlConsistencySelectorName));
    selector->setAccessibleName(QStringLiteral("CQL 一致性级别"));
    selector->setToolTip(QStringLiteral("仅对当前查询标签生效，留空使用连接默认一致性级别"));
    selector->addItem(QStringLiteral("默认一致性"), QString{});
    for (const QString &level : allConsistencyLevels())
        selector->addItem(level, level);
    selector->setVisible(false);

    tools->addWidget(label);
    tools->addWidget(selector);
}

void syncCqlConsistencyControl(QWidget *pane, DatabaseKind driver, const QString &profileDefault) {
    if (!pane)
        return;
    const bool show = isCqlFamily(driver);
    if (auto *label = pane->findChild<QLabel *>(QString::fromLatin1(kCqlConsistencyLabelName)))
        label->setVisible(show);
    if (auto *selector = pane->findChild<QComboBox *>(QString::fromLatin1(kCqlConsistencySelectorName))) {
        selector->setVisible(show);
        if (show) {
            const QSignalBlocker block(selector);
            const QString defLabel = profileDefault.trimmed().isEmpty()
                                         ? QStringLiteral("默认 (LOCAL_ONE)")
                                         : quesail::trText(QStringLiteral("默认 (%1)")).arg(profileDefault.trimmed().toUpper());
            selector->setItemText(0, defLabel);
        }
    }
}

QString currentCqlConsistency(const QWidget *pane) {
    if (!pane)
        return {};
    const auto *selector = pane->findChild<QComboBox *>(QString::fromLatin1(kCqlConsistencySelectorName));
    if (!selector || !selector->isVisible())
        return {};
    return selector->currentData().toString().trimmed().toUpper();
}

} // namespace quesail
