#pragma once

#include "quesail/debugger.hpp"
#include <QString>
#include <QVariant>
#include <QVector>

class DebugController;
class QWidget;

struct MySqlDebugLaunchResult {
    bool accepted = false;
    bool switchDbRequested = false;
    bool recordTrace = false;
    QVector<QVariant> arguments;
    QString invocationSummary;
};

struct NativeDebugLaunchResult {
    bool accepted = false;
    QString invocation;
    bool inContext = false;
    QString attachId;
    QString attachNode;
    int attachPort = 0;
    int targetPid = 0;
};

MySqlDebugLaunchResult showMySqlDebugStartDialog(
    QWidget *parent, DebugController *controller,
    const quesail::ConnectionProfile &activeProfile, const QString &dbName,
    const quesail::SourceDefinition &definition, bool defaultRecordTrace);

NativeDebugLaunchResult showNativeDebugStartDialog(
    QWidget *parent, DebugController *controller,
    const quesail::ConnectionProfile &profile,
    const quesail::DebugCapabilities &capabilities,
    const quesail::SourceDefinition &definition);
