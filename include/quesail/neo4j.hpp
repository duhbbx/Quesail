// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/catalog.hpp"
#include "quesail/background_tasks.hpp"

namespace quesail {

enum class Neo4jSchemaAction { RangeIndex, TextIndex, Unique, Exists, DropIndex, DropConstraint };
QString neo4jIdentifier(const QString&);
QString neo4jDatabaseDdl(const QString&, bool drop, bool cascadeAliases=false);
QString neo4jSchemaDdl(Neo4jSchemaAction, bool relationship, const QString& token,
                      const QString& name, const QStringList& properties);
QString exportNeo4jStructure(const ConnectionProfile&, const CatalogNode&, const QString&, const TaskContext&);
bool cypherReturnsOnlyNodesHint(const QString& cypher);
QString buildNeo4jGraphPreviewCypher(const QString& label, int limit = 100);

struct Neo4jBoltHandshakePlan {
    int majorProtocol = 4;
    bool supportsMultiDatabase = true;
    QString defaultDatabase;
};
Neo4jBoltHandshakePlan resolveNeo4jBoltCompatibility(const QString& serverVersion);

}
