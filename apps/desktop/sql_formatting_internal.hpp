#pragma once
#include "quesail/sql/compiler/formatter.hpp"
#include <QString>
#include <atomic>
#include <functional>
#include <memory>

class QObject;

namespace quesail::desktop::sql_fmt_internal {

namespace sc = quesail::sql::compiler;

void registerSqlFormatResult();
QString sqlFormatResultError(const sc::FormatResult &result);
QString sqlFormatExample(sc::Dialect dialect, int type);
sc::FormatStyle resolveDesktopFormatStyle(const QString &global,
                                          const QString &script,
                                          sc::Dialect dialect);
// Returns true if queued, false if all formatter worker slots are busy.
bool startSqlFormatPreviewTask(
    sc::Dialect dialect,
    const sc::FormatStyle &style,
    const QString &source,
    QObject *receiver,
    std::shared_ptr<std::atomic_bool> *cancelOut,
    std::function<void(const sc::FormatResult &)> onCompleted);

} // namespace quesail::desktop::sql_fmt_internal
