#pragma once

#include "workspace_pane.hpp"
#include "quesail/catalog.hpp"
#include <functional>
#include <optional>

using ObjectProfileProvider = std::function<std::optional<quesail::ConnectionProfile>()>;

inline QJsonObject serializeCatalogNode(const quesail::CatalogNode &node) {
    return {{"kind", node.kind},
            {"name", node.name},
            {"object", node.object},
            {"database", node.database},
            {"schema", node.schema},
            {"key", node.key},
            {"detail", node.detail},
            {"comment", node.comment},
            {"tableProperties", QJsonObject::fromVariantMap(node.tableProperties)}};
}

inline quesail::CatalogNode deserializeCatalogNode(const QJsonObject &json) {
    quesail::CatalogNode node;
    node.kind = json["kind"].toString();
    node.name = json["name"].toString();
    node.object = json["object"].toString();
    node.database = json["database"].toString();
    node.schema = json["schema"].toString();
    node.key = json["key"].toString();
    node.detail = json["detail"].toString();
    node.comment = json["comment"].toString();
    node.tableProperties = json["tableProperties"].toObject().toVariantMap();
    return node;
}

class ObjectDesignPane : public WorkspacePane {
public:
    using WorkspacePane::WorkspacePane;
    std::function<void()> closeRequested, titleChanged;
    virtual QString tabTitle() const = 0;
    virtual bool hasDraftChanges() const = 0;
    virtual bool isOperationInProgress() const = 0;
    virtual bool canExecute() const = 0;
    virtual void requestExecute() = 0;
    virtual QString closeConfirmTitle() const = 0;
    virtual QString closeConfirmMessage(const QString &title) const = 0;
};
