// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "quesail/source_design.hpp"
#include <QStringList>

namespace quesail {

SourceDefinition readFirebirdTriggerDefinition(Database &db, const ConnectionProfile &p,
                                               const CatalogNode &input, const Cancellation &c,
                                               const QString &rawSource);

bool prepareFirebirdTriggerSave(const SourceDefinition &before, CatalogNode &desired,
                                const QString &text, QStringList &outStatements);

} // namespace quesail
