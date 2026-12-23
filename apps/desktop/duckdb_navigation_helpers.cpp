// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "duckdb_navigation_helpers.hpp"

#include "components.hpp"
#include "message_dialog.hpp"
#include "quesail/duckdb_analytics.hpp"
#include "quesail/duckdb_ops.hpp"
#include "quesail/i18n.hpp"

#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QMimeData>
#include <QPointer>
#include <QThread>
#include <QUrl>
#include <QVBoxLayout>

namespace {

bool isDuckDbSystemCatalog(const QString &catalog) {
    const QString lower = catalog.trimmed().toLower();
    return lower.isEmpty() || lower == QLatin1String("main") ||
           lower == QLatin1String("memory") || lower == QLatin1String("temp") ||
           lower == QLatin1String("system");
}

QString quoteDuckDbIdent(QString ident) {
    return QLatin1Char('"') + ident.replace(QLatin1Char('"'), QStringLiteral("\"\"")) +
           QLatin1Char('"');
}

QString buildSummarizeMenuSql(const quesail::CatalogNode &node) {
    const QString obj = node.object.trimmed().isEmpty() ? node.name.trimmed() : node.object.trimmed();
    QString target;
    if (!node.database.trimmed().isEmpty() && !isDuckDbSystemCatalog(node.database))
        target += quoteDuckDbIdent(node.database.trimmed()) + QLatin1Char('.');
    if (!node.schema.trimmed().isEmpty())
        target += quoteDuckDbIdent(node.schema.trimmed()) + QLatin1Char('.');
    target += quoteDuckDbIdent(obj);
    return QStringLiteral("SUMMARIZE %1;").arg(target);
}

void runDuckDbAsyncAction(QWidget *parent,
                          const QString &title,
                          std::function<quesail::DuckDbOpResult(const quesail::Cancellation &)> work,
                          std::function<void()> onSuccess = {}) {
    QPointer<QWidget> anchor(parent);
    const auto cancel = std::make_shared<std::atomic<bool>>(false);
    auto *thread = QThread::create([anchor, title, cancel, work = std::move(work), onSuccess = std::move(onSuccess)]() mutable {
        quesail::DuckDbOpResult res;
        try {
            res = work(cancel);
        } catch (const std::exception &e) {
            res.error = QString::fromUtf8(e.what());
        } catch (...) {
            res.error = quesail::trText(QStringLiteral("执行过程中发生未知错误。"));
        }
        if (!anchor)
            return;
        QMetaObject::invokeMethod(anchor, [anchor, title, res, onSuccess = std::move(onSuccess)] {
            if (!anchor)
                return;
            if (res.ok) {
                if (onSuccess)
                    onSuccess();
                if (!res.summary.isEmpty())
                    quesail::ui::MessageDialog::information(anchor, title, res.summary);
            } else {
                quesail::ui::MessageDialog::warning(
                    anchor, title,
                    res.error.isEmpty() ? quesail::trText(QStringLiteral("操作失败")) : res.error);
            }
        }, Qt::QueuedConnection);
    });
    QObject::connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void openAttachDuckDbDialog(QWidget *parent,
                            const quesail::ConnectionProfile &profile,
                            const std::function<void()> &refreshTree) {
    QDialog dialog(parent);
    dialog.setWindowTitle(quesail::trText(QStringLiteral("挂载外部库 (ATTACH)")));
    dialog.setMinimumWidth(460);
    auto *root = new QVBoxLayout(&dialog);
    auto *form = new QFormLayout();
    auto *aliasEdit = new quesail::ui::TextInput(&dialog);
    aliasEdit->setPlaceholderText(quesail::trText(QStringLiteral("别名，例如 ext_db")));
    auto *targetRow = new QHBoxLayout();
    auto *targetEdit = new quesail::ui::TextInput(&dialog);
    targetEdit->setPlaceholderText(quesail::trText(QStringLiteral("文件路径或连接 DSN")));
    auto *browseBtn = new quesail::ui::PushButton(quesail::trText(QStringLiteral("浏览")), &dialog);
    targetRow->addWidget(targetEdit, 1);
    targetRow->addWidget(browseBtn);
    auto *typeSelect = new quesail::ui::Select(&dialog);
    typeSelect->addItem(quesail::trText(QStringLiteral("自动")), QString());
    for (const QString &t : {QStringLiteral("DUCKDB"), QStringLiteral("SQLITE"), QStringLiteral("POSTGRES"),
                             QStringLiteral("MYSQL"), QStringLiteral("DUCKLAKE"), QStringLiteral("ICEBERG")})
        typeSelect->addItem(t, t);
    auto *readOnlyCheck = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("只读模式")), &dialog);
    form->addRow(quesail::trText(QStringLiteral("别名")), aliasEdit);
    form->addRow(quesail::trText(QStringLiteral("源路径 / DSN")), targetRow);
    form->addRow(quesail::trText(QStringLiteral("类型")), typeSelect);
    form->addRow(QString(), readOnlyCheck);
    root->addLayout(form);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    root->addWidget(buttons);

    QObject::connect(browseBtn, &QPushButton::clicked, &dialog, [&] {
        const QString file = QFileDialog::getOpenFileName(
            &dialog, quesail::trText(QStringLiteral("选择要挂载的数据库文件")), targetEdit->text(),
            QStringLiteral("Databases (*.duckdb *.ddb *.sqlite *.sqlite3 *.db);;*"));
        if (!file.isEmpty()) {
            targetEdit->setText(file);
            if (aliasEdit->text().trimmed().isEmpty())
                aliasEdit->setText(quesail::suggestDuckDbObjectNameFromFile(file));
        }
    });
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    if (dialog.exec() != QDialog::Accepted)
        return;

    quesail::DuckDbAttachSpec spec;
    spec.alias = aliasEdit->text().trimmed();
    spec.target = targetEdit->text().trimmed();
    spec.type = typeSelect->currentData().toString();
    spec.readOnly = readOnlyCheck->isChecked();
    runDuckDbAsyncAction(
        parent,
        quesail::trText(QStringLiteral("挂载外部库 (ATTACH)")),
        [profile, spec](const quesail::Cancellation &cancel) {
            return quesail::attachDuckDbCatalog(profile, spec, cancel);
        },
        refreshTree);
}

} // namespace

bool extractSupportedDuckDbDropFiles(const QMimeData *mime, QStringList *outFiles) {
    if (!mime || !mime->hasUrls())
        return false;
    QStringList files;
    const auto urls = mime->urls();
    for (int i = 0; i < int(urls.size()); ++i) {
        if (!urls.at(i).isLocalFile())
            continue;
        const QString path = urls.at(i).toLocalFile();
        if (QFileInfo(path).isFile() && quesail::isSupportedDuckDbDropFile(path))
            files << path;
    }
    if (files.isEmpty())
        return false;
    if (outFiles)
        *outFiles = files;
    return true;
}

void appendDuckDbContextMenuActions(
    QMenu &menu,
    QWidget *parent,
    const quesail::ConnectionProfile &profile,
    const quesail::CatalogNode &node,
    bool idle,
    bool readOnly,
    bool connected,
    const std::function<void(const QString &sql, const QString &db, const QString &schema)> &openAndRunQuery,
    const std::function<void()> &refreshTree) {
    if (profile.driver != quesail::DatabaseKind::DuckDb)
        return;
    const QString kind = node.kind;
    if (kind == QLatin1String("table") || kind == QLatin1String("view")) {
        menu.addSeparator();
        auto *summarizeAct = menu.addAction(quesail::trText(QStringLiteral("数据画像 (SUMMARIZE)")), parent,
                                            [node, openAndRunQuery] {
            if (openAndRunQuery)
                openAndRunQuery(buildSummarizeMenuSql(node), node.database, node.schema);
        });
        summarizeAct->setObjectName(QStringLiteral("contextDuckDbSummarize"));
        summarizeAct->setEnabled(idle);
        if (kind == QLatin1String("table")) {
            auto *exportAct = menu.addAction(quesail::trText(QStringLiteral("导出 Parquet")), parent,
                                             [parent, profile, node] {
                const QString obj = node.object.trimmed().isEmpty() ? node.name.trimmed() : node.object.trimmed();
                const QString defaultFile = obj + QStringLiteral(".parquet");
                const QString dest = QFileDialog::getSaveFileName(
                    parent, quesail::trText(QStringLiteral("导出 Parquet 文件")), defaultFile,
                    QStringLiteral("Parquet (*.parquet)"));
                if (dest.isEmpty())
                    return;
                runDuckDbAsyncAction(
                    parent,
                    quesail::trText(QStringLiteral("导出 Parquet")),
                    [profile, schema = node.schema, obj, dest](const quesail::Cancellation &cancel) {
                        return quesail::exportDuckDbTableToParquet(
                            profile, schema, obj, dest, QStringLiteral("ZSTD"), cancel);
                    });
            });
            exportAct->setObjectName(QStringLiteral("contextDuckDbExportParquet"));
            exportAct->setEnabled(idle);
        }
    } else if (kind == QLatin1String("database") && !isDuckDbSystemCatalog(node.database)) {
        menu.addSeparator();
        auto *detachAct = menu.addAction(quesail::trText(QStringLiteral("卸载 (DETACH)")), parent,
                                         [parent, profile, alias = node.database, refreshTree] {
            const auto reply = quesail::ui::MessageDialog::question(
                parent,
                quesail::trText(QStringLiteral("卸载外部数据库")),
                quesail::trText(QStringLiteral("确定要从当前 DuckDB 会话卸载「%1」吗？")).arg(alias));
            if (reply != QMessageBox::Yes && reply != QMessageBox::Ok)
                return;
            runDuckDbAsyncAction(
                parent,
                quesail::trText(QStringLiteral("卸载 (DETACH)")),
                [profile, alias](const quesail::Cancellation &cancel) {
                    return quesail::detachDuckDbCatalog(profile, alias, cancel);
                },
                refreshTree);
        });
        detachAct->setObjectName(QStringLiteral("contextDuckDbDetach"));
        detachAct->setEnabled(idle && connected);
    } else if (kind == QLatin1String("connection") && connected) {
        menu.addSeparator();
        auto *attachAct = menu.addAction(quesail::trText(QStringLiteral("挂载外部库 (ATTACH)")), parent,
                                         [parent, profile, refreshTree] {
            openAttachDuckDbDialog(parent, profile, refreshTree);
        });
        attachAct->setObjectName(QStringLiteral("contextDuckDbAttach"));
        attachAct->setEnabled(idle && !readOnly);
    }
}

void openDuckDbDropFileDialog(
    QWidget *parent,
    const quesail::ConnectionProfile &profile,
    const quesail::CatalogNode &targetNode,
    const QStringList &filePaths,
    const std::function<void()> &refreshTree) {
    if (filePaths.isEmpty() || profile.driver != quesail::DatabaseKind::DuckDb)
        return;
    const QString schema = targetNode.schema.trimmed().isEmpty()
        ? QStringLiteral("main")
        : targetNode.schema.trimmed();

    QDialog dialog(parent);
    dialog.setWindowTitle(quesail::trText(QStringLiteral("导入数据文件或创建外部视图")));
    dialog.setMinimumWidth(460);
    auto *root = new QVBoxLayout(&dialog);
    auto *desc = new QLabel(
        filePaths.size() == 1
            ? quesail::trText(QStringLiteral("目标 Schema：%1\n文件：%2")).arg(schema, QFileInfo(filePaths.at(0)).fileName())
            : quesail::trText(QStringLiteral("目标 Schema：%1\n已拖入 %2 个数据文件")).arg(schema).arg(int(filePaths.size())),
        &dialog);
    desc->setWordWrap(true);
    root->addWidget(desc);

    auto *form = new QFormLayout();
    auto *modeSelect = new quesail::ui::Select(&dialog);
    modeSelect->addItem(quesail::trText(QStringLiteral("导入建表")), 0);
    modeSelect->addItem(quesail::trText(QStringLiteral("创建外部视图")), 1);
    auto *nameEdit = new quesail::ui::TextInput(&dialog);
    if (filePaths.size() == 1) {
        nameEdit->setText(quesail::suggestDuckDbObjectNameFromFile(filePaths.at(0)));
    } else {
        nameEdit->setPlaceholderText(quesail::trText(QStringLiteral("多文件将自动按文件名生成对象名")));
        nameEdit->setEnabled(false);
    }
    auto *replaceCheck = new quesail::ui::CheckBox(quesail::trText(QStringLiteral("覆盖同名对象")), &dialog);
    replaceCheck->setChecked(true);
    form->addRow(quesail::trText(QStringLiteral("操作方式")), modeSelect);
    form->addRow(quesail::trText(QStringLiteral("对象名称")), nameEdit);
    form->addRow(QString(), replaceCheck);
    root->addLayout(form);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    root->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    if (dialog.exec() != QDialog::Accepted)
        return;

    const bool asView = modeSelect->currentData().toInt() == 1;
    const QString singleName = nameEdit->text().trimmed();
    const bool replace = replaceCheck->isChecked();
    const QString title = asView
        ? quesail::trText(QStringLiteral("创建外部视图"))
        : quesail::trText(QStringLiteral("导入建表"));
    runDuckDbAsyncAction(
        parent,
        title,
        [profile, schema, filePaths, asView, singleName, replace](const quesail::Cancellation &cancel) {
            QStringList okLines;
            for (int i = 0; i < int(filePaths.size()); ++i) {
                const QString path = filePaths.at(i);
                const QString objName = (filePaths.size() == 1 && !singleName.isEmpty())
                    ? singleName
                    : quesail::suggestDuckDbObjectNameFromFile(path);
                const quesail::DuckDbOpResult r = asView
                    ? quesail::createDuckDbExternalViewFromFile(profile, schema, objName, path, replace, cancel)
                    : quesail::importFileIntoDuckDbTable(profile, schema, objName, path, replace, cancel);
                if (!r.ok)
                    return r;
                okLines << r.summary;
            }
            quesail::DuckDbOpResult out;
            out.ok = true;
            out.summary = okLines.join(QLatin1Char('\n'));
            return out;
        },
        refreshTree);
}
