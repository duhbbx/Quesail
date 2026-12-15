#pragma once

#include <QString>
#include <QStringList>

class QWidget;

// Selects a local private key.
QString chooseSshKey(QWidget *parent, const QString &current = {}, const QString &action = {});
QStringList discoverSshPrivateKeys(const QString &sshDirectory);
