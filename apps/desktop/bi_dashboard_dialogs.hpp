// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "quesail/bi_dashboard.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/types.hpp"

#include <QString>
#include <QStringList>
#include <QVector>
#include <functional>
#include <optional>

class ChartViewWidget;
class QCheckBox;
class QLabel;
class QPlainTextEdit;
class QTableWidget;
class QWidget;

namespace quesail::ui {

class DashboardSettingsDialog final : public Dialog {
public:
    explicit DashboardSettingsDialog(const BiDashboard *existing = nullptr,
                                     QWidget *parent = nullptr);

    QString dashboardName() const;
    QString dashboardDescription() const;
    int autoRefreshSeconds() const;
    QVector<BiDashboardParam> params() const;
    bool deleteRequested() const { return deleteRequested_; }

private:
    void addParamRow(const BiDashboardParam &p = {});

    TextInput *nameInput_ = nullptr;
    TextInput *descInput_ = nullptr;
    NumberInput *autoRefreshInput_ = nullptr;
    QTableWidget *paramsTable_ = nullptr;
    bool deleteRequested_ = false;
};

struct BiNamespaceProviders {
    std::function<QStringList(const QString &connectionId)> cachedDatabases;
    std::function<QStringList(const QString &connectionId, const QString &database)> cachedSchemas;
    std::function<std::optional<ConnectionProfile>(const QString &connectionId)> silentProfile;
};

class EditBiCardDialog final : public Dialog {
public:
    EditBiCardDialog(const QVector<ConnectionProfile> &connections,
                     const QVector<BiDashboardParam> &activeParams,
                     const BiDashboardCard *existing,
                     BiCardType defaultType = BiCardType::Chart,
                     QWidget *parent = nullptr,
                     BiNamespaceProviders namespaceProviders = {});
    ~EditBiCardDialog() override;

    BiDashboardCard cardData(const QString &existingId) const;

private:
    void updateTypeVisibility();
    const ConnectionProfile *selectedProfile() const;
    void mergeComboItems(Select *combo, const QStringList &items, const QString &preserveText);
    void refreshDatabasesForCurrentConnection(const QString &preferredDatabase, bool fetchLive);
    void refreshSchemasForCurrentDatabase(const QString &preferredSchema, bool fetchLive);

    QVector<ConnectionProfile> connections_;
    BiNamespaceProviders namespaceProviders_;
    quesail::Cancellation cancel_;
    quint64 dbLoadGen_ = 0;
    quint64 schemaLoadGen_ = 0;
    QString lastSchemaFetchKey_;

    Select *cardTypeSelect_ = nullptr;
    Select *connectionSelect_ = nullptr;
    TextInput *titleInput_ = nullptr;
    Select *databaseSelect_ = nullptr;
    Select *schemaSelect_ = nullptr;
    QWidget *chartOptionsGroup_ = nullptr;
    Select *kindSelect_ = nullptr;
    Select *aggSelect_ = nullptr;
    Select *sortSelect_ = nullptr;
    Select *formatSelect_ = nullptr;
    NumberInput *xColInput_ = nullptr;
    NumberInput *yColInput_ = nullptr;
    NumberInput *seriesColInput_ = nullptr;
    NumberInput *y2ColInput_ = nullptr;
    NumberInput *maxCatInput_ = nullptr;
    QCheckBox *groupOtherCheck_ = nullptr;
    QCheckBox *labelsCheck_ = nullptr;
    QCheckBox *gridCheck_ = nullptr;
    QCheckBox *smoothCheck_ = nullptr;
    Select *colSpanSelect_ = nullptr;
    Select *heightSelect_ = nullptr;
    NumberInput *refreshInput_ = nullptr;
    QWidget *sqlGroup_ = nullptr;
    QLabel *paramsHint_ = nullptr;
    QPlainTextEdit *sqlEdit_ = nullptr;
    QWidget *mdGroup_ = nullptr;
    QPlainTextEdit *mdEdit_ = nullptr;
};

struct PinToBiRequest {
    QString storagePath;
    QString connectionId;
    QString database;
    QString schema;
    QString sql;
    QString defaultTitle;
    ChartSpec spec;
    QueryResult previewResult;
};

struct PinToBiResult {
    bool saved = false;
    bool openDashboard = false;
    QString dashboardId;
};

PinToBiResult pinChartToDashboardWorkflow(QWidget *parent, const PinToBiRequest &req);

void bindChartViewBiWorkflow(QWidget *host,
                             ChartViewWidget *chartView,
                             const QString &dataDirectory,
                             std::function<PinToBiRequest(const ChartSpec &, const QueryResult &)> requestBuilder,
                             std::function<void(const QString &dashboardId, bool openDashboard)> onPinned,
                             std::function<void(const QString &category)> onCategoryClicked = {});

class BiTemplateDialog final : public Dialog {
public:
    BiTemplateDialog(const QVector<ConnectionProfile> &connections,
                     bool hasAiHandler,
                     QWidget *parent = nullptr);

    bool useAiPrompt() const { return useAiPrompt_; }
    QString aiPrompt() const;
    BiDashboard buildDashboard() const;

private:
    Select *connectionSelect_ = nullptr;
    Select *templateSelect_ = nullptr;
    TextInput *nameInput_ = nullptr;
    QPlainTextEdit *aiPromptEdit_ = nullptr;
    bool useAiPrompt_ = false;
};

} // namespace quesail::ui
