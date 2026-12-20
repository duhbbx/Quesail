// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/background_tasks.hpp"
#include "quesail/table_design.hpp"

namespace quesail {

TableDefinition readHanaTable(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&,bool details);
QString hanaTableIdentity(Database&,const CatalogNode&,const Cancellation&);
bool hanaScalarColumn(const TableColumn&);
QString hanaValueSql(const QVariant&,const QString&);
QString readHanaViewDefinition(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&);
QString exportHanaSchema(const ConnectionProfile&,const CatalogNode&,const QString&,const TaskContext&);
bool isHanaVectorColumnType(const QString& rawType);
QString formatHanaVectorTypeDdl(const QString& baseType, int dimensions = 0);
QString normalizeHanaEditionName(const QString& rawEdition);
QString buildHanaSortedTriggersSql(const QString& schema);

}
