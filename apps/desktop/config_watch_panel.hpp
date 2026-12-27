// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/config_watch_ops.hpp"
#include "quesail/database_types.hpp"

#include <QVector>
#include <QWidget>
#include <functional>

class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QSpinBox;
class QTableWidget;
class QTimer;
class QToolButton;

class ConfigWatchPanel final : public QWidget {
    Q_OBJECT
public:
    static constexpr int kMaxWatchEvents = 500;

    explicit ConfigWatchPanel(quesail::DatabaseKind kind, QWidget *parent = nullptr);
    ~ConfigWatchPanel() override;

    void setDatabaseKind(quesail::DatabaseKind kind);
    void setPollCallback(std::function<void(const QString &prefix)> cb);

    void setWatchPrefix(const QString &prefix);
    QString watchPrefix() const;

    void setPollIntervalMs(int intervalMs);
    int pollIntervalMs() const;

    bool isRunning() const { return running_; }
    void setRunning(bool running);
    void toggleRunning();

    void appendEvent(const quesail::ConfigWatchEvent &event);
    void appendEvents(const QVector<quesail::ConfigWatchEvent> &events);
    void clearEvents();

    int eventCount() const { return int(events_.size()); }
    QVector<quesail::ConfigWatchEvent> events() const { return events_; }
    void selectEventRow(int row);

    void applyTheme();

signals:
    void pollRequested(const QString &prefix);
    void eventSelected(const quesail::ConfigWatchEvent &event);

private:
    void setupUi();
    void renderEventDiff(int row);
    void updateButtonState();
    void rebuildRowColors();

    quesail::DatabaseKind kind_ = quesail::DatabaseKind::Unknown;
    std::function<void(const QString &prefix)> pollCallback_;
    QVector<quesail::ConfigWatchEvent> events_;
    bool running_ = false;
    bool applyingTheme_ = false;
    int selectedRow_ = -1;

    QTimer *pollTimer_ = nullptr;
    QLabel *titleLabel_ = nullptr;
    QLineEdit *prefixInput_ = nullptr;
    QSpinBox *intervalSpin_ = nullptr;
    QToolButton *toggleBtn_ = nullptr;
    QToolButton *clearBtn_ = nullptr;
    QLabel *countLabel_ = nullptr;
    QTableWidget *eventTable_ = nullptr;
    QLabel *diffHeaderLabel_ = nullptr;
    QPlainTextEdit *diffView_ = nullptr;
};
