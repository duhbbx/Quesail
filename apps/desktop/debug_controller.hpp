#pragma once
#include "quesail/debug_input_suggester.hpp"
#include "quesail/debug_why_not.hpp"
#include "quesail/debugger.hpp"
#include <QObject>
#include <QThread>
struct DebugSampleResult {
    QMap<QString, QVector<QVariant>> values;
    QString error;
};
Q_DECLARE_METATYPE(DebugSampleResult)
class DebugController final : public QObject {
    Q_OBJECT
  public:
    explicit DebugController(QObject *parent = nullptr);
    ~DebugController() override;
    bool busy() const { return busy_; }
    bool active() const { return active_; }
    void inspect(quesail::ConnectionProfile, const quesail::CatalogNode &,
                 bool mysqlTestCopy = false);
    void start(quesail::DebugStart, QVector<quesail::DebugBreakpoint>,
               QStringList);
    void advance(quesail::DebugCommand);
    void refresh(int, QVector<quesail::DebugBreakpoint>, QStringList);
    void stop();
    void execute(quesail::ConnectionProfile, QString);
    void sampleInputs(quesail::ConnectionProfile, QString defaultSchema,
                      QVector<quesail::DebugColumnReference>);
    void diagnoseWhyNot(quesail::ConnectionProfile, QString defaultSchema,
                        QString statementSql,
                        QVector<quesail::DebugVariable>);
    void peekTransaction(QString sql);
  signals:
    void capabilitiesReady(const quesail::DebugCapabilities &);
    void snapshotReady(const quesail::DebugSnapshot &);
    void operationChanged(bool);
    void executionStarted();
    void executionReady(const quesail::QueryResult &);
    void inputSamplesReady(const DebugSampleResult &);
    void whyNotReady(const quesail::WhyNotReport &);
    void peekReady(const quesail::QueryResult &);
    void failed(const QString &);

  private:
    QThread thread_;
    QObject *worker_;
    std::unique_ptr<quesail::DebugSession> session_; // Only accessed on worker.
    quesail::Cancellation cancel_ = quesail::cancellation(),
                          targetCancel_ = quesail::cancellation();
    bool busy_ = false, active_ = false, stopping_ = false;
    void task(std::function<void()>);
    void deliver(quesail::DebugSnapshot);
};
