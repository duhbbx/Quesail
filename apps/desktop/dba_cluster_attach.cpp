// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "dba_cluster_attach.hpp"

#include "cluster_broadcast_page.hpp"
#include "cluster_monitor_page.hpp"
#include "components.hpp"
#include "quesail/cluster_broadcast.hpp"
#include "quesail/cluster_monitors.hpp"
#include "quesail/i18n.hpp"
#include "theme_style.hpp"

#include <QDialog>
#include <QFontMetrics>
#include <QHeaderView>
#include <QListWidget>
#include <QPointer>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTableWidget>
#include <algorithm>

namespace quesail::ui {

void attachClusterPagesToDbaDialog(
    CategoryList *sidebar,
    QStackedWidget *pages,
    const ConnectionProfile &profile,
    std::function<void(const QString &)> logCallback,
    std::function<void(const QString &role, const QString &badgeKind)> onRoleBadge,
    QVector<QWidget *> *themeAwarePagesOut) {
    if (!sidebar || !pages)
        return;

    const auto fam = clusterMonitorFamilyFor(profile.driver);
    const bool hasBroadcast = supportsClusterBroadcast(profile.driver);
    if (!fam && !hasBroadcast)
        return;

    ClusterSqlBroadcastPage *broadcastPage = nullptr;
    if (hasBroadcast) {
        broadcastPage = new ClusterSqlBroadcastPage(profile, logCallback, pages);
    }

    if (fam) {
        auto *monitorPage = new GenericClusterMonitorPage(
            profile,
            *fam,
            logCallback,
            std::move(onRoleBadge),
            [broadcastPage](const QVector<ClusterMemberEndpoint> &endpoints) {
                if (broadcastPage)
                    broadcastPage->mergeDiscoveredEndpoints(endpoints);
            },
            pages);
        monitorPage->setBroadcastCallbacks([sidebar, pages, broadcastPage](const ClusterMemberEndpoint &ep, bool jump) {
            if (!broadcastPage)
                return;
            broadcastPage->addOrSelectEndpoint(ep.host, ep.port, ep.role, ep.nodeName);
            if (jump) {
                const int idx = pages->indexOf(broadcastPage);
                if (idx >= 0) {
                    if (idx < sidebar->count())
                        sidebar->setCurrentRow(idx);
                    else
                        pages->setCurrentIndex(idx);
                }
            }
        });
        sidebar->addItem(trText(QStringLiteral("集群监控与资源")));
        pages->addWidget(monitorPage);
        if (themeAwarePagesOut)
            themeAwarePagesOut->push_back(monitorPage);
    }

    if (broadcastPage) {
        sidebar->addItem(trText(QStringLiteral("集群 SQL 广播")));
        pages->addWidget(broadcastPage);
        if (themeAwarePagesOut)
            themeAwarePagesOut->push_back(broadcastPage);
    }

    if (!themeAwarePagesOut) {
        QVector<QPointer<QWidget>> attached;
        if (fam) {
            if (QWidget *lastMon = pages->widget(pages->count() - (broadcastPage ? 2 : 1)))
                attached.push_back(lastMon);
        }
        if (broadcastPage)
            attached.push_back(broadcastPage);
        bindThemeRefresh(pages, [attached] {
            QVector<QWidget *> live;
            for (const auto &p : attached) {
                if (p)
                    live.push_back(p.data());
            }
            refreshAttachedClusterPagesTheme(live);
        });
    }
}

void refreshAttachedClusterPagesTheme(const QVector<QWidget *> &pages) {
    for (QWidget *w : pages) {
        if (!w)
            continue;
        if (auto *mon = dynamic_cast<GenericClusterMonitorPage *>(w))
            mon->refreshThemeStyles();
        else if (auto *bc = dynamic_cast<ClusterSqlBroadcastPage *>(w))
            bc->refreshThemeStyles();
    }
}

void attachClusterTabsToTabWidget(
    QTabWidget *tabs,
    const ConnectionProfile &profile,
    std::function<void(const QString &)> logCallback) {
    if (!tabs)
        return;
    const auto fam = clusterMonitorFamilyFor(profile.driver);
    const bool hasBroadcast = supportsClusterBroadcast(profile.driver);
    if (!fam && !hasBroadcast)
        return;
    QVector<QPointer<QWidget>> attached;
    ClusterSqlBroadcastPage *broadcastPage = nullptr;
    if (hasBroadcast)
        broadcastPage = new ClusterSqlBroadcastPage(profile, logCallback, tabs);
    if (fam) {
        auto *monitorPage = new GenericClusterMonitorPage(
            profile, *fam, logCallback, {},
            [broadcastPage](const QVector<ClusterMemberEndpoint> &endpoints) {
                if (broadcastPage)
                    broadcastPage->mergeDiscoveredEndpoints(endpoints);
            },
            tabs);
        monitorPage->setBroadcastCallbacks([tabs, broadcastPage](const ClusterMemberEndpoint &ep, bool jump) {
            if (!broadcastPage)
                return;
            broadcastPage->addOrSelectEndpoint(ep.host, ep.port, ep.role, ep.nodeName);
            if (jump)
                tabs->setCurrentWidget(broadcastPage);
        });
        tabs->addTab(monitorPage, trText(QStringLiteral("集群监控与资源")));
        attached.push_back(monitorPage);
    }
    if (broadcastPage) {
        tabs->addTab(broadcastPage, trText(QStringLiteral("集群 SQL 广播")));
        attached.push_back(broadcastPage);
    }
    bindThemeRefresh(tabs, [attached] {
        QVector<QWidget *> live;
        for (const auto &p : attached) {
            if (p)
                live.push_back(p.data());
        }
        refreshAttachedClusterPagesTheme(live);
    });
}

bool selectDbaDialogPageByObjectName(QDialog *dialog, const QString &pageObjectName) {
    if (!dialog || pageObjectName.isEmpty())
        return false;
    auto *pages = dialog->findChild<QStackedWidget *>();
    auto *sidebar = dialog->findChild<QListWidget *>();
    if (pages) {
        for (int i = 0; i < pages->count(); ++i) {
            QWidget *w = pages->widget(i);
            if (w && w->objectName() == pageObjectName) {
                if (sidebar && i < sidebar->count())
                    sidebar->setCurrentRow(i);
                else
                    pages->setCurrentIndex(i);
                return true;
            }
        }
    }
    if (auto *tabs = dialog->findChild<QTabWidget *>()) {
        for (int i = 0; i < tabs->count(); ++i) {
            QWidget *w = tabs->widget(i);
            if (w && w->objectName() == pageObjectName) {
                tabs->setCurrentIndex(i);
                return true;
            }
        }
    }
    return false;
}

void autoFitTableColumns(QTableWidget *table, int minColWidth, int maxColWidth) {
    if (!table || table->columnCount() <= 0)
        return;
    QHeaderView *header = table->horizontalHeader();
    if (!header)
        return;
    header->setMinimumSectionSize(44);
    header->setSectionResizeMode(QHeaderView::Interactive);
    header->setStretchLastSection(true);

    const QFontMetrics headerFm(header->font());
    const QFontMetrics cellFm(table->font());
    const int sampleRows = std::min(table->rowCount(), 100);
    for (int c = 0; c < table->columnCount(); ++c) {
        int width = minColWidth;
        if (auto *hi = table->horizontalHeaderItem(c))
            width = std::max(width, headerFm.horizontalAdvance(hi->text()) + 28);
        for (int r = 0; r < sampleRows; ++r) {
            if (auto *it = table->item(r, c)) {
                int cellW = cellFm.horizontalAdvance(it->text()) + 24;
                if (it->flags().testFlag(Qt::ItemIsUserCheckable))
                    cellW += 24;
                width = std::max(width, cellW);
            }
        }
        width = std::clamp(width, minColWidth, maxColWidth);
        table->setColumnWidth(c, width);
    }
}

} // namespace quesail::ui
