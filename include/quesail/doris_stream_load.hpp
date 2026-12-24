// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/types.hpp"

#include <QByteArray>
#include <QList>
#include <QPair>
#include <QString>
#include <QUrl>

namespace quesail {

enum class DorisStreamLoadFormat {
    Csv,
    Json,
    JsonLines
};

struct DorisStreamLoadRequest {
    QString host;
    int httpPort = 8030;
    bool useHttps = false;
    QString database;
    QString table;
    QString label;
    DorisStreamLoadFormat format = DorisStreamLoadFormat::Csv;
    QString columnSeparator = QStringLiteral(",");
    QString lineDelimiter = QStringLiteral("\\n");
    QString columnsMapping;
    bool stripOuterArray = true;
    bool strictMode = false;
    double maxFilterRatio = 0.0;
    int timeoutSeconds = 300;
    QString filePath;
    QByteArray payload;
};

struct DorisStreamLoadResult {
    bool success = false;
    bool cancelled = false;
    int httpStatus = 0;
    QString txnId;
    QString label;
    QString status;
    QString message;
    QString errorUrl;
    QString rawResponse;
    qint64 numberTotalRows = 0;
    qint64 numberLoadedRows = 0;
    qint64 numberFilteredRows = 0;
    qint64 numberUnselectedRows = 0;
    qint64 loadBytes = 0;
    qint64 loadTimeMs = 0;
};

QUrl buildDorisStreamLoadUrl(const DorisStreamLoadRequest &req);
QList<QPair<QByteArray, QByteArray>> buildDorisStreamLoadHeaders(const DorisStreamLoadRequest &req);
QString buildDorisStreamLoadCurlPreview(const DorisStreamLoadRequest &req, const QString &user);
DorisStreamLoadResult parseDorisStreamLoadResponse(const QByteArray &body, int httpStatus);
DorisStreamLoadResult executeDorisStreamLoad(const ConnectionProfile &profile,
                                             const DorisStreamLoadRequest &req,
                                             const Cancellation &cancel = {});

} // namespace quesail
