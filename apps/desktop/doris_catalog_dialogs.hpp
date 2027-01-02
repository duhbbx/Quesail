// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "components.hpp"
#include "quesail/olap_external_catalog.hpp"
#include "quesail/types.hpp"

#include <QString>

class QLabel;
class QTableWidget;
class SqlReadOnlyView;

namespace quesail {
struct CatalogNode;
enum class NodeAction;
} // namespace quesail

class DorisCreateCatalogDialog final : public quesail::ui::Dialog {
    Q_OBJECT

public:
    explicit DorisCreateCatalogDialog(const quesail::ConnectionProfile &profile,
                                      QWidget *parent = nullptr);

    QString createdCatalogName() const { return createdCatalogName_; }
    QString generatedSql() const { return generatedSql_; }

private:
    void applyPreset(const QString &presetKey);
    void addPropertyRow(const QString &key = {}, const QString &value = {});
    void removeSelectedPropertyRow();
    quesail::OlapCreateCatalogSpec currentSpec() const;
    void refreshPreview();
    void submit();

    quesail::ConnectionProfile profile_;
    quesail::ui::TextInput *nameEdit_ = nullptr;
    quesail::ui::Select *typeSelect_ = nullptr;
    quesail::ui::TextInput *commentEdit_ = nullptr;
    quesail::ui::CheckBox *ifNotExistsCheck_ = nullptr;
    QTableWidget *propsTable_ = nullptr;
    SqlReadOnlyView *sqlPreview_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    quesail::ui::Button *createBtn_ = nullptr;
    quesail::ui::Button *cancelBtn_ = nullptr;
    QString generatedSql_;
    QString createdCatalogName_;
    bool busy_ = false;
    bool updatingProps_ = false;
};

class DorisExternalDatabaseDialog final : public quesail::ui::Dialog {
    Q_OBJECT

public:
    DorisExternalDatabaseDialog(const quesail::ConnectionProfile &profile,
                                const QString &catalogName,
                                QWidget *parent = nullptr);

    QString createdDatabaseName() const { return createdDatabaseName_; }
    QString generatedSql() const { return generatedSql_; }

private:
    void refreshPreview();
    void submit();

    quesail::ConnectionProfile profile_;
    QString catalogName_;
    quesail::ui::TextInput *databaseEdit_ = nullptr;
    quesail::ui::CheckBox *ifNotExistsCheck_ = nullptr;
    SqlReadOnlyView *sqlPreview_ = nullptr;
    QLabel *statusLabel_ = nullptr;
    quesail::ui::Button *createBtn_ = nullptr;
    quesail::ui::Button *cancelBtn_ = nullptr;
    QString generatedSql_;
    QString createdDatabaseName_;
    bool busy_ = false;
};

QString olapCatalogActionLabel(quesail::NodeAction action,
                               const quesail::CatalogNode &node,
                               const quesail::ConnectionProfile *profile);
