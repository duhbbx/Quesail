// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"
#include "quesail/unity_catalog.hpp"

#include <QVector>
#include <QWidget>

class QEvent;
class QLabel;
class QListWidget;
class QPlainTextEdit;
class QSplitter;
class QTabWidget;
class QTableWidget;

namespace quesail::ui {

class Button;
class Select;
class SingleLineStatusLabel;

class UnityCatalogPane final : public QWidget {
    Q_OBJECT

public:
    explicit UnityCatalogPane(const quesail::ConnectionProfile &profile,
                              QWidget *parent = nullptr);
    ~UnityCatalogPane() override;

    void refreshAll();
    void copyDuckDbSql();
    void copySparkSql();

    const quesail::ConnectionProfile &profile() const { return profile_; }
    Select *catalogSelect() const { return catalogSelect_; }
    QListWidget *schemaList() const { return schemaList_; }
    QTabWidget *objectsTabs() const { return objectsTabs_; }
    QTableWidget *tablesTable() const { return tablesTable_; }
    QTableWidget *volumesTable() const { return volumesTable_; }
    QTableWidget *functionsTable() const { return functionsTable_; }
    QPlainTextEdit *detailEdit() const { return detailEdit_; }
    SingleLineStatusLabel *statusLabel() const { return statusLabel_; }

protected:
    void changeEvent(QEvent *event) override;

private:
    void setupUi();
    void applyThemeStyles();
    void setStatusMessage(const QString &text, const QString &tone);
    void updateActionStates();

    void loadCatalogs();
    void loadSchemas(const QString &catalogName);
    void loadSchemaObjects(const QString &catalogName, const QString &schemaName);

    void populateCatalogSelect(const QVector<quesail::UcCatalog> &catalogs);
    void populateSchemaList(const QVector<quesail::UcSchema> &schemas);
    void populateTablesTable();
    void populateVolumesTable();
    void populateFunctionsTable();

    QString currentCatalogName() const;
    QString currentSchemaName() const;
    const quesail::UcTable *selectedTable() const;
    const quesail::UcVolume *selectedVolume() const;
    const quesail::UcFunction *selectedFunction() const;
    void updateDetailView();

    quesail::ConnectionProfile profile_;
    QVector<quesail::UcCatalog> catalogs_;
    QVector<quesail::UcSchema> schemas_;
    QVector<quesail::UcTable> tables_;
    QVector<quesail::UcVolume> volumes_;
    QVector<quesail::UcFunction> functions_;

    bool catalogsLoading_ = false;
    bool schemasLoading_ = false;
    bool objectsLoading_ = false;
    bool populatingSelectors_ = false;
    quint64 catalogsGen_ = 0;
    quint64 schemasGen_ = 0;
    quint64 objectsGen_ = 0;

    // Top bar
    QLabel *engineBadge_ = nullptr;
    QLabel *baseLabel_ = nullptr;
    Select *catalogSelect_ = nullptr;
    Button *refreshBtn_ = nullptr;
    Button *copyDuckDbBtn_ = nullptr;
    Button *copySparkSqlBtn_ = nullptr;
    SingleLineStatusLabel *statusLabel_ = nullptr;

    // Splitters & main views
    QSplitter *mainSplitter_ = nullptr;
    QSplitter *rightSplitter_ = nullptr;
    QLabel *schemaHeaderLabel_ = nullptr;
    QListWidget *schemaList_ = nullptr;
    QTabWidget *objectsTabs_ = nullptr;
    QTableWidget *tablesTable_ = nullptr;
    QTableWidget *volumesTable_ = nullptr;
    QTableWidget *functionsTable_ = nullptr;
    QPlainTextEdit *detailEdit_ = nullptr;
};

} // namespace quesail::ui
