#include "main_window.hpp"
#include "quesail/i18n.hpp"

#include "database_action_form.hpp"
#include "export_paths.hpp"
#include "message_dialog.hpp"
#include "metadata_controller.hpp"
#include "navigation_file_drop.hpp"
#include "navigation_pane.hpp"
#include "query_snippet_controller.hpp"
#include "quesail/ui_theme.hpp"
#include "result_grid.hpp"
#include "task_center.hpp"
#include "task_origin_snapshots.hpp"
#include "quesail/sql_file_task.hpp"

#include <QDragEnterEvent>
#include <QDragLeaveEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QHeaderView>
#include <QLocale>
#include <QPainter>
#include <QPen>
#include <QProgressBar>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QTextCursor>
#include <QTimer>

#include <algorithm>
#include <array>
#include <functional>

namespace {
using namespace quesail;
using namespace quesail::ui;
using Icon = QuickActionIcon;

QString selectedName(const QComboBox& combo) {
    if (combo.currentIndex() >= 0 && combo.currentText() == combo.itemText(combo.currentIndex()))
        return combo.currentData().toString();
    return combo.currentText().trimmed();
}

void fillNames(Select& combo, const QString& placeholder, QStringList names, const QString& selected,
               bool showSelected) {
    const QSignalBlocker block(&combo);
    combo.clear();
    combo.addItem(placeholder, QString{});
    if (showSelected) names << selected;
    names.removeAll(QString{});
    names.removeDuplicates();
    names.sort(Qt::CaseInsensitive);
    for (const auto& name : names) combo.addItem(name, name);
    if (!showSelected && !selected.isEmpty()) {
        combo.setCurrentIndex(-1);
        combo.setEditText(selected);
    } else {
        combo.setCurrentIndex(qMax(0, combo.findData(selected)));
    }
}

bool canSelectDatabase(DatabaseKind driver) {
    return !isFileDatabase(driver) && !usesSchemaAtConnection(driver) && !isManualJdbc(driver) &&
           driver != DatabaseKind::Firebird && driver != DatabaseKind::IoTDb;
}

bool canSelectSchema(const ConnectionProfile& profile) {
    const auto driver = profile.driver;
    return !profile.http.enabled && !isInterSystems(driver) && !isSpanner(driver) &&
        (usesPostgresCompatibleSql(driver) || usesSchemaAtConnection(driver) || isTrinoFamily(driver) || driver == DatabaseKind::DuckDb);
}

PushButton* iconButton(const QString& label, const char* name, Icon icon, QWidget* parent) {
    auto* button = new PushButton(label, parent);
    button->setObjectName(name);
    button->setIcon(quickActionIcon(icon, false));
    return button;
}

constexpr int kFileCharsetSampleBytes = 64 * 1024;
constexpr int kRoleFilePath = Qt::UserRole;
constexpr int kRoleHasBom = Qt::UserRole + 1;
constexpr int kRoleBomEncoding = Qt::UserRole + 2;
constexpr int kRoleValidUtf8 = Qt::UserRole + 3;

struct DetectedFileCharset {
    bool hasBom = false;
    bool validUtf8 = true;
    ScriptEncoding bomEncoding = ScriptEncoding::Utf8;
};

bool isValidUtf8Sample(const QByteArray& bytes, bool truncated) {
    const auto* data = reinterpret_cast<const unsigned char*>(bytes.constData());
    const int n = bytes.size();
    int i = 0;
    while (i < n) {
        const unsigned char b0 = data[i];
        if (b0 == 0x00)
            return false;
        if (b0 < 0x80) {
            ++i;
            continue;
        }
        int seqLen = 0;
        if ((b0 & 0xE0) == 0xC0) seqLen = 2;
        else if ((b0 & 0xF0) == 0xE0) seqLen = 3;
        else if ((b0 & 0xF8) == 0xF0) seqLen = 4;
        else return false;
        if (i + seqLen > n) {
            if (truncated) {
                for (int k = i + 1; k < n; ++k)
                    if ((data[k] & 0xC0) != 0x80) return false;
                return true;
            }
            return false;
        }
        for (int k = 1; k < seqLen; ++k)
            if ((data[i + k] & 0xC0) != 0x80) return false;
        if (seqLen == 2) {
            if (b0 < 0xC2) return false;
        } else if (seqLen == 3) {
            const unsigned char b1 = data[i + 1];
            if (b0 == 0xE0 && b1 < 0xA0) return false;
            if (b0 == 0xED && b1 >= 0xA0) return false;
        } else {
            const unsigned char b1 = data[i + 1];
            if (b0 == 0xF0 && b1 < 0x90) return false;
            if (b0 > 0xF4 || (b0 == 0xF4 && b1 >= 0x90)) return false;
        }
        i += seqLen;
    }
    return true;
}

DetectedFileCharset detectFileCharset(const QString& path) {
    DetectedFileCharset result;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return result;
    const QByteArray sample = file.read(kFileCharsetSampleBytes);
    const bool truncated = file.size() > kFileCharsetSampleBytes;
    if (sample.startsWith(QByteArray("\xef\xbb\xbf", 3))) {
        result.hasBom = true;
        result.bomEncoding = ScriptEncoding::Utf8Bom;
        return result;
    }
    if (sample.startsWith(QByteArray("\xff\xfe", 2))) {
        result.hasBom = true;
        result.bomEncoding = ScriptEncoding::Utf16LE;
        return result;
    }
    if (sample.startsWith(QByteArray("\xfe\xff", 2))) {
        result.hasBom = true;
        result.bomEncoding = ScriptEncoding::Utf16BE;
        return result;
    }
    result.validUtf8 = isValidUtf8Sample(sample, truncated);
    return result;
}

QString scriptEncodingDisplayName(ScriptEncoding enc) {
    switch (enc) {
    case ScriptEncoding::Utf8: return QStringLiteral("UTF-8");
    case ScriptEncoding::Utf8Bom: return QStringLiteral("UTF-8 (BOM)");
    case ScriptEncoding::Utf16LE: return QStringLiteral("UTF-16 LE");
    case ScriptEncoding::Utf16BE: return QStringLiteral("UTF-16 BE");
    case ScriptEncoding::Gb18030: return QStringLiteral("GB18030");
    }
    return QStringLiteral("UTF-8");
}

QString formatFileCharsetCell(const DetectedFileCharset& detected,
                              std::optional<ScriptEncoding> overrideEncoding,
                              QString* tooltipOut = nullptr) {
    if (tooltipOut)
        tooltipOut->clear();
    if (detected.hasBom)
        return scriptEncodingDisplayName(detected.bomEncoding);
    if (overrideEncoding)
        return scriptEncodingDisplayName(*overrideEncoding);
    if (detected.validUtf8)
        return QStringLiteral("UTF-8");
    if (tooltipOut)
        *tooltipOut = quesail::trText(QStringLiteral("未检测到 BOM 且非有效 UTF-8，请在下方“文件编码”中选择 GB18030 等编码"));
    return quesail::trText(QStringLiteral("非 UTF-8"));
}

class SqlFileTableWidget final : public QTableWidget {
public:
    explicit SqlFileTableWidget(QWidget* parent = nullptr) : QTableWidget(0, 4, parent) {
        setObjectName(QStringLiteral("sqlTaskFiles"));
        setAccessibleName(quesail::trText(QStringLiteral("待执行的 SQL 文件")));
        setHorizontalHeaderLabels({
            quesail::trText(QStringLiteral("文件名")),
            quesail::trText(QStringLiteral("大小")),
            quesail::trText(QStringLiteral("字符集")),
            quesail::trText(QStringLiteral("路径")),
        });
        setSelectionBehavior(QAbstractItemView::SelectRows);
        setSelectionMode(QAbstractItemView::ExtendedSelection);
        setEditTriggers(QAbstractItemView::NoEditTriggers);
        setAlternatingRowColors(true);
        setTextElideMode(Qt::ElideMiddle);
        setDragEnabled(true);
        setAcceptDrops(true);
        setDropIndicatorShown(true);
        setDragDropOverwriteMode(false);
        setDragDropMode(QAbstractItemView::DragDrop);
        setDefaultDropAction(Qt::MoveAction);
        verticalHeader()->hide();
        verticalHeader()->setDefaultSectionSize(28);
        auto* header = horizontalHeader();
        header->setHighlightSections(false);
        header->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        header->setStretchLastSection(true);
        setMinimumHeight(110);
    }

    std::function<void(const QStringList&)> onExternalFilesDropped;

protected:
    void dragEnterEvent(QDragEnterEvent* event) override {
        if (event->source() != this) {
            if (!quesail::ui::extractDroppedLocalFiles(event->mimeData()).isEmpty()) {
                externalDropActive_ = true;
                viewport()->update();
                event->setDropAction(Qt::CopyAction);
                event->accept();
                return;
            }
            event->ignore();
            return;
        }
        QTableWidget::dragEnterEvent(event);
    }

    void dragMoveEvent(QDragMoveEvent* event) override {
        if (event->source() != this) {
            if (!quesail::ui::extractDroppedLocalFiles(event->mimeData()).isEmpty()) {
                if (!externalDropActive_) {
                    externalDropActive_ = true;
                    viewport()->update();
                }
                event->setDropAction(Qt::CopyAction);
                event->accept();
                return;
            }
            event->ignore();
            return;
        }
        QTableWidget::dragMoveEvent(event);
    }

    void dragLeaveEvent(QDragLeaveEvent* event) override {
        if (externalDropActive_) {
            externalDropActive_ = false;
            viewport()->update();
        }
        QTableWidget::dragLeaveEvent(event);
    }

    void dropEvent(QDropEvent* event) override {
        if (event->source() != this) {
            externalDropActive_ = false;
            viewport()->update();
            const QStringList dropped = quesail::ui::extractDroppedLocalFiles(event->mimeData());
            if (dropped.isEmpty()) {
                event->ignore();
                return;
            }
            if (onExternalFilesDropped)
                onExternalFilesDropped(dropped);
            event->setDropAction(Qt::CopyAction);
            event->accept();
            return;
        }
        auto* sel = selectionModel();
        if (!sel) {
            event->ignore();
            return;
        }
        QList<int> srcRows;
        for (const auto& idx : sel->selectedRows())
            srcRows.append(idx.row());
        if (srcRows.isEmpty()) {
            event->ignore();
            return;
        }
        std::sort(srcRows.begin(), srcRows.end());
        srcRows.erase(std::unique(srcRows.begin(), srcRows.end()), srcRows.end());

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        const QPoint dropPos = event->position().toPoint();
#else
        const QPoint dropPos = event->pos();
#endif
        const QModelIndex targetIdx = indexAt(dropPos);
        int destRow = targetIdx.isValid() ? targetIdx.row() : rowCount();
        if (targetIdx.isValid() && dropIndicatorPosition() == QAbstractItemView::BelowItem)
            ++destRow;

        QVector<std::array<QTableWidgetItem*, 4>> moved;
        moved.reserve(srcRows.size());
        for (int r : srcRows) {
            std::array<QTableWidgetItem*, 4> cells{};
            for (int c = 0; c < 4; ++c)
                cells[std::size_t(c)] = takeItem(r, c);
            moved.append(cells);
        }
        for (int i = srcRows.size() - 1; i >= 0; --i) {
            const int r = srcRows.at(i);
            removeRow(r);
            if (r < destRow)
                --destRow;
        }
        destRow = qBound(0, destRow, rowCount());
        clearSelection();
        for (int i = 0; i < moved.size(); ++i) {
            const int insertAt = destRow + i;
            insertRow(insertAt);
            for (int c = 0; c < 4; ++c)
                setItem(insertAt, c, moved.at(i)[std::size_t(c)]);
        }
        for (int i = 0; i < moved.size(); ++i)
            sel->select(model()->index(destRow + i, 0), QItemSelectionModel::Select | QItemSelectionModel::Rows);
        event->accept();
    }

    void paintEvent(QPaintEvent* event) override {
        QTableWidget::paintEvent(event);
        if (!externalDropActive_)
            return;
        QPainter painter(viewport());
        QColor accent(quesail::activeThemeSpec().colors.accent);
        painter.setPen(QPen(accent, 2));
        accent.setAlpha(30);
        painter.setBrush(accent);
        painter.drawRect(viewport()->rect().adjusted(1, 1, -2, -2));
    }

private:
    bool externalDropActive_ = false;
};

class SqlFileDropDialog final : public Dialog {
public:
    explicit SqlFileDropDialog(QWidget* parent = nullptr) : Dialog(parent) {
        setAcceptDrops(true);
    }

    std::function<void(const QStringList&)> onExternalFilesDropped;

protected:
    void dragEnterEvent(QDragEnterEvent* event) override {
        if (!quesail::ui::extractDroppedLocalFiles(event->mimeData()).isEmpty()) {
            event->setDropAction(Qt::CopyAction);
            event->accept();
            return;
        }
        Dialog::dragEnterEvent(event);
    }

    void dragMoveEvent(QDragMoveEvent* event) override {
        if (!quesail::ui::extractDroppedLocalFiles(event->mimeData()).isEmpty()) {
            event->setDropAction(Qt::CopyAction);
            event->accept();
            return;
        }
        Dialog::dragMoveEvent(event);
    }

    void dropEvent(QDropEvent* event) override {
        const QStringList dropped = quesail::ui::extractDroppedLocalFiles(event->mimeData());
        if (!dropped.isEmpty()) {
            if (onExternalFilesDropped)
                onExternalFilesDropped(dropped);
            event->setDropAction(Qt::CopyAction);
            event->accept();
            return;
        }
        Dialog::dropEvent(event);
    }
};

class SqlFileProgressDialog final : public Dialog {
public:
    SqlFileProgressDialog(QWidget* owner, const QString& scope, const QStringList& files)
        : Dialog(owner) {
        namespace appearance = databaseActionForm;
        setObjectName("sqlFileProgressDialog");
        setWindowTitle("执行 SQL 文件");
        setWindowModality(Qt::NonModal);
        setProperty("databaseAction", true);
        auto* layout = appearance::layout(*this, "执行进度", scope, "terminal");
        auto* result = appearance::panel(layout, "databaseActionPanel", 1);
        auto* progressRow = new QHBoxLayout;
        progressRow->setSpacing(10);
        progress_ = new QProgressBar(this);
        progress_->setObjectName("sqlFileTaskProgress");
        progressRow->addWidget(progress_, 1);
        elapsedLabel_ = new QLabel(quesail::trText(QStringLiteral("已耗时 %1")).arg(formatElapsedDuration(0, true)), this);
        elapsedLabel_->setObjectName(QStringLiteral("sqlFileTaskElapsed"));
        elapsedLabel_->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        progressRow->addWidget(elapsedLabel_);
        result->addLayout(progressRow);
        elapsedTimer_ = new QTimer(this);
        elapsedTimer_->setInterval(1000);
        connect(elapsedTimer_, &QTimer::timeout, this, [this] { updateElapsedLabel(); });
        detail_ = new QPlainTextEdit(this);
        detail_->setObjectName("sqlFileTaskDetails");
        detail_->setReadOnly(true);
        detail_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        detail_->setPlainText(files.join('\n'));
        result->addWidget(detail_, 1);

        auto* footer = new QHBoxLayout;
        back = iconButton("上一步", "backToSqlTaskFiles", Icon::Previous, this);
        back->setToolTip("返回文件选择，已提交的任务继续执行");
        footer->addWidget(back);
        status_ = new quesail::ui::SingleLineStatusLabel(this);
        footer->addWidget(status_, 1);
        error_ = new quesail::ui::SingleLineStatusLabel(this);
        error_->setObjectName(QStringLiteral("databaseActionWarningText"));
        error_->hide();
        footer->addWidget(error_, 1);
        stop = iconButton("停止执行", "stopSqlFileTask", Icon::Stop, this);
        exportFailed_ = iconButton("导出失败 SQL", "exportFailedSqlTask", Icon::Save, this);
        exportFailed_->hide();
        exportLog_ = iconButton("导出执行日志", "exportSqlTaskLog", Icon::Save, this);
        exportLog_->hide();
        close_ = iconButton("后台运行", "hideSqlFileTask", Icon::Tasks, this);
        footer->addWidget(stop);
        footer->addWidget(exportFailed_);
        footer->addWidget(exportLog_);
        footer->addWidget(close_);
        layout->addLayout(footer);
        connect(close_, &QPushButton::clicked, this, &QDialog::close);
        connect(exportFailed_, &QPushButton::clicked, this, [this] {
            if (failedSqlExport_.isEmpty()) return;
            const auto path = QFileDialog::getSaveFileName(this, QStringLiteral("导出失败 SQL"),
                quesail::ui::defaultSaveFilePath(this, QStringLiteral("failed-statements.sql")),
                QStringLiteral("SQL 文件 (*.sql);;所有文件 (*)"));
            if (path.isEmpty()) return;
            QSaveFile file(path);
            const auto bytes = failedSqlExport_.toUtf8();
            if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
                MessageDialog::warning(this, QStringLiteral("导出失败 SQL"), file.errorString());
        });
        connect(exportLog_, &QPushButton::clicked, this, [this] {
            const auto path = QFileDialog::getSaveFileName(this, QStringLiteral("导出执行日志"),
                quesail::ui::defaultSaveFilePath(this, QStringLiteral("sql-execution-log.txt")),
                QStringLiteral("文本文件 (*.txt);;所有文件 (*)"));
            if (path.isEmpty()) return;
            QFile file(path);
            if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                MessageDialog::warning(this, QStringLiteral("导出执行日志"), file.errorString());
                return;
            }
            QString text = detail_->toPlainText();
            if (!status_->text().isEmpty())
                text.prepend(status_->text() + QLatin1Char('\n'));
            file.write(text.toUtf8());
        });
    }

    void setFailedSqlExport(QString sql) {
        failedSqlExport_ = std::move(sql);
        if (exportFailed_)
            exportFailed_->setVisible(finished_ && !failedSqlExport_.isEmpty());
    }

    void update(const TaskInfo& task) {
        const auto& current = task.progress;
        const bool active = task.active();
        active_ = active;
        finished_ = !active;
        submittedAt_ = task.submittedAt;
        finishedAt_ = task.finishedAt;
        updateElapsedLabel();
        if (active) {
            if (!elapsedTimer_->isActive())
                elapsedTimer_->start();
        } else {
            elapsedTimer_->stop();
        }
        const bool known = current.total > 0;
        progress_->setRange(0, !known && active ? 0 : 100);
        if (!active || known)
            progress_->setValue(task.state == TaskState::Succeeded ? 100 :
                known ? int(std::clamp(qint64(100) * current.done / current.total, qint64(0), qint64(100))) : 0);
        stop->setEnabled(active && task.state != TaskState::Cancelling);
        if (active) {
            status_->setText(task.state == TaskState::Cancelling ? "正在停止…" : current.phase.isEmpty() ? "等待执行" : current.phase);
            close_->setText(quesail::trText(QStringLiteral("后台运行")));
            close_->setIcon(quickActionIcon(Icon::Tasks, false));
            exportFailed_->hide();
            exportLog_->hide();
            return;
        }
        stop->hide();
        exportFailed_->setVisible(!failedSqlExport_.isEmpty());
        exportLog_->show();
        close_->setText("关闭");
        close_->setIcon(quickActionIcon(Icon::Close, false));
        status_->setText(task.state == TaskState::Succeeded ? "执行完成" : "已停止");
        status_->setVisible(task.state != TaskState::Failed);
        error_->setText("执行失败");
        error_->setVisible(task.state == TaskState::Failed);
        detail_->setPlainText(task.detail);
        if (!task.error.isEmpty()) {
            QTextCursor error(detail_->document());
            error.movePosition(QTextCursor::End);
            if (!task.detail.isEmpty()) error.insertText("\n\n");
            QTextCharFormat format;
            format.setForeground(QColor("#8d3331"));
            error.insertText(task.error, format);
        }
        detail_->moveCursor(QTextCursor::Start);
    }

    PushButton* back;
    PushButton* stop;

private:
    void updateElapsedLabel() {
        if (!elapsedLabel_)
            return;
        const qint64 elapsedMs = active_
            ? (submittedAt_.isValid() ? qMax<qint64>(0, submittedAt_.msecsTo(QDateTime::currentDateTime())) : 0)
            : ((submittedAt_.isValid() && finishedAt_.isValid()) ? qMax<qint64>(0, submittedAt_.msecsTo(finishedAt_)) : 0);
        elapsedLabel_->setText(
            active_
                ? quesail::trText(QStringLiteral("已耗时 %1")).arg(formatElapsedDuration(elapsedMs, true))
                : quesail::trText(QStringLiteral("耗时 %1")).arg(formatElapsedDuration(elapsedMs, false)));
    }

    QProgressBar* progress_;
    QLabel* elapsedLabel_ = nullptr;
    QTimer* elapsedTimer_ = nullptr;
    QDateTime submittedAt_;
    QDateTime finishedAt_;
    bool active_ = false;
    QPlainTextEdit* detail_;
    QLabel* status_;
    QLabel* error_;
    PushButton* exportFailed_;
    PushButton* exportLog_;
    PushButton* close_;
    QString failedSqlExport_;
    bool finished_ = false;
};
}

void MainWindow::runDatabaseSqlFile(const QString& id, const quesail::CatalogNode& node) {
    runDatabaseSqlFileWithSnapshot(id, node, nullptr);
}

void MainWindow::runDatabaseSqlFileWithSnapshot(const QString& id, const quesail::CatalogNode& node, const void* rawSnapshot) {
    const auto* restoreSnapshot = static_cast<const quesail::ui::SqlFileTaskSnapshot*>(rawSnapshot);
    namespace appearance = quesail::ui::databaseActionForm;
    auto* dialog = new SqlFileDropDialog(this);
    dialog->setObjectName("sqlFileTaskDialog");
    dialog->setProperty("databaseAction", true);
    dialog->setWindowTitle("执行 SQL 文件");
    dialog->setWindowModality(Qt::NonModal);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->resize(790, 635);
    auto* layout = appearance::layout(*dialog, "执行 SQL 文件", {}, "file-code");

    auto* filePanel = appearance::panel(layout, "databaseActionPanel", 1);
    auto* fileHeader = new QHBoxLayout;
    fileHeader->addWidget(connectionForm::iconHeading("folder-open", "SQL 文件", "databaseActionSection"), 1);
    auto* browse = iconButton("添加文件", "browseSqlTaskFiles", Icon::Open, dialog);
    auto* remove = iconButton("移除", "removeSqlTaskFile", Icon::Remove, dialog);
    fileHeader->addWidget(remove);
    fileHeader->addWidget(browse);
    filePanel->addLayout(fileHeader);
    auto* files = new SqlFileTableWidget(dialog);
    filePanel->addWidget(files);
    auto* encodingRow = new QHBoxLayout;
    encodingRow->addWidget(new QLabel("文件编码", dialog));
    auto* encoding = new Select(dialog);
    encoding->setObjectName("sqlTaskEncoding");
    encoding->setToolTip("有 BOM 时优先用 BOM 指定的编码。自动检测其余文件时使用 UTF-8。");
    encoding->addItem("自动检测");
    encoding->addItem("UTF-8", int(ScriptEncoding::Utf8));
    encoding->addItem("UTF-16 LE", int(ScriptEncoding::Utf16LE));
    encoding->addItem("UTF-16 BE", int(ScriptEncoding::Utf16BE));
    encoding->addItem("GB18030", int(ScriptEncoding::Gb18030));
    encodingRow->addWidget(encoding);
    auto* fileCaption = appearance::message("按列表顺序执行 · 支持流式大文件");
    encodingRow->addWidget(fileCaption, 1);
    filePanel->addLayout(encodingRow);

    auto* targetPanel = appearance::panel(layout);
    targetPanel->addWidget(connectionForm::iconHeading("database", "执行目标", "databaseActionSection"));
    auto* targets = new QHBoxLayout;
    targets->setSpacing(12);
    const auto selector = [&](const char* caption, const char* name) {
        auto* field = new QWidget(dialog);
        auto* column = new QVBoxLayout(field);
        column->setContentsMargins(0, 0, 0, 0);
        column->setSpacing(4);
        auto* combo = new Select(field);
        combo->setObjectName(name);
        combo->setAccessibleName(caption);
        combo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        column->addWidget(new QLabel(caption, field));
        column->addWidget(combo);
        targets->addWidget(field, 1);
        return combo;
    };
    auto* connection = selector("连接", "sqlTaskConnection");
    auto* database = selector("数据库", "sqlTaskDatabase");
    auto* schema = selector("Schema", "sqlTaskSchema");
    for (auto* combo : {database, schema}) {
        combo->setEditable(true);
        combo->setInsertPolicy(QComboBox::NoInsert);
    }
    targetPanel->addLayout(targets);
    auto* schemaHint = appearance::message({});
    targetPanel->addWidget(schemaHint);
    for (const auto& profile : profiles_)
        if (supportsSqlFileTasks(profile.driver))
            connection->addItem(connectionListIcon(profile.driver), profile.name, profile.id);

    auto* options = appearance::panel(layout);
    options->addWidget(connectionForm::iconHeading("sliders-horizontal", "执行选项", "databaseActionSection"));
    auto* optionGrid = new QGridLayout;
    const auto option = [&](const char* caption, const char* name, int index) {
        auto* box = new CheckBox(caption, dialog);
        box->setObjectName(name);
        optionGrid->addWidget(box, index / 2, index % 2);
        return box;
    };
    auto* transaction = option("使用事务", "sqlTaskTransaction", 0);
    transaction->setToolTip("出错或取消时回滚当前事务。数据库的隐式提交规则仍然生效。");
    auto* continueOnError = option("出错后继续", "sqlTaskContinue", 1);
    auto* expand = option("展开查询与片段引用", "sqlTaskReferences", 2);
    expand->setToolTip("展开当前数据库查询库中的 {{query: 名称}} 和 {{snippet: 名称}}。");
    auto* disableForeignKeys = option("临时关闭外键检查", "sqlTaskForeignKeys", 3);
    disableForeignKeys->setToolTip("仅对本次执行使用的独立会话生效。");
    auto* autoClose = option("成功后收起窗口", "sqlTaskAutoClose", 4);
    options->addLayout(optionGrid);

    auto* footer = new QHBoxLayout;
    auto* status = new quesail::ui::SingleLineStatusLabel(dialog);
    status->setObjectName(QStringLiteral("databaseActionWarningText"));
    footer->addWidget(status, 1);
    auto* close = iconButton("关闭", "closeSqlFileSetup", Icon::Close, dialog);
    auto* run = iconButton("执行", "executeSqlFiles", Icon::Run, dialog);
    run->setIcon(quickActionIcon(Icon::Run, false, Qt::white));
    run->setDefault(true);
    footer->addWidget(close);
    footer->addWidget(run);
    layout->addLayout(footer);

    const auto selectedProfile = [this, connection]() -> std::optional<ConnectionProfile> {
        const auto key = connection->currentData().toString();
        const auto found = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto& p) { return p.id == key; });
        if (found != profiles_.cend()) return *found;
        return {};
    };
    const auto fitFileColumns = [files] {
        quesail::ui::autoFitGridColumns(files, 360, 68, 200);
        if (files->rowCount() > 0) {
            const int nameColW = qMin(380, files->columnWidth(0) + 22);
            files->setColumnWidth(0, nameColW);
        }
    };
    const auto selectedEncodingOverride = [encoding]() -> std::optional<ScriptEncoding> {
        if (encoding->currentData().isValid())
            return ScriptEncoding(encoding->currentData().toInt());
        return std::nullopt;
    };
    const auto buildFileTooltip = [](const QString& path, const QString& size, const QString& charsetTip) {
        QString tip = QStringLiteral("<qt>") + path.toHtmlEscaped() + QStringLiteral("<br>") + size.toHtmlEscaped();
        if (!charsetTip.isEmpty())
            tip += QStringLiteral("<br>") + charsetTip.toHtmlEscaped();
        tip += QStringLiteral("</qt>");
        return tip;
    };
    const auto refreshCharsetColumn = [files, selectedEncodingOverride, buildFileTooltip, fitFileColumns] {
        const auto overrideEnc = selectedEncodingOverride();
        for (int row = 0; row < files->rowCount(); ++row) {
            auto* nameItem = files->item(row, 0);
            auto* sizeItem = files->item(row, 1);
            auto* charsetItem = files->item(row, 2);
            if (!nameItem || !charsetItem) continue;
            DetectedFileCharset detected;
            detected.hasBom = nameItem->data(kRoleHasBom).toBool();
            detected.bomEncoding = ScriptEncoding(nameItem->data(kRoleBomEncoding).toInt());
            detected.validUtf8 = nameItem->data(kRoleValidUtf8).toBool();
            QString charsetTip;
            charsetItem->setText(formatFileCharsetCell(detected, overrideEnc, &charsetTip));
            const QString tip = buildFileTooltip(nameItem->data(kRoleFilePath).toString(),
                                                 sizeItem ? sizeItem->text() : QString{}, charsetTip);
            for (int c = 0; c < 4; ++c)
                if (auto* cell = files->item(row, c)) cell->setToolTip(tip);
        }
        fitFileColumns();
    };
    const auto updateOptions = [=] {
        const auto profile = selectedProfile();
        const int count = files->rowCount();
        transaction->setEnabled(profile && supportsSqlFileTransaction(*profile));
        disableForeignKeys->setEnabled(profile && supportsSqlFileForeignKeys(*profile));
        continueOnError->setEnabled(!transaction->isEnabled() || !transaction->isChecked());
        run->setEnabled(profile && count > 0);
        remove->setEnabled(files->selectionModel() && !files->selectionModel()->selectedRows().isEmpty());
        fileCaption->setText(count ? quesail::trText(QString("已选 %1 个文件 · 可拖动调整执行顺序")).arg(count)
                                   : QString("支持流式执行大文件"));
    };
    const auto loadSchemas = [this, selectedProfile, database, schema, schemaHint](const QString& preferred) {
        const auto profile = selectedProfile();
        if (!profile) return;
        const bool enabled = canSelectSchema(*profile);
        schema->parentWidget()->setVisible(enabled);
        if (enabled) {
            const auto selected = canSelectDatabase(profile->driver) ? selectedName(*database) : QString{};
            const auto targetDb = selected.isEmpty() ? profile->database : selected;
            const bool schemasBelongToConnection = usesSchemaAtConnection(profile->driver) || profile->driver == DatabaseKind::DuckDb;
            QStringList names;
            for (const auto& catalog : navigation_->namespaces(profile->id))
                if (catalog.kind == "schema" && (catalog.database == targetDb || schemasBelongToConnection))
                    names << catalog.schema;
            fillNames(*schema, "默认 Schema", names, preferred, showNamespaceChoice(
                profile->driver, {"schema", preferred, schemasBelongToConnection ? QString{} : targetDb, preferred}));
        }
        const bool needsQualifier = !enabled && !preferred.isEmpty() && profile->driver != DatabaseKind::SQLite &&
                                    !isMySqlFamily(profile->driver);
        schemaHint->setText(needsQualifier ? quesail::trText(QString("此连接使用默认 Schema，访问 %1 请在 SQL 中限定对象名。"))
                                               .arg(preferred) : QString{});
        schemaHint->setVisible(needsQualifier);
    };
    const auto loadTarget = [this, selectedProfile, database, loadSchemas, updateOptions](const CatalogNode& initial) {
        const auto profile = selectedProfile();
        if (!profile) return;
        const bool chooseDatabase = canSelectDatabase(profile->driver);
        database->parentWidget()->setVisible(chooseDatabase);
        if (chooseDatabase) {
            auto names = queryDatabases_.value(profile->id);
            names << profile->database;
            for (const auto& catalog : navigation_->namespaces(profile->id))
                if (catalog.kind == "database") names << catalog.database;
            const auto suggested = initial.database.isEmpty() ? profile->database : initial.database;
            const auto showDatabase = [&](const QString& name) {
                return showNamespaceChoice(profile->driver, {"database", name, name});
            };
            names.erase(std::remove_if(names.begin(), names.end(),
                                       [&](const auto& name) { return !showDatabase(name); }), names.end());
            fillNames(*database, quesail::trText(QStringLiteral("连接默认数据库")), names, suggested, showDatabase(suggested));
        }
        const auto preferredSchema = isMySqlFamily(profile->driver) || profile->driver == DatabaseKind::SQLite ? QString{} : initial.schema;
        loadSchemas(preferredSchema);
        updateOptions();
    };

    const auto appendFilePaths = [=](const QStringList& paths) {
        status->clear();
        QSet<QString> present;
        for (int row = 0; row < files->rowCount(); ++row)
            if (auto* item = files->item(row, 0)) present.insert(item->data(kRoleFilePath).toString());
        const auto overrideEnc = selectedEncodingOverride();
        for (const auto& path : paths) {
            if (present.contains(path)) continue;
            if (files->rowCount() == maxSqlTaskFiles) {
                status->setText(quesail::trText(QString("一次最多执行 %1 个文件")).arg(maxSqlTaskFiles));
                break;
            }
            const QFileInfo file(path);
            const auto size = QLocale().formattedDataSize(file.size());
            const auto detected = detectFileCharset(path);
            QString charsetTip;
            const auto charsetText = formatFileCharsetCell(detected, overrideEnc, &charsetTip);
            const auto tip = buildFileTooltip(path, size, charsetTip);
            const int row = files->rowCount();
            files->insertRow(row);
            auto* nameItem = new QTableWidgetItem(quickActionIcon(Icon::Query, false), file.fileName());
            nameItem->setData(kRoleFilePath, path);
            nameItem->setData(kRoleHasBom, detected.hasBom);
            nameItem->setData(kRoleBomEncoding, int(detected.bomEncoding));
            nameItem->setData(kRoleValidUtf8, detected.validUtf8);
            auto* sizeItem = new QTableWidgetItem(size);
            sizeItem->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
            auto* charsetItem = new QTableWidgetItem(charsetText);
            auto* pathItem = new QTableWidgetItem(file.absolutePath());
            for (auto* cell : {nameItem, sizeItem, charsetItem, pathItem})
                cell->setToolTip(tip);
            files->setItem(row, 0, nameItem);
            files->setItem(row, 1, sizeItem);
            files->setItem(row, 2, charsetItem);
            files->setItem(row, 3, pathItem);
            present.insert(path);
        }
        fitFileColumns();
    };
    const auto handleDroppedFiles = [dialog, appendFilePaths](const QStringList& dropped) {
        appendFilePaths(dropped);
        dialog->raise();
        dialog->activateWindow();
    };
    dialog->onExternalFilesDropped = handleDroppedFiles;
    files->onExternalFilesDropped = handleDroppedFiles;
    connect(browse, &QPushButton::clicked, dialog, [=] {
        auto* picker = new QFileDialog(dialog, "选择 SQL 文件", quesail::ui::defaultOpenDirectory(dialog));
        picker->setObjectName("sqlTaskFilePicker");
        picker->setAttribute(Qt::WA_DeleteOnClose);
        picker->setFileMode(QFileDialog::ExistingFiles);
        picker->setNameFilters({"SQL 文件 (*.sql)", "所有文件 (*)"});
        browse->setEnabled(false);
        connect(picker, &QFileDialog::finished, browse, [browse] { browse->setEnabled(true); });
        connect(picker, &QFileDialog::filesSelected, dialog, appendFilePaths);
        picker->QDialog::open();
    });
    connect(remove, &QPushButton::clicked, dialog, [=] {
        if (auto* sel = files->selectionModel()) {
            QList<int> rows;
            for (const auto& idx : sel->selectedRows())
                rows.append(idx.row());
            std::sort(rows.begin(), rows.end(), std::greater<int>());
            for (int row : rows)
                files->removeRow(row);
        }
        status->clear();
        fitFileColumns();
    });
    connect(encoding, QOverload<int>::of(&QComboBox::currentIndexChanged), dialog, refreshCharsetColumn);
    connect(files, &QTableWidget::itemSelectionChanged, dialog, updateOptions);
    connect(files->model(), &QAbstractItemModel::rowsInserted, dialog, updateOptions);
    connect(files->model(), &QAbstractItemModel::rowsRemoved, dialog, updateOptions);
    connect(transaction, &QCheckBox::toggled, dialog, updateOptions);
    connect(connection, QOverload<int>::of(&QComboBox::currentIndexChanged), dialog, [=] { loadTarget({}); });
    connect(database, QOverload<int>::of(&QComboBox::activated), dialog, [=] { loadSchemas({}); });
    connect(database->lineEdit(), &QLineEdit::editingFinished, dialog, [=] {
        if (database->lineEdit()->isModified()) loadSchemas({});
    });
    connect(close, &QPushButton::clicked, dialog, &QDialog::close);
    connection->setCurrentIndex(connection->findData(id));
    loadTarget(node);
    if (restoreSnapshot) {
        const int encIdx = restoreSnapshot->encoding >= 0 ? encoding->findData(restoreSnapshot->encoding) : 0;
        if (encIdx >= 0) encoding->setCurrentIndex(encIdx);
        QStringList existing;
        int missing = 0;
        for (const auto& path : restoreSnapshot->files) {
            if (QFileInfo::exists(path)) existing << path;
            else ++missing;
        }
        if (!existing.isEmpty()) appendFilePaths(existing);
        updateOptions();
        if (transaction->isEnabled()) transaction->setChecked(restoreSnapshot->transaction);
        if (continueOnError->isEnabled()) continueOnError->setChecked(restoreSnapshot->continueOnError);
        expand->setChecked(restoreSnapshot->expandReferences);
        if (disableForeignKeys->isEnabled()) disableForeignKeys->setChecked(restoreSnapshot->disableForeignKeys);
        autoClose->setChecked(restoreSnapshot->autoClose);
        if (missing > 0)
            status->setText(quesail::trText(QStringLiteral("已跳过 %1 个不存在的 SQL 文件")).arg(missing));
    }
    fitFileColumns();
    updateOptions();

    const auto openProgressWindows = std::make_shared<int>(0);
    auto* owner = this;
    connect(run, &QPushButton::clicked, dialog, [=] {
        const auto selected = selectedProfile();
        if (!selected || !files->rowCount()) return;
        CatalogNode target;
        if (canSelectDatabase(selected->driver)) target.database = selectedName(*database);
        if (canSelectSchema(*selected)) target.schema = selectedName(*schema);
        const auto key = selected->id;
        const auto databaseName = target.database.isEmpty() ? selected->database : target.database;
        const auto databaseLabel = isFileDatabase(selected->driver) ? QFileInfo(databaseName).fileName() : databaseName;
        const auto scope = QStringList{selected->name, databaseLabel, target.schema}.filter(QRegularExpression(".+")).join(" / ");
        if (MessageDialog::question(dialog, "确认执行 SQL 文件",
                quesail::trText(QString("将在 %1 执行 %2 个 SQL 文件。SQL 可能修改或删除数据。")).arg(scope).arg(files->rowCount()),
                QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) return;
        const auto profile = owner->databaseToolProfile(key, target);
        if (!profile) return;
        SqlFileTask request;
        for (int row = 0; row < files->rowCount(); ++row)
            if (auto* item = files->item(row, 0)) request.files << item->data(kRoleFilePath).toString();
        request.schema = target.schema;
        request.statementLimit = owner->preferences_.sqlFileStatementLimit;
        if (encoding->currentData().isValid()) request.encoding = ScriptEncoding(encoding->currentData().toInt());
        request.transaction = transaction->isEnabled() && transaction->isChecked();
        request.continueOnError = continueOnError->isEnabled() && continueOnError->isChecked();
        request.disableForeignKeys = disableForeignKeys->isEnabled() && disableForeignKeys->isChecked();
        if (expand->isChecked()) {
            const auto store = quesail::localStorePath(owner->dataDirectory_);
            const auto databaseScope = profile->driver == DatabaseKind::SQLite ? QString{} : profile->database;
            request.expandReferences = [store, key, databaseScope](const QString& sql) {
                return expandStoredQuerySnippets(store, key, databaseScope, sql);
            };
        }
        QString resource = key + "/" + profile->database;
        if (isFileDatabase(profile->driver) && !profile->database.isEmpty() && profile->database != ":memory:") {
            const QFileInfo file(profile->database);
            const auto canonicalPath = file.canonicalFilePath();
            resource = canonicalPath.isEmpty() ? file.absoluteFilePath() : canonicalPath;
        }
        QString rejection;
        quesail::ui::SqlFileTaskSnapshot originSnap;
        originSnap.profileId = key;
        originSnap.database = target.database;
        originSnap.schema = target.schema;
        originSnap.files = request.files;
        originSnap.encoding = encoding->currentData().isValid() ? encoding->currentData().toInt() : -1;
        originSnap.transaction = request.transaction;
        originSnap.continueOnError = request.continueOnError;
        originSnap.expandReferences = expand->isChecked();
        originSnap.disableForeignKeys = request.disableForeignKeys;
        originSnap.autoClose = autoClose->isChecked();
        TaskSpec spec{"执行 SQL 文件", scope, resource, {}};
        spec.originKind = QString::fromLatin1(quesail::ui::kOriginSqlFile);
        spec.originPayloadJson = quesail::ui::serializeOriginPayload(quesail::ui::sqlFileSnapshotToJson(originSnap));
        const auto taskId = owner->tasks_->submit(std::move(spec), [profile = *profile, request](const TaskContext& task) {
            return executeSqlFileTask(profile, request, task);
        }, &rejection);
        if (taskId.isEmpty()) { status->setText(rejection); return; }

        auto* progress = new SqlFileProgressDialog(owner, scope, request.files);
        progress->setGeometry(dialog->geometry());
        const bool autoHide = autoClose->isChecked();
        ++*openProgressWindows;
        dialog->setAttribute(Qt::WA_DeleteOnClose, false);
        connect(progress, &QObject::destroyed, dialog, [dialog, openProgressWindows] {
            if (--*openProgressWindows) return;
            if (dialog->isVisible()) dialog->setAttribute(Qt::WA_DeleteOnClose);
            else dialog->deleteLater();
        });
        connect(progress->back, &QPushButton::clicked, dialog, [dialog, progress, browse] {
            dialog->move(progress->pos());
            progress->hide();
            dialog->show();
            dialog->raise();
            dialog->activateWindow();
            browse->setFocus();
        });
        connect(progress->stop, &QPushButton::clicked, progress, [owner, taskId] { owner->tasks_->cancel(taskId); });
        connect(owner->tasks_, &BackgroundTasks::changed, progress, [owner, progress, taskId, autoHide](const QString& changed) {
            if (changed != taskId) return;
            if (const auto* task = owner->tasks_->info(taskId)) {
                progress->update(*task);
                if (autoHide && task->state == TaskState::Succeeded) progress->hide();
            }
        });
        connect(owner->tasks_, &BackgroundTasks::finished, progress,
                [owner, progress, taskId, key, databaseName = profile->database](const QString& finished, const TaskResult& result) {
            if (finished != taskId) return;
            progress->setFailedSqlExport(result.failedSqlExport);
            if (result.payload.toBool()) owner->metadata_->invalidate(key, databaseName);
        });
        progress->update(*owner->tasks_->info(taskId));
        owner->taskCenter_->rememberDialog(taskId, *progress, true);
        status->clear();
        dialog->hide();
        progress->show();
    });
    dialog->show();
    dialog->raise();
    dialog->activateWindow();
    browse->setFocus();
}
