#pragma once
#include "application_settings.hpp"
#include "quesail/sql/compiler/formatter.hpp"
#include <QHash>
#include <QMap>
#include <QString>
#include <QVector>
#include <functional>

class QCheckBox;
class QComboBox;
class QLabel;
class QPlainTextEdit;
class QStackedWidget;
class QTabWidget;
class QToolButton;
class QWidget;
class SqlReadOnlyView;

struct SqlFormattingSettingsPanel {
  QTabWidget *categoryTabs = nullptr;
  QComboBox *presetSelect = nullptr;
  QComboBox *scopeSelect = nullptr;
  QToolButton *resetScopeBtn = nullptr;
  QToolButton *deleteProfileBtn = nullptr;
  QCheckBox *discoverProjectCheck = nullptr;
  QCheckBox *formatOnSaveCheck = nullptr;
  QComboBox *previewSource = nullptr;
  QToolButton *diffToggleBtn = nullptr;
  QStackedWidget *previewStack = nullptr;
  SqlReadOnlyView *previewView = nullptr;
  QPlainTextEdit *diffView = nullptr;
  QLabel *statusLabel = nullptr;
  QMap<QString, QWidget *> controls;

  // Working buffers for scope switching & profile management
  quesail::sql::compiler::FormatStyle globalStyle;
  QHash<QString, QString> dialectOverrides;
  QVector<ApplicationSettings::CustomFormatProfile> customProfiles;
  QString activePreset = QStringLiteral("Readable");
  QString currentScopeKey; // "" = global, otherwise lower-case dialectName
  bool suppressSignals = false;

  void loadFromSettings(const ApplicationSettings &settings);
  void commitToSettings(ApplicationSettings &settings);
  quesail::sql::compiler::FormatStyle currentEditorStyle() const;
  quesail::sql::compiler::Dialect previewDialect(quesail::sql::compiler::Dialect fallback) const;
  void updateDiffView(const QString &originalSql, const QString &formattedSql);
};

// Builds the formatting settings page inside parentPage and populates outPanel.
SqlFormattingSettingsPanel *buildSqlFormattingSettingsPanel(
    QWidget *parentPage,
    QWidget *dialogOwner,
    const ApplicationSettings &initial,
    std::function<void()> onChanged);
