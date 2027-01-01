// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QDebug>
#include <QSet>
#include <QString>
#include <utility>

namespace quesail::ui {

// RAII depth circuit-breaker for synchronous Qt signal/slot or layout re-entry.
class RecursionGuard final {
public:
    explicit RecursionGuard(int &depth, int maxDepth = 16, const char *context = nullptr)
        : depth_(depth) {
        if (depth_ >= maxDepth) {
            entered_ = false;
            if (context)
                qWarning("RecursionGuard blocked re-entry in %s (depth=%d, limit=%d)", context, depth_, maxDepth);
            return;
        }
        ++depth_;
        entered_ = true;
    }

    ~RecursionGuard() {
        if (entered_)
            --depth_;
    }

    RecursionGuard(const RecursionGuard &) = delete;
    RecursionGuard &operator=(const RecursionGuard &) = delete;
    RecursionGuard(RecursionGuard &&) = delete;
    RecursionGuard &operator=(RecursionGuard &&) = delete;

    bool entered() const noexcept { return entered_; }
    int depth() const noexcept { return depth_; }

private:
    int &depth_;
    bool entered_ = false;
};

// RAII per-key re-entrancy guard (e.g. profileId or tabId on global event buses).
class KeyedRecursionGuard final {
public:
    KeyedRecursionGuard(QSet<QString> &activeKeys, QString key, const char *context = nullptr)
        : activeKeys_(activeKeys), key_(std::move(key)) {
        if (key_.isEmpty() || activeKeys_.contains(key_)) {
            entered_ = false;
            if (context && !key_.isEmpty())
                qWarning("KeyedRecursionGuard blocked re-entry in %s (key=%s)", context, qPrintable(key_));
            return;
        }
        activeKeys_.insert(key_);
        entered_ = true;
    }

    ~KeyedRecursionGuard() {
        if (entered_)
            activeKeys_.remove(key_);
    }

    KeyedRecursionGuard(const KeyedRecursionGuard &) = delete;
    KeyedRecursionGuard &operator=(const KeyedRecursionGuard &) = delete;
    KeyedRecursionGuard(KeyedRecursionGuard &&) = delete;
    KeyedRecursionGuard &operator=(KeyedRecursionGuard &&) = delete;

    bool entered() const noexcept { return entered_; }

private:
    QSet<QString> &activeKeys_;
    QString key_;
    bool entered_ = false;
};

} // namespace quesail::ui
