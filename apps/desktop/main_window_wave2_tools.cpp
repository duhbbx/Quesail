// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "main_window_wave2_tools.hpp"
#include "components.hpp"
#include "data_pane.hpp"
#include "editor_live_template_session.hpp"
#include "live_template_manager_dialog.hpp"
#include "fulltext_data_search_dialog.hpp"
#include "local_kv_browser_pane.hpp"
#include "main_window.hpp"
#include "schema_payload_dialog.hpp"
#include "schema_payload_preview_widget.hpp"
#include "wire_proxy_pane.hpp"
#include "workspace_pane.hpp"
#include "workspace_split_controller.hpp"
#include "quesail/i18n.hpp"

#include <QMenu>
#include <QVBoxLayout>

namespace quesail::ui {

namespace {
class ToolWorkspacePane final : public WorkspacePane {
public:
    ToolWorkspacePane(QWidget *content, const QString &toolId, QWidget *parent = nullptr)
        : WorkspacePane(parent), toolId_(toolId) {
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(0);
        content->setParent(this);
        layout->addWidget(content);
    }
    QJsonObject sessionState() const override {
        QJsonObject obj;
        obj.insert(QStringLiteral("tool"), toolId_);
        return obj;
    }
private:
    QString toolId_;
};
} // namespace

void appendWave2ToolsMenuActions(QMenu *toolsMenu, MainWindow *window) {
    if (!toolsMenu || !window)
        return;
    toolsMenu->addSeparator();
    addIconAction(*toolsMenu, QuickActionIcon::Search,
                  quesail::trText(QStringLiteral("全库数据全文检索")),
                  window, [window] { openFullTextDataSearchDialog(window); })
        ->setObjectName(QStringLiteral("toolFullTextDataSearch"));
    addIconAction(*toolsMenu, QuickActionIcon::Outline,
                  quesail::trText(QStringLiteral("自动替换与实时模板")),
                  window, [window] { openLiveTemplateManagerDialog(window); })
        ->setObjectName(QStringLiteral("toolLiveTemplates"));
    toolsMenu->addSeparator();
    addIconAction(*toolsMenu, QuickActionIcon::Type,
                  quesail::trText(QStringLiteral("二进制 Schema 解码")),
                  window, [window] { openSchemaPayloadDialog(window); })
        ->setObjectName(QStringLiteral("toolSchemaPayloadCodec"));
    addIconAction(*toolsMenu, QuickActionIcon::Network,
                  quesail::trText(QStringLiteral("本地 SQL 透明代理抓包")),
                  window, [window] { openWireProxyPane(window); })
        ->setObjectName(QStringLiteral("toolLocalWireProxy"));
    addIconAction(*toolsMenu, QuickActionIcon::Database,
                  quesail::trText(QStringLiteral("本地 KV 文件浏览器")),
                  window, [window] { openLocalKvBrowserPane(window); })
        ->setObjectName(QStringLiteral("toolLocalKvBrowser"));
}

void openFullTextDataSearchDialog(MainWindow *window,
                                  const QString &profileId,
                                  const QString &database,
                                  const QString &schema) {
    if (!window)
        return;
    auto *dlg = new FullTextDataSearchDialog(window->profiles_, profileId, database, schema, window);
    dlg->setAttribute(Qt::WA_DeleteOnClose, true);
    QObject::connect(dlg, &FullTextDataSearchDialog::openPreviewSqlRequested, window,
                     [window](const QString &pid, const QString &db, const QString &sch, const QString &sql) {
                         window->newQuery(sql, pid, db, quesail::WorkspaceTabKind::Query, sch);
                     });
    QObject::connect(dlg, &FullTextDataSearchDialog::openTableRowRequested, window,
                     [window](const QString &pid, const quesail::CatalogNode &node,
                              const QString &col, const QVariant &val) {
                         auto it = window->profiles_.cend();
                         for (auto cur = window->profiles_.cbegin(); cur != window->profiles_.cend(); ++cur) {
                             if (cur->id == pid) { it = cur; break; }
                         }
                         if (it == window->profiles_.cend())
                             return;
                         if (auto *dp = window->createDataPane(*it, node)) {
                             if (!col.isEmpty())
                                 dp->applyInitialFilter(col, quesail::DataFilter::Equal, val);
                             window->addWorkspaceTab(dp, dp->tabTitle(), quesail::ui::databaseIcon(it->driver));
                         }
                     });
    dlg->show();
}

void openLiveTemplateManagerDialog(MainWindow *window) {
    if (!window)
        return;
    auto *dlg = new LiveTemplateManagerDialog(window);
    dlg->setAttribute(Qt::WA_DeleteOnClose, true);
    dlg->show();
}

void openSchemaPayloadDialog(MainWindow *window) {
    if (!window)
        return;
    auto *dlg = new SchemaPayloadDialog(window);
    dlg->setAttribute(Qt::WA_DeleteOnClose, true);
    dlg->show();
}

void openWireProxyPane(MainWindow *window) {
    if (!window)
        return;
    auto *content = new ::WireProxyPane(window);
    auto *pane = new ToolWorkspacePane(content, QStringLiteral("wireProxy"), window);
    QObject::connect(content, &::WireProxyPane::openSqlInEditor, window,
                     [window](const QString &sql, quesail::WireProtocolKind) {
                         window->newQuery(sql);
                     });
    window->addWorkspaceTab(pane, content->tabTitle(), quickActionIcon(QuickActionIcon::Network));
}

void openLocalKvBrowserPane(MainWindow *window) {
    if (!window)
        return;
    auto *content = new LocalKvBrowserPane(window);
    auto *schemaPreview = new SchemaPayloadPreviewWidget(content);
    content->addValueInspectorTab(quesail::trText(QStringLiteral("Schema 解码")), schemaPreview);
    QObject::connect(content, &LocalKvBrowserPane::currentValueChanged, schemaPreview,
                     [schemaPreview](const QByteArray &value) {
                         if (value.isEmpty())
                             schemaPreview->clear();
                         else
                             schemaPreview->setData(value);
                     });
    auto *pane = new ToolWorkspacePane(content, QStringLiteral("localKvBrowser"), window);
    window->addWorkspaceTab(pane, content->tabTitle(), quickActionIcon(QuickActionIcon::Database));
}

} // namespace quesail::ui
