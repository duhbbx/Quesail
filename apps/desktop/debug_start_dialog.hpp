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

MySqlDebugLaunchResult showMySqlDebugStartDialog(
    QWidget *parent, DebugController *controller,
    const quesail::ConnectionProfile &activeProfile, const QString &dbName,
    const quesail::SourceDefinition &definition, bool defaultRecordTrace);
