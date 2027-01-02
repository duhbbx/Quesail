// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QByteArray>
#include <QString>
#include <QVariantMap>
#include <QVector>

namespace quesail {

struct ChromeTraceEvent {
    QString name;
    QString category;
    char phase = 'X';
    qint64 tsUs = 0;
    qint64 durUs = 0;
    qint64 pid = 0;
    qint64 tid = 0;
    QVariantMap args;
};

void setChromeTraceEnabled(bool enabled);
bool isChromeTraceEnabled();

qint64 chromeTraceNowUs();

void recordChromeTraceSpan(const QString &category,
                           const QString &name,
                           qint64 startUs,
                           qint64 durUs,
                           const QVariantMap &args = QVariantMap());

void recordChromeTraceInstant(const QString &category,
                              const QString &name,
                              const QVariantMap &args = QVariantMap());

class ScopedChromeTraceSpan final {
public:
    ScopedChromeTraceSpan(QString category, QString name, QVariantMap args = QVariantMap());
    ~ScopedChromeTraceSpan();

    ScopedChromeTraceSpan(const ScopedChromeTraceSpan &) = delete;
    ScopedChromeTraceSpan &operator=(const ScopedChromeTraceSpan &) = delete;

private:
    QString category_;
    QString name_;
    QVariantMap args_;
    qint64 startUs_ = 0;
    bool active_ = false;
};

QVector<ChromeTraceEvent> recentChromeTraceEvents(int maxEntries = 2048);
void clearChromeTraceEvents();

QByteArray exportChromeTraceJson(const QString &startupTimingReport = QString(),
                                 const QVector<ChromeTraceEvent> &extraEvents = QVector<ChromeTraceEvent>());

} // namespace quesail
