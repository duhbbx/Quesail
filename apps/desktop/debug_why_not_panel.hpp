#pragma once

#include "quesail/debug_why_not.hpp"
#include <QWidget>

class QLabel;
class QLineEdit;
class QStandardItemModel;
class QToolButton;
class QTreeView;

class DebugDiagnosticsPanel final : public QWidget {
    Q_OBJECT
  public:
    explicit DebugDiagnosticsPanel(QWidget *parent = nullptr);

    void setPeekAvailable(bool available);
    void showWhyNotReport(const quesail::WhyNotReport &report);
    void showPeekResult(const quesail::QueryResult &result);
    void setSliceBanner(const QString &varName, int writeCount, int readCount);
    void clearSliceBanner();
    void clearAll();
    void applyTheme();

    QString whyNotSummaryText() const;
    int whyNotRowCount() const;
    int peekRowCount() const;
    bool hasCulpritRow() const;

  signals:
    void whyNotRequested();
    void peekRequested(const QString &sql);
    void clearSliceRequested();

  private:
    QWidget *sliceBanner_ = nullptr;
    QLabel *sliceLabel_ = nullptr;
    QToolButton *clearSliceBtn_ = nullptr;

    QToolButton *whyNotBtn_ = nullptr;
    QLabel *whyNotSummary_ = nullptr;
    QStandardItemModel *whyNotModel_ = nullptr;
    QTreeView *whyNotView_ = nullptr;

    QLineEdit *peekInput_ = nullptr;
    QToolButton *peekBtn_ = nullptr;
    QLabel *peekStatus_ = nullptr;
    QStandardItemModel *peekModel_ = nullptr;
    QTreeView *peekView_ = nullptr;
    bool peekAvailable_ = false;
    bool culpritPresent_ = false;
};
