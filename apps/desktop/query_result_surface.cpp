// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "query_result_surface.hpp"

#include "query_pane.hpp"
#include "quesail/document_commands.hpp"
#include "quesail/i18n.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QLabel>
#include <QPlainTextEdit>
#include <QSettings>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItem>

namespace quesail {
namespace {

QString normalizeViewMode(const QString &mode, const QString &fallback) {
    if (mode == QLatin1String("table") ||
        mode == QLatin1String("document") ||
        mode == QLatin1String("json")) {
        return mode;
    }
    return fallback.isEmpty() ? QStringLiteral("document") : fallback;
}

} // namespace

constexpr int kMaxJsonTreeNodes = 4096;
constexpr int kMaxJsonTreeDepth = 32;
constexpr int kJsonPathRole = Qt::UserRole + 1;
constexpr int kJsonRawValueRole = Qt::UserRole + 2;

void appendJsonTreeNode(QTreeWidget *tree,
                        QTreeWidgetItem *parent,
                        const QString &label,
                        const QString &path,
                        const QJsonValue &val,
                        int depth,
                        int &nodeCount) {
    if (nodeCount >= kMaxJsonTreeNodes)
        return;
    QString typeText;
    QString display;
    if (val.isObject()) {
        typeText = QStringLiteral("object");
        display = QStringLiteral("{%1}").arg(val.toObject().size());
    } else if (val.isArray()) {
        typeText = QStringLiteral("array");
        display = QStringLiteral("[%1]").arg(val.toArray().size());
    } else if (val.isString()) {
        typeText = QStringLiteral("string");
        const QString s = val.toString();
        display = s.size() > 256 ? s.left(256) : s;
    } else if (val.isDouble()) {
        typeText = QStringLiteral("number");
        display = QString::number(val.toDouble(), 'g', 12);
    } else if (val.isBool()) {
        typeText = QStringLiteral("bool");
        display = val.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    } else {
        typeText = QStringLiteral("null");
        display = QStringLiteral("null");
    }

    auto *item = new QTreeWidgetItem(QStringList{label, typeText, display});
    item->setData(0, kJsonPathRole, path);
    item->setData(0, kJsonRawValueRole, val.isString() ? val.toString() : display);
    if (parent)
        parent->addChild(item);
    else
        tree->addTopLevelItem(item);
    ++nodeCount;

    if (depth >= kMaxJsonTreeDepth || nodeCount >= kMaxJsonTreeNodes)
        return;
    if (val.isObject()) {
        const QJsonObject obj = val.toObject();
        for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
            if (nodeCount >= kMaxJsonTreeNodes)
                break;
            appendJsonTreeNode(tree, item, it.key(),
                               path + QLatin1Char('.') + it.key(),
                               it.value(), depth + 1, nodeCount);
        }
    } else if (val.isArray()) {
        const QJsonArray arr = val.toArray();
        for (int i = 0; i < arr.size(); ++i) {
            if (nodeCount >= kMaxJsonTreeNodes)
                break;
            appendJsonTreeNode(tree, item, QStringLiteral("[%1]").arg(i),
                               QStringLiteral("%1[%2]").arg(path).arg(i),
                               arr.at(i), depth + 1, nodeCount);
        }
    }
}

void populateQueryJsonTree(QTreeWidget *tree, const QString &jsonText) {
    if (!tree)
        return;
    tree->clear();
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(jsonText.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || doc.isNull()) {
        auto *item = new QTreeWidgetItem(QStringList{
            QStringLiteral("$"), QStringLiteral("text"),
            jsonText.left(256)
        });
        tree->addTopLevelItem(item);
        return;
    }
    int nodeCount = 0;
    if (doc.isArray()) {
        const QJsonArray arr = doc.array();
        for (int i = 0; i < arr.size(); ++i) {
            if (nodeCount >= kMaxJsonTreeNodes)
                break;
            appendJsonTreeNode(tree, nullptr, QStringLiteral("[%1]").arg(i),
                               QStringLiteral("$[%1]").arg(i),
                               arr.at(i), 0, nodeCount);
        }
    } else if (doc.isObject()) {
        appendJsonTreeNode(tree, nullptr, QStringLiteral("$"),
                           QStringLiteral("$"),
                           doc.object(), 0, nodeCount);
    }
    tree->expandToDepth(1);
}

QString queryResultViewModeSettingKey(DatabaseKind driver) {
    return isMongoFamily(driver)
        ? QStringLiteral("queryPane/mongoViewMode")
        : QStringLiteral("queryPane/jsonResultViewMode");
}

QString savedQueryResultViewMode(const QuerySurfaceSpec &spec, DatabaseKind driver) {
    QSettings settings;
    const QString fallback = isMongoFamily(driver)
        ? QStringLiteral("document")
        : (spec.defaultJsonResultViewMode.isEmpty() ? QStringLiteral("json") : spec.defaultJsonResultViewMode);
    const QString saved = settings.value(queryResultViewModeSettingKey(driver), fallback).toString();
    return normalizeViewMode(saved, fallback);
}

void refreshQueryJsonResultView(QueryResultPage *page,
                                DatabaseKind driver,
                                const QString &lastError,
                                bool executing) {
    if (!page || !page->mongoJsonView || !page->mongoJsonStatus)
        return;
    const bool isMongo = isMongoFamily(driver);
    if (executing) {
        page->mongoJsonStatus->setText(quesail::trText(isMongo ? QStringLiteral("正在加载文档") : QStringLiteral("正在加载结果")));
        page->mongoJsonView->setPlainText(quesail::trText(isMongo ? QStringLiteral("// 正在查询 MongoDB 文档…") : QStringLiteral("// 正在加载 JSON 结果…")));
        if (page->mongoJsonCopyAll)
            page->mongoJsonCopyAll->setEnabled(false);
        return;
    }
    if (!lastError.isEmpty()) {
        page->mongoJsonStatus->setText(quesail::trText(QStringLiteral("查询失败")));
        page->mongoJsonView->setPlainText(lastError);
        if (page->mongoJsonCopyAll)
            page->mongoJsonCopyAll->setEnabled(false);
        return;
    }
    const QueryResult displayed = page->model ? page->model->displayedResult() : QueryResult{};
    if (displayed.rows.isEmpty()) {
        page->mongoJsonStatus->setText(quesail::trText(isMongo ? QStringLiteral("当前页暂无文档") : QStringLiteral("当前页暂无结果")));
        page->mongoJsonView->setPlainText(QStringLiteral("[]"));
        if (page->mongoJsonCopyAll)
            page->mongoJsonCopyAll->setEnabled(true);
        return;
    }
    bool truncated = false;
    const QString formatted = formatMongoResultJson(displayed, page->mongoJsonFormat, 4 * 1024 * 1024, &truncated);
    page->mongoJsonView->setPlainText(formatted);
    if (page->mongoJsonTree && page->mongoJsonTree->isVisible())
        populateQueryJsonTree(page->mongoJsonTree, formatted);
    const QString countKey = isMongo
        ? QStringLiteral("当前页共 %1 条文档%2")
        : QStringLiteral("当前页共 %1 条记录%2");
    page->mongoJsonStatus->setText(quesail::trText(countKey)
        .arg(displayed.rows.size())
        .arg(truncated ? quesail::trText(QStringLiteral("（超出 4 MiB 上限已截断）")) : QString{}));
    if (page->mongoJsonCopyAll)
        page->mongoJsonCopyAll->setEnabled(true);
}

void applyQueryResultViewMode(
    QueryResultPage *page,
    const QString &mode,
    const QuerySurfaceSpec &spec,
    DatabaseKind driver,
    WorkspaceTabKind tabKind,
    const QueryResult &rawResult,
    const QString &lastError,
    bool executing,
    const std::function<void(QueryResultPage *)> &syncTransposed,
    const std::function<void(QueryResultPage *)> &updateColumnActions) {
    if (!page || !page->initialized)
        return;
    const QString fallback = isMongoFamily(driver)
        ? QStringLiteral("document")
        : (spec.defaultJsonResultViewMode.isEmpty() ? QStringLiteral("json") : spec.defaultJsonResultViewMode);
    const QString effective = normalizeViewMode(mode, fallback);
    QSettings settings;
    settings.setValue(queryResultViewModeSettingKey(driver), effective);
    if (page->mongoViewTable) page->mongoViewTable->setChecked(effective == QLatin1String("table"));
    if (page->mongoViewDocument) page->mongoViewDocument->setChecked(effective == QLatin1String("document"));
    if (page->mongoViewJson) page->mongoViewJson->setChecked(effective == QLatin1String("json"));

    const bool enabled = spec.supportsJsonResultView && tabKind != WorkspaceTabKind::Definition;
    const bool jsonActive = enabled && effective == QLatin1String("json");
    if (page->mongoJsonPanel)
        page->mongoJsonPanel->setVisible(jsonActive);
    if (page->grid)
        page->grid->setVisible(!jsonActive);
    if (effective == QLatin1String("document") || effective == QLatin1String("table")) {
        if (!rawResult.columns.isEmpty() && page->model) {
            const QueryResult nextView = (effective == QLatin1String("table") && isMongoFamily(driver))
                ? flattenMongoResultTable(rawResult)
                : rawResult;
            page->unmaskedResult = nextView;
            page->model->setResult(nextView);
        }
    }
    if (page->grid) {
        if (effective == QLatin1String("document")) {
            page->grid->setWordWrap(true);
            if (page->model && page->model->rowCount() <= 100)
                page->grid->resizeRowsToContents(); // perf-allow: capped at <=100 document rows
        } else if (effective == QLatin1String("table")) {
            page->grid->setWordWrap(false);
        }
    }
    if (jsonActive)
        refreshQueryJsonResultView(page, driver, lastError, executing);
    if (page->inspectorBtn && page->inspectorBtn->isChecked()) {
        if (jsonActive)
            page->inspectorBtn->setChecked(false);
        else if (syncTransposed)
            syncTransposed(page);
    }
    if (updateColumnActions)
        updateColumnActions(page);
}

void updateQueryResultViewControls(
    QueryResultPage *page,
    const QuerySurfaceSpec &spec,
    DatabaseKind driver,
    WorkspaceTabKind tabKind,
    const QueryResult &rawResult,
    const QString &lastError,
    bool executing,
    const std::function<void()> &updateFooter,
    const std::function<void(QueryResultPage *)> &syncTransposed,
    const std::function<void(QueryResultPage *)> &updateColumnActions) {
    if (!page || !page->initialized)
        return;
    const bool enabled = spec.supportsJsonResultView && tabKind != WorkspaceTabKind::Definition;
    if (page->mongoViewSwitchBar)
        page->mongoViewSwitchBar->setVisible(enabled);
    if (!enabled) {
        if (page->mongoJsonPanel)
            page->mongoJsonPanel->hide();
        if (page->grid)
            page->grid->show();
        if (updateFooter)
            updateFooter();
        return;
    }
    applyQueryResultViewMode(page, savedQueryResultViewMode(spec, driver), spec, driver, tabKind,
                             rawResult, lastError, executing, syncTransposed, updateColumnActions);
}

QString detectQueryResultSurfaceNotice(DatabaseKind driver, const QueryResult &result) {
    if (!isCqlFamily(driver) || result.columns.isEmpty() || result.rows.isEmpty())
        return {};
    int appliedCol = -1;
    for (int i = 0; i < result.columns.size(); ++i) {
        if (result.columns.at(i).compare(QLatin1String("[applied]"), Qt::CaseInsensitive) == 0) {
            appliedCol = i;
            break;
        }
    }
    if (appliedCol < 0)
        return {};
    for (const auto &row : result.rows) {
        if (appliedCol >= row.size())
            continue;
        const QVariant &cell = row.at(appliedCol);
        const QString text = cell.toString().trimmed();
        if ((cell.userType() == QMetaType::Bool && !cell.toBool()) ||
            text.compare(QLatin1String("false"), Qt::CaseInsensitive) == 0 ||
            text == QLatin1String("0")) {
            return quesail::trText(QStringLiteral("轻量级事务条件未满足（[applied] = false），当前行未被修改。"));
        }
    }
    return {};
}

bool shouldPreferChartTab(const QuerySurfaceSpec &spec, const QueryResult &result) {
    return spec.prefersChartTab && !result.rows.isEmpty() && result.columns.size() >= 2;
}

} // namespace quesail
