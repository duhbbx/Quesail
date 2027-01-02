// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "navigation_file_drop.hpp"

#include "components.hpp"
#include "import_wizard_dialog.hpp"
#include "tabular_new_table_wizard.hpp"
#include "quesail/file_open_routing.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sql_file_task.hpp"

#include <QApplication>
#include <QClipboard>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QLabel>
#include <QMimeData>
#include <QSet>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>

namespace quesail::ui {

QStringList extractDroppedLocalFiles(const QMimeData *mimeData) {
    if (!mimeData)
        return {};

    QStringList out;
    QSet<QString> seen;
    const auto appendIfRegularFile = [&](const QString &rawPath) {
        const QString cleaned = rawPath.trimmed();
        if (cleaned.isEmpty() || cleaned.contains(QChar::Null))
            return;
        const QFileInfo info(cleaned);
        if (!info.exists() || !info.isFile())
            return;
        const QString normalized = QDir::cleanPath(info.absoluteFilePath());
        if (!seen.contains(normalized)) {
            seen.insert(normalized);
            out.append(normalized);
        }
    };

    if (mimeData->hasUrls()) {
        const auto urls = mimeData->urls();
        for (int i = 0; i < int(urls.size()); ++i) {
            const QString resolved = quesail::resolveDroppedLocalFileUrl(urls.at(i));
            if (!resolved.isEmpty())
                appendIfRegularFile(resolved);
        }
    }

    if (out.isEmpty() && mimeData->hasText()) {
        const QStringList lines = mimeData->text().split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        for (int i = 0; i < int(lines.size()); ++i) {
            const QString line = lines.at(i).trimmed();
            if (line.isEmpty())
                continue;
            if (line.startsWith(QLatin1String("file://"), Qt::CaseInsensitive)) {
                const QString resolved = quesail::resolveDroppedLocalFileUrl(QUrl(line));
                if (!resolved.isEmpty())
                    appendIfRegularFile(resolved);
            } else if (QFileInfo(line).isAbsolute()) {
                appendIfRegularFile(line);
            }
        }
    }

    return out;
}

bool extractSupportedNavDropFiles(const QMimeData *mimeData, QStringList *outFiles) {
    const QStringList localFiles = extractDroppedLocalFiles(mimeData);
    QStringList supported;
    for (int i = 0; i < int(localFiles.size()); ++i) {
        const QString &path = localFiles.at(i);
        if (quesail::classifyNavDropFileKind(path) != quesail::NavDropFileKind::Unknown)
            supported.append(path);
    }

    if (supported.isEmpty())
        return false;
    if (outFiles)
        *outFiles = supported;
    return true;
}

bool handleNavTreeFileDrop(
    QWidget *parent,
    const QVector<ConnectionProfile> &profiles,
    const QString &profileId,
    const CatalogNode &node,
    const QStringList &files,
    bool execute,
    const std::function<void(const QString &, const CatalogNode &, const QStringList &)> &onRunSqlFiles,
    const std::function<void(const ConnectionProfile &, const CatalogNode &, const QStringList &)> &onDuckDbDrop) {
    if (profileId.isEmpty() || files.isEmpty())
        return false;
    const auto it = std::find_if(profiles.cbegin(), profiles.cend(),
                                 [&](const ConnectionProfile &p) { return p.id == profileId; });
    if (it == profiles.cend() || it->readOnly)
        return false;

    const ClassifiedNavDropFiles classified = quesail::classifyNavDroppedFiles(files);
    if (!classified.sqlFiles.isEmpty() && classified.tabularFiles.isEmpty()) {
        if (!quesail::supportsSqlFileTasks(it->driver) || !quesail::isRelationalDropTargetNodeKind(node.kind))
            return false;
        if (execute && onRunSqlFiles)
            onRunSqlFiles(profileId, node, classified.sqlFiles);
        return true;
    }

    if (!quesail::canAcceptNavFileDrop(it->driver, node, files))
        return false;
    if (execute) {
        if (it->driver == DatabaseKind::DuckDb && onDuckDbDrop)
            onDuckDbDrop(*it, node, files);
        else
            openRelationalDropFileDialog(parent, *it, node, files);
    }
    return true;
}

QString formatNavDropHint(const quesail::ClassifiedNavDropFiles &classified) {
    const int sqlCount = int(classified.sqlFiles.size());
    const int tabCount = int(classified.tabularFiles.size());
    const int badCount = int(classified.unsupportedFiles.size());

    if (sqlCount == 0 && tabCount == 0) {
        if (badCount > 0) {
            return quesail::trText(QStringLiteral("不支持的拖放文件类型（%1 个）")).arg(badCount);
        }
        return {};
    }

    QString hint;
    if (sqlCount > 0 && tabCount > 0) {
        hint = quesail::trText(QStringLiteral("释放以打开 %1 个 SQL 脚本并导入 %2 个数据文件"))
                   .arg(sqlCount)
                   .arg(tabCount);
    } else if (sqlCount > 0) {
        hint = quesail::trText(QStringLiteral("释放以在查询编辑器打开 %1 个 SQL 脚本")).arg(sqlCount);
    } else {
        hint = quesail::trText(QStringLiteral("释放以导入 %1 个数据文件")).arg(tabCount);
    }

    if (badCount > 0) {
        hint = quesail::trText(QStringLiteral("%1（已忽略 %2 个不支持文件）")).arg(hint).arg(badCount);
    }
    return hint;
}

void openRelationalDropFileDialog(QWidget *parent,
                                  const ConnectionProfile &profile,
                                  const CatalogNode &node,
                                  const QStringList &files) {
    const auto classified = quesail::classifyNavDroppedFiles(files);
    auto *dlg = new Dialog(parent);
    dlg->setAttribute(Qt::WA_DeleteOnClose, true);
    dlg->setObjectName(QStringLiteral("relationalDropPreviewDialog"));
    dlg->setWindowTitle(quesail::trText(QStringLiteral("拖放文件导入预览")));
    dlg->resize(680, 460);

    auto *root = new QVBoxLayout(dlg);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(10);

    const QString targetName = node.schema.isEmpty() ? node.database : node.schema;
    auto *summary = new QLabel(
        quesail::trText(QStringLiteral("目标：%1 · SQL 脚本 %2 个 · 数据文件 %3 个"))
            .arg(targetName.isEmpty() ? profile.name : targetName)
            .arg(int(classified.sqlFiles.size()))
            .arg(int(classified.tabularFiles.size())),
        dlg);
    applyRelativeFont(summary, 1, true);
    summary->setProperty("i18nSkip", true);
    root->addWidget(summary);

    QString preview;
    constexpr qint64 kMaxSqlBytes = 256 * 1024;
    for (int i = 0; i < int(classified.sqlFiles.size()); ++i) {
        const QString &path = classified.sqlFiles.at(i);
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) continue;
        const QByteArray raw = f.read(kMaxSqlBytes);
        preview += quesail::trText(QStringLiteral("-- SQL 文件: %1\n")).arg(QFileInfo(path).fileName());
        preview += QString::fromUtf8(raw);
        if (f.size() > kMaxSqlBytes)
            preview += QStringLiteral("\n-- ...\n");
        preview += QStringLiteral("\n\n");
    }
    for (int i = 0; i < int(classified.tabularFiles.size()); ++i) {
        const QString &path = classified.tabularFiles.at(i);
        const QFileInfo fi(path);
        const QString ext = fi.suffix().toLower();
        if (ext == QLatin1String("csv") || ext == QLatin1String("tsv")) {
            QFile f(path);
            if (f.open(QIODevice::ReadOnly)) {
                const QChar delim = (ext == QLatin1String("tsv")) ? QLatin1Char('\t') : QLatin1Char(',');
                const QStringList lines = QString::fromUtf8(f.read(64 * 1024)).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
                if (!lines.isEmpty()) {
                    const auto hdrCells = ImportWizardDialog::parseCsvLineWithQuotes(lines.at(0), delim);
                    QStringList headers;
                    for (int c = 0; c < int(hdrCells.size()); ++c) headers.append(hdrCells.at(c).text);
                    QList<QStringList> sampleRows;
                    for (int r = 1; r < int(lines.size()) && r <= 20; ++r) {
                        const auto cells = ImportWizardDialog::parseCsvLineWithQuotes(lines.at(r), delim);
                        QStringList row;
                        for (int c = 0; c < int(cells.size()); ++c) row.append(cells.at(c).text);
                        sampleRows.append(row);
                    }
                    const auto plan = ImportWizardDialog::planCsvNewTableImport(
                        profile.driver, node.schema, path, {}, headers, sampleRows);
                    if (plan.valid) {
                        preview += quesail::trText(QStringLiteral("-- 建议建表 DDL (%1)\n")).arg(fi.fileName());
                        preview += plan.createTableSql + QStringLiteral("\n\n");
                        continue;
                    }
                }
            }
        }
        preview += quesail::trText(QStringLiteral("-- 数据文件: %1（请使用表格右键“导入向导”继续配置映射）\n\n")).arg(fi.fileName());
    }

    auto *editor = new MultiLineInput(dlg);
    editor->setObjectName(QStringLiteral("relationalDropPreviewEditor"));
    editor->setReadOnly(true);
    editor->setProperty("i18nSkip", true);
    editor->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    editor->setPlainText(preview.trimmed());
    root->addWidget(editor, 1);

    auto *btns = new QHBoxLayout();
    if (!classified.tabularFiles.isEmpty()) {
        auto *newTableBtn = new PushButton(quesail::trText(QStringLiteral("新建表并导入")), dlg);
        newTableBtn->setObjectName(QStringLiteral("relationalDropNewTableImportBtn"));
        newTableBtn->setProperty("primary", true);
        const QString firstTabFile = classified.tabularFiles.front();
        QObject::connect(newTableBtn, &PushButton::clicked, dlg, [parent, profile, node, firstTabFile, dlg] {
            dlg->accept();
            auto *wizard = new TabularNewTableImportDialog(profile, node, firstTabFile, parent);
            wizard->setAttribute(Qt::WA_DeleteOnClose, true);
            wizard->show();
        });
        btns->addWidget(newTableBtn);
    }
    btns->addStretch(1);
    auto *copyBtn = new PushButton(quesail::trText(QStringLiteral("复制脚本")), dlg);
    copyBtn->setObjectName(QStringLiteral("relationalDropCopyBtn"));
    QObject::connect(copyBtn, &PushButton::clicked, dlg, [editor] {
        QApplication::clipboard()->setText(editor->toPlainText());
    });
    auto *closeBtn = new PushButton(quesail::trText(QStringLiteral("关闭")), dlg);
    QObject::connect(closeBtn, &PushButton::clicked, dlg, &QDialog::reject);
    btns->addWidget(copyBtn);
    btns->addWidget(closeBtn);
    root->addLayout(btns);
    dlg->show();
}

} // namespace quesail::ui
