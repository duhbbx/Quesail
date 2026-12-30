// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "query_pane_cluster_bar.hpp"

#include "components.hpp"
#include "dba_tools_launcher.hpp"
#include "quesail/cluster_endpoints.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QColor>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QPalette>
#include <QVBoxLayout>

namespace quesail::ui {
namespace {

class QueryPaneClusterBar final : public QFrame {
public:
    explicit QueryPaneClusterBar(std::function<void()> onReconnect, QWidget *parent = nullptr)
        : QFrame(parent), onReconnect_(std::move(onReconnect)) {
        setObjectName(QStringLiteral("queryPaneClusterBar"));
        auto *lay = new QHBoxLayout(this);
        lay->setContentsMargins(10, 4, 10, 4);
        lay->setSpacing(8);

        roleLabel_ = new QLabel(this);
        roleLabel_->setObjectName(QStringLiteral("queryPaneClusterRoleLabel"));
        roleLabel_->setProperty("i18nSkip", true);
        lay->addWidget(roleLabel_);

        alertLabel_ = new QLabel(this);
        alertLabel_->setObjectName(QStringLiteral("queryPaneClusterAlertLabel"));
        alertLabel_->setWordWrap(true);
        lay->addWidget(alertLabel_, 1);

        reconnectBtn_ = new PushButton(trText(QStringLiteral("重连新主库")), this);
        reconnectBtn_->setObjectName(QStringLiteral("queryPaneClusterReconnectBtn"));
        reconnectBtn_->setProperty("primary", true);
        connect(reconnectBtn_, &PushButton::clicked, this, [this] {
            if (onReconnect_)
                onReconnect_();
            demotedActive_ = false;
            updateVisuals();
        });
        lay->addWidget(reconnectBtn_);

        monitorBtn_ = new PushButton(trText(QStringLiteral("集群监控")), this);
        monitorBtn_->setObjectName(QStringLiteral("queryPaneClusterMonitorBtn"));
        connect(monitorBtn_, &PushButton::clicked, this, [this] {
            if (hasProfile_)
                openClusterMonitorForProfile(profile_, window());
        });
        lay->addWidget(monitorBtn_);

        dismissBtn_ = new PushButton(QStringLiteral("×"), this);
        dismissBtn_->setObjectName(QStringLiteral("queryPaneClusterDismissBtn"));
        dismissBtn_->setFixedWidth(24);
        connect(dismissBtn_, &PushButton::clicked, this, [this] {
            demotedActive_ = false;
            updateVisuals();
        });
        lay->addWidget(dismissBtn_);

        applyThemeStyle();
        bindThemeRefresh(this, [this] { applyThemeStyle(); });
        setVisible(false);
    }

    void sync(const ConnectionProfile *profile, const QString &outcomeError) {
        if (profile) {
            profile_ = *profile;
            hasProfile_ = true;
        }
        const bool isDemoted = !outcomeError.trimmed().isEmpty() && isClusterReadOnlyDemotionError(outcomeError);
        if (isDemoted)
            demotedActive_ = true;
        updateVisuals();
    }

    bool alertVisible() const { return demotedActive_ && !isHidden(); }

private:
    void applyThemeStyle() {
        const auto &c = activeThemeSpec().colors;
        setAutoFillBackground(true);
        QPalette pal = palette();
        pal.setColor(QPalette::Window, QColor(c.bgSubtle));
        setPalette(pal);
        QPalette alertPal = alertLabel_->palette();
        alertPal.setColor(QPalette::WindowText, QColor(c.warning));
        alertLabel_->setPalette(alertPal);
    }

    void updateVisuals() {
        const bool multiHost = hasProfile_ &&
            (profile_.host.contains(QLatin1Char(',')) || profile_.jdbcConnectionUrl.contains(QLatin1Char(',')));
        if (multiHost) {
            const auto eps = parseClusterEndpoints(profile_.host, defaultClusterPortFor(profile_.driver));
            roleLabel_->setText(trText(QStringLiteral("集群 · %1 节点")).arg(int(eps.size()) > 0 ? int(eps.size()) : 1));
            roleLabel_->setVisible(true);
        } else {
            roleLabel_->setVisible(false);
        }

        alertLabel_->setText(trText(QStringLiteral("检测到主备切换（当前会话节点已降级为只读）")));
        alertLabel_->setVisible(demotedActive_);
        reconnectBtn_->setVisible(demotedActive_);
        monitorBtn_->setVisible(demotedActive_ && hasProfile_);
        dismissBtn_->setVisible(demotedActive_);

        setVisible(demotedActive_ || multiHost);
    }

    std::function<void()> onReconnect_;
    ConnectionProfile profile_;
    bool hasProfile_ = false;
    bool demotedActive_ = false;
    QLabel *roleLabel_ = nullptr;
    QLabel *alertLabel_ = nullptr;
    PushButton *reconnectBtn_ = nullptr;
    PushButton *monitorBtn_ = nullptr;
    PushButton *dismissBtn_ = nullptr;
};

} // namespace

void attachQueryPaneClusterBar(QWidget *pane, std::function<void()> onReconnect) {
    if (!pane || pane->findChild<QFrame *>(QStringLiteral("queryPaneClusterBar")))
        return;
    auto *bar = new QueryPaneClusterBar(std::move(onReconnect), pane);
    if (auto *vbox = qobject_cast<QVBoxLayout *>(pane->layout())) {
        const int idx = vbox->count() > 0 ? 1 : 0;
        vbox->insertWidget(idx, bar);
    } else {
        bar->hide();
    }
}

void syncQueryPaneClusterBar(QWidget *pane, const ConnectionProfile *profile, const QString &outcomeError) {
    if (!pane)
        return;
    if (auto *raw = pane->findChild<QFrame *>(QStringLiteral("queryPaneClusterBar")))
        static_cast<QueryPaneClusterBar *>(raw)->sync(profile, outcomeError);
}

bool isQueryPaneClusterAlertVisible(const QWidget *pane) {
    if (!pane)
        return false;
    if (const auto *raw = pane->findChild<QFrame *>(QStringLiteral("queryPaneClusterBar")))
        return static_cast<const QueryPaneClusterBar *>(raw)->alertVisible();
    return false;
}

} // namespace quesail::ui
