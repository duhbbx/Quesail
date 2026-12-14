# Quesail 0.60.27 Release Notes

## Qt 5.15 Container Compatibility Fixes

- Replaced `QStringList::resize()` calls (introduced in Qt 6 and unavailable in Qt 5.15 `QList<QString>`) with Qt 5.15 / Qt 6 compatible alternatives:
  - `src/core/ai_rag_advisor.cpp`: replaced `qTokens.resize(kMaxQueryTokens)` with `qTokens = qTokens.mid(0, kMaxQueryTokens)`.
  - `apps/desktop/workspace_tabs.cpp`: replaced `result.resize(tabs.size())` with `result.reserve(tabs.size())` + `append(QString())` loop.
