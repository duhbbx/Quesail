// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "object_management.hpp"

namespace quesail {
bool canRenameSqliteView(const CatalogNode&);
QString sqliteViewRenamePreview(const CatalogNode&, const QString& name);
CatalogObjectChangeResult renameSqliteView(const ConnectionProfile&, const CatalogNode&, const QString& name,
                                          const Cancellation&);
}
