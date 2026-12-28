// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "quesail/fulltext_data_search.hpp"
#include "quesail/types.hpp"

#include <QVector>
#include <atomic>
#include <thread>

class QLabel;
class QProgressBar;
class QTreeWidget;

namespace quesail::ui {

class Button;
class CheckBox;
class NumberInput;
class PushButton;
class Select;
class TextInput;

class FullTextDataSearchDialog final : public Dialog {
    Q_OBJECT

public:
    FullTextDataSearchDialog(const QVector<quesail::ConnectionProfile> &profiles,
                             const QString &initialProfileId = {},
                             const QString &initialDatabase = {},
                             const QString &initialSchema = {},
                             QWidget *parent = nullptr);
    ~FullTextDataSearchDialog() override;

signals:
    void openTableRowRequested(const QString &profileId,
                               const quesail::CatalogNode &table,
                               const QString &matchedColumn,
                               const QVariant &filterValue);
    void openPreviewSqlRequested(const QString &profileId,
                                 const QString &database,
                                 const QString &schema,
                                 const QString &sql);

private:
    void loadTablesAsync();
    void startSearchAsync();
    void stopWorker();
    void joinWorker();
    void filterTableChecklist();
    void setAllTablesChecked(bool checked);
    void openSelectedMatch(bool openSql);
    quesail::ConnectionProfile currentProfile(bool *ok = nullptr) const;
    QStringList selectedTables() const;
    void setBusy(bool busy);

    QVector<quesail::ConnectionProfile> profiles_;
    QVector<quesail::FullTextDataMatch> matches_;
    quesail::Cancellation cancel_;
    std::thread worker_;
    bool busy_ = false;

    Select *connectionSelect_ = nullptr;
    TextInput *databaseInput_ = nullptr;
    TextInput *schemaInput_ = nullptr;
    Button *loadTablesBtn_ = nullptr;
    TextInput *tableFilterInput_ = nullptr;
    Button *selectAllBtn_ = nullptr;
    Button *clearAllBtn_ = nullptr;
    QTreeWidget *tableList_ = nullptr;

    TextInput *queryInput_ = nullptr;
    Select *matchModeSelect_ = nullptr;
    Select *columnScopeSelect_ = nullptr;
    CheckBox *caseSensitiveCheck_ = nullptr;
    NumberInput *perTableLimit_ = nullptr;
    PushButton *searchBtn_ = nullptr;
    Button *stopBtn_ = nullptr;
    QProgressBar *progressBar_ = nullptr;
    QLabel *statusLabel_ = nullptr;

    QTreeWidget *resultsTree_ = nullptr;
    Button *openRowBtn_ = nullptr;
    Button *openSqlBtn_ = nullptr;
    PushButton *closeBtn_ = nullptr;
};

} // namespace quesail::ui
