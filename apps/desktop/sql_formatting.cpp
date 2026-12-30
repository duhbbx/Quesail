#include <QSettings>
#include "export_paths.hpp"
#include "quesail/operation_timing.hpp"
#include "quesail/local_store.hpp"
#include "sql_formatting.hpp"
#include "sql_formatting_internal.hpp"
#include "sql_format_profiles_ui.hpp"
#include "application_settings.hpp"
#include "quesail/sql/cst/editor.hpp"
#include "quesail/sql/cst/formatter.hpp"
#include "quesail/sql/compiler/formatter_v16.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include "components.hpp"
#include "preferences_widgets.hpp"
#include "editor.hpp"
#include "ui_i18n_filter.hpp"
#include <QApplication>
#include <QButtonGroup>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QLabel>
#include <QListWidget>
#include "message_dialog.hpp"
#include <QMenu>
#include <QPointer>
#include <QRunnable>
#include <QSaveFile>
#include <QScrollArea>
#include <QSemaphore>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStackedWidget>
#include "ai_model_dialog.hpp"
#include "agent_mcp_settings.hpp"
#include <QTextCursor>
#include <QTextDocument>
#include "quesail/sql/compiler/worker_stack.hpp"
#include <QThreadPool>
#include <QTimer>
#include <atomic>
#include <chrono>
#include <memory>
Q_DECLARE_METATYPE(quesail::sql::compiler::FormatResult)
namespace {
namespace sc = quesail::sql::compiler;
constexpr auto previewFormattingPath = "quesailSqlPreviewFormattingPath";
QSemaphore formatSlots(4);
QThreadPool &pool() {
  static QThreadPool p;
  static const bool init = [] {
    p.setMaxThreadCount(2);
    p.setStackSize(quesail::sql::compiler::workerStackBytes);
    p.setExpiryTimeout(10000);
    return true;
  }();
  Q_UNUSED(init);
  return p;
}
QByteArray readConfig(const QString &path) {
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly))
    throw std::runtime_error(file.errorString().toStdString());
  if (file.size() > 65536)
    throw std::runtime_error("配置文件超过 64 KiB");
  auto bytes = file.read(65537);
  if (bytes.size() > 65536 || file.error() != QFileDevice::NoError)
    throw std::runtime_error("无法完整读取格式配置");
  return bytes;
}
sc::FormatStyle styleFor(const QString &global, const QString &script, sc::Dialect dialect) {
  sc::LayeredFormatConfig cfg;
  if ((global.endsWith("settings.json") || global.endsWith(".sqlite"))) {
    const auto settings = loadApplicationSettings(global);
    cfg.base = settings.formatting;
    cfg.discoverProjectFile = settings.discoverProjectFormatConfig;
    for (auto it = settings.dialectFormatOverrides.begin();
         it != settings.dialectFormatOverrides.end(); ++it) {
      cfg.dialectOverrideConfigs[it.key().toStdString()] = it.value().toStdString();
    }
  } else if (QFileInfo::exists(global)) {
    const auto parsed = sc::parseFormatStyleConfig(readConfig(global).toStdString(), {}, /*strict=*/false);
    cfg.base = parsed.style;
    cfg.dialectOverrideConfigs = parsed.dialectOverrides;
  }
  return sc::resolveFormatStyle(dialect, cfg, script.toUtf8().toStdString());
}
class FormatTask final : public QObject, public QRunnable {
  Q_OBJECT
public:
  sc::Dialect dialect;
  sc::SqlExtension extension = sc::SqlExtension::None;
  sc::ServerVersionOptions versions;
  QString source, global, script;
  std::optional<sc::SourceRange> selectionByteRange;
  std::optional<sc::FormatStyle> style;
  bool editorDraft = false;
  std::shared_ptr<std::atomic_bool> cancel =
      std::make_shared<std::atomic_bool>(false);
  void run() override {
    const quesail::OperationTimer timing(quesail::TimedOperation::SqlFormat);
    sc::FormatResult result;
    try {
      auto options = sc::FormatOptions{};
      options.allowIncompleteParentheses = editorDraft; options.bestEffortOnSyntaxError = true;
      options.language.extension = extension;
      options.language.setServerVersions(versions);
      const auto deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(5);
      options.shouldStop = [flag = cancel, deadline] {
        return flag->load() || std::chrono::steady_clock::now() > deadline;
      };
      options.language.limits.sourceBytes = 1024 * 1024;
      const auto bytes = source.toUtf8();
      const std::string utf8Source = bytes.toStdString();
      const auto styleToUse = style ? *style : styleFor(global, script, dialect);
      if (selectionByteRange) {
        if (utf8Source.find(';') != std::string::npos) {
          const auto dirty = sc::formatDirtyStatementsOnly(
              dialect, utf8Source, {*selectionByteRange}, styleToUse, options);
          if (dirty.ok && dirty.formattedStatementCount > 0) {
            result.sql = dirty.sql;
          } else {
            result = quesail::sql::cst::formatSqlRangePreferred(
                dialect, utf8Source, *selectionByteRange, styleToUse, options);
          }
        } else {
          result = quesail::sql::cst::formatSqlRangePreferred(
              dialect, utf8Source, *selectionByteRange, styleToUse, options);
        }
      } else {
        result = quesail::sql::cst::formatSqlPreferred(
            dialect, utf8Source, styleToUse, options);
      }
    } catch (const std::exception &error) {
      result.diagnostics.push_back(
          {sc::DiagnosticCode::InvalidQueryShape, {}, error.what()});
    } catch (...) {
      result.diagnostics.push_back(
          {sc::DiagnosticCode::InvalidQueryShape, {}, quesail::trText(QStringLiteral("未知内部异常")).toStdString()});
    }
    emit completed(result);
    formatSlots.release();
  }
signals:
  void completed(const sc::FormatResult &);
};
QString resultError(const sc::FormatResult &r) {
  return r.diagnostics.empty()
             ? QString{}
             : QString::fromStdString(r.diagnostics.front().message).left(1024);
}
void registerResult() {
  static const int registered = qRegisterMetaType<sc::FormatResult>();
  Q_UNUSED(registered);
}
QString example(sc::Dialect dialect, int type) {
  if (type == 1)
    return "select t.id,t.name,case when t.score>=60 then '通过' else '待提高' "
           "end as result from students t left join classes c on "
           "c.id=t.class_id where t.active=1 and t.score>0 order by t.id;";
  if (type == 2) {
    QString options;
    if (dialect == sc::Dialect::OceanBase)
      options = " organization index default charset = utf8mb4 row_format = dynamic "
                "compression = 'zstd_1.3.8' replica_num = 1 block_size = 16384";
    else if (dialect == sc::Dialect::MySQL || dialect == sc::Dialect::MariaDB)
      options = " engine = InnoDB default charset = utf8mb4 row_format = dynamic comment = '学生成绩'";
    return "create table students(id integer primary key,name "
           "varchar(80),score decimal(6,2),constraint ck_score check(score>=0))" +
           options + ";insert into students(id,name,score) "
           "values(1,'示例',90),(2,'预览',80);update students set "
           "name='示例',score=95 where id=1;";
  }
  switch (dialect) {
  case sc::Dialect::MySQL:
  case sc::Dialect::MariaDB:
  case sc::Dialect::TiDB:
  case sc::Dialect::OceanBase:
    return "DELIMITER $$\nCREATE PROCEDURE calculate_score(IN score INT,OUT "
           "result INT) BEGIN DECLARE bonus INT DEFAULT 5; IF score>=60 THEN "
           "SET result=score+bonus; ELSE SET result=score; END IF; "
           "END$$\nDELIMITER ;";
  case sc::Dialect::Oracle:
    return "CREATE OR REPLACE FUNCTION calculate_score(score IN NUMBER) RETURN "
           "NUMBER AS result NUMBER; BEGIN IF score>=60 THEN result:=score+5; "
           "ELSE result:=score; END IF; RETURN result; END;\n/";
  case sc::Dialect::SQLServer:
    return "CREATE PROCEDURE calculate_score @score int AS BEGIN IF @score>=60 "
           "BEGIN SELECT @score+5 AS result; END ELSE BEGIN SELECT @score AS "
           "result; END; END;\nGO";
  case sc::Dialect::PostgreSQL:
    return "create function calculate_score(score int) returns int language "
           "plpgsql as $body$declare result int; begin if score>=60 then "
           "result:=score+5; else result:=score; end if; return result; "
           "end;$body$;";
  default:
    return "create trigger update_score after insert on students begin update "
           "totals set score=score+new.score where id=new.id; end;";
  }
}
} // namespace

void setSqlPreviewFormattingPath(QWidget &window, const QString &settingsPath) {
  window.setProperty(previewFormattingPath, settingsPath);
}

void SqlReadOnlyView::setFormatStyle(const sc::FormatStyle &style) {
  formatStyle_ = style;
  formattedSql_.clear();
  hasFormattedSql_ = false;
  ++formatContext_;
  if (displayMode_ == DdlDisplayMode::Formatted && !sourceSql_.isEmpty() && canFormat())
    formatSql();
}

void SqlReadOnlyView::setFormattingEnabled(bool enabled) {
  if (formattingEnabled_ == enabled)
    return;
  formattingEnabled_ = enabled;
  ++formatContext_;
  emit formatAvailabilityChanged();
}

bool SqlReadOnlyView::canFormat() const {
  return formattingEnabled_ && !formatting_ && (!sourceSql_.isEmpty() || !document()->isEmpty());
}

SqlReadOnlyView::DdlDisplayMode SqlReadOnlyView::defaultDisplayMode() {
  const QString raw = QSettings().value(QStringLiteral("sqlPreview/defaultDisplayMode"), QStringLiteral("raw")).toString();
  return raw == QLatin1String("formatted") ? DdlDisplayMode::Formatted : DdlDisplayMode::Raw;
}

void SqlReadOnlyView::setDefaultDisplayMode(DdlDisplayMode mode) {
  QSettings().setValue(QStringLiteral("sqlPreview/defaultDisplayMode"),
                       mode == DdlDisplayMode::Formatted ? QStringLiteral("formatted") : QStringLiteral("raw"));
}

void SqlReadOnlyView::setDisplayMode(DdlDisplayMode mode) {
  const bool changed = (displayMode_ != mode);
  displayMode_ = mode;
  if (mode == DdlDisplayMode::Raw) {
    ++formatContext_;
    formatting_ = false;
    emit formatAvailabilityChanged();
    if (toPlainText() != sourceSql_)
      setPlainText(sourceSql_);
    emit formatStatusChanged({});
  } else {
    if (hasFormattedSql_) {
      if (toPlainText() != formattedSql_)
        setPlainText(formattedSql_);
      emit formatStatusChanged({});
    } else if (canFormat()) {
      formatSql();
    }
  }
  if (changed)
    emit displayModeChanged(displayMode_);
}

QWidget *SqlReadOnlyView::withActions(bool showCopy) {
  using Icon = quesail::ui::QuickActionIcon;
  auto *panel = new QWidget(parentWidget());
  auto *layout = new QVBoxLayout(panel);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(0);
  auto *toolbar = new QHBoxLayout;
  quesail::ui::compactToolbarRow(toolbar);

  auto *modeGroup = new QButtonGroup(panel);
  modeGroup->setExclusive(true);

  auto *rawBtn = new quesail::ui::Button("原始", "sqlPreviewRawMode");
  rawBtn->setCheckable(true);
  rawBtn->setToolTip("显示未格式化的原始 SQL");
  modeGroup->addButton(rawBtn);
  toolbar->addWidget(rawBtn);
  connect(rawBtn, &QToolButton::clicked, this, [this] { setDisplayMode(DdlDisplayMode::Raw); });

  auto *format = new quesail::ui::Button("格式化", "formatSqlPreview", Icon::Format);
  format->setCheckable(true);
  format->setToolTip("按当前方言和格式设置格式化显示 SQL");
  modeGroup->addButton(format);
  toolbar->addWidget(format);
  connect(format, &QToolButton::clicked, this, [this] { setDisplayMode(DdlDisplayMode::Formatted); });

  auto *setDefaultBtn = new quesail::ui::Button("设为默认", "sqlPreviewSetDefaultMode");
  setDefaultBtn->setToolTip("将当前 DDL 显示方式设为新标签页的默认值");
  toolbar->addWidget(setDefaultBtn);

  auto *foldAllBtn = new quesail::ui::Button("全部折叠", "sqlPreviewFoldAll");
  auto *unfoldAllBtn = new quesail::ui::Button("全部展开", "sqlPreviewUnfoldAll");
  toolbar->addWidget(foldAllBtn);
  toolbar->addWidget(unfoldAllBtn);
  connect(foldAllBtn, &QToolButton::clicked, this, &SqlReadOnlyView::foldAll);
  connect(unfoldAllBtn, &QToolButton::clicked, this, &SqlReadOnlyView::unfoldAll);
  const auto updateFoldButtons = [this, foldAllBtn, unfoldAllBtn] {
    const bool hasText = !document()->isEmpty();
    foldAllBtn->setEnabled(hasText);
    unfoldAllBtn->setEnabled(hasText);
  };
  connect(this, &QPlainTextEdit::textChanged, foldAllBtn, updateFoldButtons);
  updateFoldButtons();

  if (showCopy) {
    auto *copy = new quesail::ui::Button("复制 SQL", "copySqlPreview", Icon::Copy);
    toolbar->addWidget(copy);
    connect(copy, &QToolButton::clicked, this, &SqlReadOnlyView::copySql);
    connect(this, &QPlainTextEdit::textChanged, copy,
            [this, copy] { copy->setEnabled(!document()->isEmpty()); });
    copy->setEnabled(!document()->isEmpty());
  }
  auto *status = new quesail::ui::SingleLineStatusLabel;
  status->setObjectName("sqlPreviewStatus");
  toolbar->addWidget(status, 1);
  connect(this, &SqlReadOnlyView::formatStatusChanged, status, &QLabel::setText);
  connect(this, &QPlainTextEdit::textChanged, status, &QLabel::clear);
  connect(setDefaultBtn, &QToolButton::clicked, this, [this, status] {
    setDefaultDisplayMode(displayMode_);
    autoFormatOnSource_ = (displayMode_ == DdlDisplayMode::Formatted);
    status->setText(quesail::trText(QStringLiteral("已将%1设为默认 DDL 显示方式"))
        .arg(quesail::trText(displayMode_ == DdlDisplayMode::Formatted ? QStringLiteral("格式化") : QStringLiteral("原始"))));
  });
  const auto syncModeButtons = [this, rawBtn, format] {
    const QSignalBlocker b1(rawBtn), b2(format);
    rawBtn->setChecked(displayMode_ == DdlDisplayMode::Raw);
    format->setChecked(displayMode_ == DdlDisplayMode::Formatted);
  };
  syncModeButtons();
  connect(this, &SqlReadOnlyView::displayModeChanged, rawBtn, [syncModeButtons](DdlDisplayMode) {
    syncModeButtons();
  });
  const auto updateFormat = [this, rawBtn, format] {
    rawBtn->setEnabled(!formatting_ && (!document()->isEmpty() || !sourceSql_.isEmpty()));
    format->setEnabled(canFormat());
  };
  connect(this, &SqlReadOnlyView::formatAvailabilityChanged, format, updateFormat);
  connect(this, &QPlainTextEdit::textChanged, format, updateFormat);
  updateFormat();
  layout->addLayout(toolbar);
  layout->addWidget(this, 1);
  return panel;
}

void SqlReadOnlyView::copySql() {
  if (!document()->isEmpty())
    QApplication::clipboard()->setText(toPlainText());
}

void SqlReadOnlyView::contextMenuEvent(QContextMenuEvent *event) {
  std::unique_ptr<QMenu> menu(createStandardContextMenu());
  quesail::ui::setTextMenuIcons(*menu);
  addFoldActions(*menu, *event);
  menu->addSeparator();
  auto *format = quesail::ui::addIconAction(*menu, quesail::ui::QuickActionIcon::Format, "格式化 SQL", this, &SqlReadOnlyView::formatSql);
  auto *copy = quesail::ui::addIconAction(*menu, quesail::ui::QuickActionIcon::Copy, "复制全部 SQL", this, &SqlReadOnlyView::copySql);
  format->setEnabled(canFormat());
  copy->setEnabled(!document()->isEmpty());
  menu->exec(event->globalPos());
}

void SqlReadOnlyView::formatSql() {
  if (!canFormat())
    return;
  const auto input = sourceSql_.isEmpty() ? toPlainText() : sourceSql_;
  if (input.isEmpty())
    return;
  if (input.toUtf8().size() > 1024 * 1024) {
    emit formatStatusChanged("预览格式化上限为 1 MiB");
    return;
  }
  if (!formatSlots.tryAcquire()) {
    emit formatStatusChanged("格式化任务较多，请稍后重试");
    return;
  }
  registerResult();
  const auto context = formatContext_;
  auto *task = new FormatTask;
  task->dialect = dialect_;
  task->extension = extension_;
  task->source = input;
  task->style = formatStyle_;
  for (auto *ancestor = this->parentWidget(); ancestor; ancestor = ancestor->parentWidget()) {
    const auto path = ancestor->property(previewFormattingPath);
    if (path.isValid()) {
      task->global = path.toString();
      break;
    }
  }
  const auto death = connect(this, &QObject::destroyed,
                             [flag = task->cancel] { flag->store(true); });
  formatting_ = true;
  emit formatAvailabilityChanged();
  emit formatStatusChanged("正在格式化…");
  connect(task, &FormatTask::completed, this, [this, context, death](const sc::FormatResult &result) {
    disconnect(death);
    formatting_ = false;
    emit formatAvailabilityChanged();
    if (formatContext_ != context) {
      emit formatStatusChanged({});
      return;
    }
    if (!result.ok()) {
      emit formatStatusChanged(quesail::trText(QStringLiteral("格式化失败：%1")).arg(resultError(result)));
      return;
    }
    const auto output = QString::fromStdString(result.sql);
    formattedSql_ = output;
    hasFormattedSql_ = true;
    const bool modeChanged = (displayMode_ != DdlDisplayMode::Formatted);
    displayMode_ = DdlDisplayMode::Formatted;
    if (output != toPlainText())
      setPlainText(output);
    emit formatStatusChanged({});
    if (modeChanged)
      emit displayModeChanged(displayMode_);
  }, Qt::QueuedConnection);
  pool().start(task);
}

void formatEditorAsync(SqlEditor *editor, sc::Dialect dialect,
                       const QString &globalConfig, const QString &scriptPath,
                       std::function<bool()> contextStillCurrent,
                       std::function<void(const QString &)> finished) {
  if (editor->isReadOnly()) {
    finished("当前编辑器为只读，无法格式化。");
    return;
  }
  if (editor->largeDocument() && !editor->hasBoundedSqlSelection()) {
    finished("大文件模式下，请选中较小的完整 SQL 语句再格式化。");
    return;
  }
  if (editor->property("sqlFormatting").toBool()) {
    finished("正在本地格式化，请稍候。");
    return;
  }
  if (!formatSlots.tryAcquire()) {
    finished("格式化任务较多，请稍后再试。");
    return;
  }
  registerResult();
  auto cursor = editor->textCursor();
  const bool hasSelection = cursor.hasSelection();
  const QString fullDocumentText = editor->toPlainText();
  const bool useCstRange = hasSelection && !editor->largeDocument() &&
                           fullDocumentText.toUtf8().size() <= 1024 * 1024;
  const int selStart = hasSelection ? cursor.selectionStart() : 0;
  const int textLength = editor->document()->characterCount() - 1;
  const int selEnd = hasSelection ? cursor.selectionEnd() : textLength;
  const int begin = useCstRange ? 0 : selStart;
  const int end = useCstRange ? textLength : selEnd;
  if (end - begin > 1024 * 1024) {
    formatSlots.release();
    finished("格式化上限为 1 MiB，请选中较小的完整语句。");
    return;
  }
  const auto selected = useCstRange ? fullDocumentText : editor->selectedSqlOrAll();
  if (selected.toUtf8().size() > 1024 * 1024) {
    formatSlots.release();
    finished("格式化上限为 1 MiB，请选中较小的完整语句。");
    return;
  }
  const auto revision = editor->document()->revision();
  const auto originalPosition = cursor.position();
  auto *task = new FormatTask;
  task->dialect = dialect;
  task->editorDraft = true;
  task->extension = editor->sqlExtension();
  task->versions = editor->serverVersions();
  task->source = selected;
  if (useCstRange) {
    const std::size_t byteBegin =
        std::size_t(fullDocumentText.left(qBound(0, selStart, fullDocumentText.size())).toUtf8().size());
    const std::size_t byteEnd =
        std::size_t(fullDocumentText.left(qBound(selStart, selEnd, fullDocumentText.size())).toUtf8().size());
    task->selectionByteRange = sc::SourceRange{byteBegin, byteEnd};
  }
  task->global = globalConfig;
  task->script = scriptPath;
  auto flag = task->cancel;
  const auto death = QObject::connect(editor, &QObject::destroyed,
                                      [flag] { flag->store(true); });
  editor->setProperty("sqlFormatting", true);
  QObject::connect(
      task, &FormatTask::completed, editor,
      [=](const sc::FormatResult &result) {
        QObject::disconnect(death);
        editor->setProperty("sqlFormatting", false);
        if (editor->document()->revision() != revision ||
            !contextStillCurrent()) {
          finished("编辑内容或连接已变化，已忽略旧的格式化结果。");
          return;
        }
        if (!result.ok()) {
          finished(quesail::trText(QStringLiteral("格式化未修改原文：%1")).arg(resultError(result)));
          return;
        }
        const auto output = QString::fromStdString(result.sql);
        if (output == selected) {
          finished({});
          return;
        }
        int newPosition = begin;
        const auto byte = selected.left(qMax(0, originalPosition - begin)).toUtf8().size();
        if (useCstRange && !result.mapping.empty() && std::size_t(byte) <= result.mapping.front().before.begin) {
          newPosition = originalPosition;
        } else if (useCstRange && !result.mapping.empty() && std::size_t(byte) >= result.mapping.back().before.end) {
          newPosition = originalPosition + (int(output.size()) - int(selected.size()));
        } else {
          for (const auto &mapping : result.mapping) {
            if (mapping.before.end >= std::size_t(byte)) {
              const auto offset = std::min<std::size_t>(
                  byte > int(mapping.before.begin) ? byte - mapping.before.begin : 0,
                  mapping.after.end - mapping.after.begin);
              newPosition = begin + QString::fromUtf8(result.sql.data(), int(mapping.after.begin + offset)).size();
              break;
            }
          }
        }
        auto edit = editor->textCursor();
        edit.beginEditBlock();
        edit.setPosition(begin);
        edit.setPosition(end, QTextCursor::KeepAnchor);
        edit.insertText(output);
        edit.endEditBlock();
        if (hasSelection) {
          if (!useCstRange) {
            edit.setPosition(begin);
            edit.setPosition(begin + int(output.size()), QTextCursor::KeepAnchor);
          } else {
            int prefix = 0;
            const int lim = std::min(selStart, int(output.size()));
            while (prefix < lim && selected.at(prefix) == output.at(prefix)) ++prefix;
            const int newSelStart = (prefix < selStart) ? prefix : selStart;
            const int newSelEnd = qBound(newSelStart, selEnd + (int(output.size()) - int(selected.size())), int(output.size()));
            edit.setPosition(newSelStart);
            edit.setPosition(newSelEnd, QTextCursor::KeepAnchor);
          }
        } else {
          edit.setPosition(qBound(begin, newPosition, begin + int(output.size())));
        }
        editor->setTextCursor(edit);
        finished({});
      },
      Qt::QueuedConnection);
  finished("正在本地格式化…");
  pool().start(task);
}

namespace quesail::desktop::sql_fmt_internal {
void registerSqlFormatResult() { registerResult(); }
QString sqlFormatResultError(const sc::FormatResult &r) { return resultError(r); }
QString sqlFormatExample(sc::Dialect d, int type) { return example(d, type); }
sc::FormatStyle resolveDesktopFormatStyle(const QString &global, const QString &script, sc::Dialect dialect) {
  return styleFor(global, script, dialect);
}
bool startSqlFormatPreviewTask(
    sc::Dialect dialect,
    const sc::FormatStyle &style,
    const QString &source,
    QObject *receiver,
    std::shared_ptr<std::atomic_bool> *cancelOut,
    std::function<void(const sc::FormatResult &)> onCompleted) {
  if (!formatSlots.tryAcquire())
    return false;
  registerResult();
  auto *task = new FormatTask;
  task->dialect = dialect;
  task->style = style;
  task->source = source;
  if (cancelOut)
    *cancelOut = task->cancel;
  QObject::connect(task, &FormatTask::completed, receiver, std::move(onCompleted),
                   Qt::QueuedConnection);
  pool().start(task);
  return true;
}
} // namespace quesail::desktop::sql_fmt_internal

bool maybeFormatEditorOnSave(SqlEditor *editor, sc::Dialect dialect,
                             const QString &globalConfig,
                             const QString &scriptPath) {
  if (!editor || editor->isReadOnly() || editor->largeDocument() ||
      editor->isJsonContext() || !globalConfig.endsWith(".sqlite") && !globalConfig.endsWith("settings.json"))
    return false;
  ApplicationSettings settings;
  try {
    settings = loadApplicationSettings(globalConfig);
  } catch (const std::exception &) {
    return false;
  }
  if (!settings.formatSqlOnSave)
    return false;
  const QString raw = editor->toPlainText();
  const QByteArray utf8 = raw.toUtf8();
  if (utf8.isEmpty() || utf8.size() > 1024 * 1024)
    return false;
  sc::FormatOptions options;
  options.allowIncompleteParentheses = true;
  options.bestEffortOnSyntaxError = true;
  options.language.extension = editor->sqlExtension();
  options.language.setServerVersions(editor->serverVersions());
  options.language.limits.sourceBytes = 1024 * 1024;
  sc::FormatStyle style;
  try {
    style = styleFor(globalConfig, scriptPath, dialect);
  } catch (const std::exception &) {
    return false;
  }
  const auto formatted = quesail::sql::cst::formatSqlPreferred(
      dialect, utf8.toStdString(), style, options);
  if (!formatted.ok())
    return false;
  const QString out = QString::fromStdString(formatted.sql);
  if (out == raw)
    return false;
  auto cursor = editor->textCursor();
  const int origPos = cursor.position();
  const std::size_t origByte = std::size_t(raw.left(qMax(0, origPos)).toUtf8().size());
  int nextPos = qBound(0, origPos, out.size());
  for (const auto &mapping : formatted.mapping) {
    if (mapping.before.end >= origByte) {
      const std::size_t off = std::min<std::size_t>(
          origByte > mapping.before.begin ? origByte - mapping.before.begin : 0,
          mapping.after.end - mapping.after.begin);
      nextPos = QString::fromUtf8(formatted.sql.data(), int(mapping.after.begin + off)).size();
      break;
    }
  }
  const int end = qMax(0, editor->document()->characterCount() - 1);
  cursor.beginEditBlock();
  cursor.setPosition(0);
  cursor.setPosition(end, QTextCursor::KeepAnchor);
  cursor.insertText(out);
  cursor.setPosition(qBound(0, nextPos, out.size()));
  cursor.endEditBlock();
  editor->setTextCursor(cursor);
  return true;
}

#include "sql_formatting.moc"
