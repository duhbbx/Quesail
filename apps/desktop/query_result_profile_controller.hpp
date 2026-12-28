// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

class QueryPane;
class QueryResultPage;

namespace quesail::ui {

/**
 * Option A integration: attaches a checkable "数据剖析" button onto the
 * QueryResultPage header toolbar and lazily mounts a ResultProfileWidget
 * inside page->bodySplitter (supporting primary, secondary, and pinned tabs).
 */
void attachQueryResultPageProfiler(QueryPane *pane, QueryResultPage *page);

} // namespace quesail::ui
