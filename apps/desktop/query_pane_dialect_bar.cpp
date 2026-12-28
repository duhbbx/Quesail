// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "query_pane_dialect_bar.hpp"

#include "components.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sql_dialect_override.hpp"

#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QSignalBlocker>
#include <QWidget>

namespace quesail {
namespace {

constexpr const char *kDialectLabelName = "queryDialectLabel";
constexpr const char *kDialectSelectorName = "queryDialectSelector";
constexpr const char *kLastProfileProp = "queryDialectLastProfileId";
constexpr const char *kOverrideProp = "queryDialectOverride";

class DialectCallbackHolder final : public QObject {
public:
    explicit DialectCallbackHolder(QObject *parent) : QObject(parent) {}
    std::function<void()> callback;
};

} // namespace

void attachQueryDialectControl(QWidget *pane, QWidget *toolbar, QHBoxLayout *tools) {
    if (!pane || !toolbar || !tools)
        return;
    if (toolbar->findChild<QComboBox *>(QString::fromLatin1(kDialectSelectorName)))
        return;

    auto *label = new QLabel(quesail::trText(QStringLiteral("方言")), toolbar);
    label->setObjectName(QString::fromLatin1(kDialectLabelName));
    label->setProperty("muted", true);
    label->setVisible(false);

    auto *selector = new ui::Select(toolbar);
    selector->setObjectName(QString::fromLatin1(kDialectSelectorName));
    selector->setAccessibleName(quesail::trText(QStringLiteral("SQL 方言")));
    selector->setToolTip(quesail::trText(QStringLiteral("临时切换当前查询标签的 SQL 方言，不影响连接配置")));
    selector->setVisible(false);

    auto *holder = new DialectCallbackHolder(selector);
    holder->setObjectName(QStringLiteral("queryDialectCallbackHolder"));
    QObject::connect(selector, QOverload<int>::of(&QComboBox::activated), pane, [pane, selector, holder](int) {
        pane->setProperty(kOverrideProp, selector->currentData().toString().trimmed().toLower());
        if (holder->callback)
            holder->callback();
    });

    tools->addWidget(label);
    tools->addWidget(selector);
}

void syncQueryDialectControl(QWidget *pane,
                             const ConnectionProfile &profile,
                             bool visible,
                             std::function<void()> onChanged) {
    if (!pane)
        return;
    const bool show = visible && supportsUserDialectSelection(profile.driver);
    auto *label = pane->findChild<QLabel *>(QString::fromLatin1(kDialectLabelName));
    auto *selector = pane->findChild<QComboBox *>(QString::fromLatin1(kDialectSelectorName));
    if (label)
        label->setVisible(show);
    if (!selector)
        return;
    selector->setVisible(show);
    if (!show)
        return;

    if (auto *holder = static_cast<DialectCallbackHolder *>(
            selector->findChild<QObject *>(QStringLiteral("queryDialectCallbackHolder"), Qt::FindDirectChildrenOnly)))
        holder->callback = std::move(onChanged);

    const QString lastProfile = pane->property(kLastProfileProp).toString();
    if (lastProfile != profile.id) {
        pane->setProperty(kLastProfileProp, profile.id);
        pane->setProperty(kOverrideProp, QString{});
    }

    const QString activeOverride = pane->property(kOverrideProp).toString().trimmed().toLower();
    const QString defaultLabel = quesail::trText(QStringLiteral("连接默认 (%1)"))
                                     .arg(quesail::trText(resolvedDialectLabel(profile)));

    const QSignalBlocker block(selector);
    selector->clear();
    selector->addItem(defaultLabel, QString{});
    const auto choices = availableDialectChoices(profile.driver);
    for (const auto &choice : choices) {
        if (choice.key.isEmpty())
            continue;
        selector->addItem(quesail::trText(choice.label), choice.key);
    }
    const int idx = activeOverride.isEmpty() ? 0 : selector->findData(activeOverride);
    selector->setCurrentIndex(idx >= 0 ? idx : 0);
}

void hideQueryDialectControl(QWidget *pane) {
    if (!pane)
        return;
    if (auto *label = pane->findChild<QLabel *>(QString::fromLatin1(kDialectLabelName)))
        label->setVisible(false);
    if (auto *selector = pane->findChild<QComboBox *>(QString::fromLatin1(kDialectSelectorName)))
        selector->setVisible(false);
}

QString currentQueryDialectOverride(const QWidget *pane) {
    if (!pane)
        return {};
    return pane->property(kOverrideProp).toString().trimmed().toLower();
}

void resetQueryDialectOverride(QWidget *pane) {
    if (!pane)
        return;
    pane->setProperty(kOverrideProp, QString{});
    pane->setProperty(kLastProfileProp, QString{});
}

} // namespace quesail
