// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"

#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVariantMap>
#include <QVector>

namespace quesail {

inline constexpr int kMaxGraphNodes = 500;
inline constexpr int kMaxGraphEdges = 1500;

/**
 * @brief Supported deterministic layout algorithms for the visual graph canvas.
 */
enum class GraphLayoutMode {
    ForceDirected,
    Circular,
    Hierarchical
};

QString graphLayoutModeKey(GraphLayoutMode mode);
GraphLayoutMode graphLayoutModeFromKey(const QString &key);
QString graphLayoutModeLabel(GraphLayoutMode mode);

/**
 * @brief Returns true if the given database kind is supported by GraphWorkbenchPane.
 */
bool supportsGraphWorkbench(DatabaseKind kind);

/**
 * @brief Normalized graph vertex extracted from Neo4j or NebulaGraph query results.
 */
struct GraphNode {
    QString id;
    QStringList labels;
    QString caption;
    QVariantMap properties;
    double x = 0.0;
    double y = 0.0;
    int degree = 0;
};

/**
 * @brief Normalized directed graph edge extracted from Neo4j or NebulaGraph query results.
 */
struct GraphEdge {
    QString id;
    QString sourceId;
    QString targetId;
    QString type;
    QString caption;
    QVariantMap properties;
};

/**
 * @brief Bounded, deduplicated graph model ready for layout, canvas rendering, and export.
 */
struct GraphDocument {
    QVector<GraphNode> nodes;
    QVector<GraphEdge> edges;
    QStringList availableLabels;
    QStringList availableEdgeTypes;
    bool truncated = false;
    int rawNodeCount = 0;
    int rawEdgeCount = 0;

    bool isEmpty() const { return nodes.isEmpty() && edges.isEmpty(); }
    int findNodeIndex(const QString &id) const;
    int findEdgeIndex(const QString &id) const;
    QJsonObject toJson() const;
};

/**
 * @brief Extracts a deduplicated, bounded GraphDocument from a Neo4j or NebulaGraph QueryResult.
 */
GraphDocument extractGraphFromQueryResult(const QueryResult &result, DatabaseKind kind);

/**
 * @brief Merges newly discovered nodes and edges into an existing GraphDocument within bounds.
 */
void mergeGraphDocuments(GraphDocument &target, const GraphDocument &addition);

/**
 * @brief Computes deterministic 2D coordinates for all nodes in the document.
 */
void computeGraphLayout(GraphDocument &doc, GraphLayoutMode mode);

/**
 * @brief Curated Cypher / nGQL query template entry for GraphWorkbenchPane.
 */
struct GraphQueryTemplate {
    QString id;
    QString title;
    QString description;
    QString query;
};

/**
 * @brief Returns built-in curated query templates for the given graph database kind.
 */
QVector<GraphQueryTemplate> graphQueryTemplates(DatabaseKind kind, const QString &database = {});

/**
 * @brief Builds a bounded 1-hop neighbor expansion query for the given node ID.
 */
QString buildExpandNeighborsQuery(DatabaseKind kind,
                                  const QString &nodeId,
                                  const QStringList &nodeLabels = {},
                                  int limit = 50);

/**
 * @brief Builds a bounded shortest-path query between two node IDs.
 */
QString buildShortestPathQuery(DatabaseKind kind,
                               const QString &fromId,
                               const QString &toId,
                               int maxHops = 4);

/**
 * @brief Formats Cypher or nGQL queries onto readable clause lines without altering string literals.
 */
QString formatGraphQuery(DatabaseKind kind, const QString &query);

/**
 * @brief Theme-supplied palette and filter settings for pure XML SVG graph export.
 */
struct GraphSvgOptions {
    QString bgColor;
    QString surfaceColor;
    QString borderColor;
    QString textPrimary;
    QString textSecondary;
    QString edgeColor;
    QString accentColor;
    QStringList accentPalette;
    QStringList hiddenLabels;
    QString selectedNodeId;
    QString selectedEdgeId;
    int padding = 48;
};

/**
 * @brief Serializes a laid-out GraphDocument into a self-contained UTF-8 SVG document.
 */
QByteArray renderGraphSvg(const GraphDocument &doc, const GraphSvgOptions &options = {});

} // namespace quesail
