#pragma once
#include "collector.hpp"
#include <limits>
#include <optional>
#include <utility>

namespace quesail::native {

// ODBC interleaves update counts with independently shaped rowsets. The row
// limit is per grid; only the byte budget and set limit span the whole batch.
class SqlServerResults {
public:
    explicit SqlServerResults(QueryLimits limits) : remaining_(limits) {}

    void affected(qint64 changed) {
        if (changed > 0)
            first_.affectedRows += std::min(changed, std::numeric_limits<qint64>::max() - first_.affectedRows);
    }

    std::optional<QueryLimits> nextLimits() {
        if (remaining_.maxBytes < 128 || first_.moreResults.size() >= 31) {
            first_.truncated = true;
            return std::nullopt;
        }
        return remaining_;
    }

    void append(QueryResult part) {
        // QueryService charges each part separately when flattening results.
        remaining_.maxBytes -= part.cachedBytes;
        if (!hasResult_) {
            part.affectedRows = first_.affectedRows;
            first_ = std::move(part);
            hasResult_ = true;
        } else {
            first_.truncated |= part.truncated;
            first_.cellTruncated |= part.cellTruncated;
            first_.moreResults << std::move(part);
        }
    }

    QueryResult take() { return std::move(first_); }

private:
    QueryLimits remaining_;
    QueryResult first_;
    bool hasResult_ = false;
};

} // namespace quesail::native
