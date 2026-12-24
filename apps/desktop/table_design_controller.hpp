#pragma once

#include "quesail/table_design.hpp"
#include <QObject>
#include <functional>
#include <optional>

class TablePane;
namespace quesail { class QueryService; }

class TableDesignController final : public QObject {
    Q_OBJECT
public:
    using ResolveProfile = std::function<std::optional<quesail::ConnectionProfile>()>;
    using HasDataDraft = std::function<bool(const QString &, const quesail::CatalogNode &)>;
    using CheckExternalDeps = std::function<bool()>;

    TableDesignController(TablePane &, quesail::QueryService &, ResolveProfile, HasDataDraft,
                          CheckExternalDeps checkExternalDeps = {});

signals:
    void activityChanged();
    void operationFinished();
    void statusChanged(const QString &);
    void errorOccurred(const QString &title, const QString &detail);
    void tableRenamed(const QString &profileId, const quesail::CatalogNode &oldNode, const QString &newName);
    void structureSaved(const QString &profileId, const quesail::CatalogNode &);

private:
    enum class Operation { Idle, InspectImpact, Read, Save };
    void reload();
    void save();
    void proceedSave(const quesail::ConnectionProfile &profile, const quesail::TableDefinition &targetDef);
    void start(Operation, const QString &id, const QString &message);
    void complete(const QString &id, const quesail::TableDesignResult &);
    bool applySyncedColumnImpacts(const quesail::TableDefinition &synced);

    TablePane &pane_;
    quesail::QueryService &service_;
    ResolveProfile resolveProfile_;
    HasDataDraft hasDataDraft_;
    CheckExternalDeps checkExternalDeps_;
    Operation operation_ = Operation::Idle;
    QString requestId_;
    quesail::CatalogNode pendingRenameFrom_;
};
