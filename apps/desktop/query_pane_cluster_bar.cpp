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
#include <QMouseEvent>
#include <QPalette>
#include <QPointer>
#include <QVBoxLayout>

namespace quesail::ui {
namespace {

class ClusterInlineBadge final : public QLabel {
public:
    explicit ClusterInlineBadge(std::function<void()> onClick, QWidget *parent = nullptr)
        : QLabel(parent), onClick_(std::move(onClick)) {
        setObjectName(QStringLiteral("queryPaneClusterInlineBadge"));
        setProperty("badgeKind", QStringLiteral("default"));
        setProperty("i18nSkip", true);
        setCursor(Qt::PointingHandCursor);
        setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        hide();
    }

protected:
    void mouseReleaseEvent(QMouseEvent *e) override {
        if (e && e->button() == Qt::LeftButton && rect().contains(e->pos())) {
            if (onClick_)
                onClick_();
            e->accept();
            return;
        }
        QLabel::mouseReleaseEvent(e);
    }

private:
    std::function<void()> onClick_;
};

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
            openMonitor();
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

    void setInlineBadge(ClusterInlineBadge *badge) { inlineBadge_ = badge; }

    void openMonitor() {
        if (hasProfile_)
            openClusterMonitorForProfile(profile_, window());
    }

    void sync(const ConnectionProfile *profile, const QString &outcomeError) {
        if (profile) {
            const bool profileChanged = hasProfile_ && profile_.id != profile->id;
            profile_ = *profile;
            hasProfile_ = true;
            if (profileChanged)
                demotedActive_ = false;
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
        QString roleText;
        QString tipText;
        if (multiHost) {
            const auto eps = parseClusterEndpoints(profile_.host, defaultClusterPortFor(profile_.driver));
            const int nodeCount = int(eps.size()) > 0 ? int(eps.size()) : 1;
            roleText = trText(QStringLiteral("集群 · %1 节点")).arg(nodeCount);
            QStringList epLines;
            for (const auto &ep : eps)
                epLines << QStringLiteral("%1:%2").arg(ep.host).arg(ep.port);
            if (!epLines.isEmpty())
                tipText = epLines.join(QLatin1Char('\n')) + QLatin1Char('\n');
            tipText += trText(QStringLiteral("点击打开集群监控"));
        }

        if (inlineBadge_) {
            inlineBadge_->setText(roleText);
            inlineBadge_->setToolTip(tipText);
            inlineBadge_->setVisible(multiHost);
        }

        roleLabel_->setText(roleText);
        roleLabel_->setToolTip(tipText);
        roleLabel_->setVisible(multiHost && demotedActive_);

        alertLabel_->setText(trText(QStringLiteral("检测到主备切换（当前会话节点已降级为只读）")));
        alertLabel_->setVisible(demotedActive_);
        reconnectBtn_->setVisible(demotedActive_);
        monitorBtn_->setVisible(demotedActive_ && hasProfile_);
        dismissBtn_->setVisible(demotedActive_);

        setVisible(demotedActive_);
    }

    std::function<void()> onReconnect_;
    ConnectionProfile profile_;
    bool hasProfile_ = false;
    bool demotedActive_ = false;
    QPointer<ClusterInlineBadge> inlineBadge_;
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
    if (auto *toolbar = pane->findChild<QWidget *>(QStringLiteral("queryToolbar"))) {
        if (auto *hlay = qobject_cast<QHBoxLayout *>(toolbar->layout())) {
            QPointer<QueryPaneClusterBar> barGuard(bar);
            auto *badge = new ClusterInlineBadge([barGuard] {
                if (barGuard)
                    barGuard->openMonitor();
            }, toolbar);
            int insertIdx = hlay->count();
            if (auto *conn = toolbar->findChild<QWidget *>(QStringLiteral("activeConnection"))) {
                const int connIdx = hlay->indexOf(conn);
                if (connIdx >= 0)
                    insertIdx = connIdx;
            }
            hlay->insertWidget(insertIdx, badge);
            bar->setInlineBadge(badge);
        }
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
