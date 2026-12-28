// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"

#include <QString>

class QCheckBox;
class QComboBox;
class QLineEdit;
class QPlainTextEdit;
class QSpinBox;
class QWidget;

namespace quesail::ui {

struct JdbcFormFillTargets {
    DatabaseKind kind = DatabaseKind::Unknown;
    int defaultPort = 0;
    bool isManualJdbc = false;
    bool inUrlMode = false;

    QLineEdit *name = nullptr;
    QLineEdit *host = nullptr;
    QSpinBox *port = nullptr;
    QLineEdit *database = nullptr;
    QLineEdit *user = nullptr;
    QLineEdit *password = nullptr;
    QCheckBox *passwordless = nullptr;
    QCheckBox *tls = nullptr;
    QPlainTextEdit *jdbcUrl = nullptr;
    QComboBox *sqlDialect = nullptr;
    QLineEdit *hiveHttpPath = nullptr;
    QLineEdit *hivePrincipal = nullptr;
    QSpinBox *connectTimeout = nullptr;
    QComboBox *charset = nullptr;
    QPlainTextEdit *extraOptions = nullptr;
};

struct JdbcFormFillOutcome {
    bool ok = false;
    QString message;
    DatabaseKind detectedDriver = DatabaseKind::Unknown;
    QString sanitizedUrl;
};

// Non-destructively parses a JDBC URL and populates only missing/default form fields.
// Embedded plaintext credentials are extracted into empty user/password fields and
// always stripped from sanitizedUrl.
JdbcFormFillOutcome applyParsedJdbcUrlToMissingFields(const QString &rawUrl,
                                                      const JdbcFormFillTargets &targets);

// Opens a modal dialog for pasting a JDBC URL to parse-fill missing form fields.
QString promptJdbcUrlDialog(QWidget *parent, DatabaseKind kind);

} // namespace quesail::ui
