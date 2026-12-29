// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database.hpp"
#include <QString>
#include <memory>

namespace quesail {

struct LmdbMetaSummary {
    bool valid = false;
    quint32 magic = 0;
    quint32 version = 0;
    quint64 mapSize = 0;
    quint64 lastPageNo = 0;
    quint64 txId = 0;
    QString error;
};

struct BadgerDirSummary {
    bool valid = false;
    int sstCount = 0;
    int vlogCount = 0;
    bool hasManifest = false;
    qint64 totalBytes = 0;
    QString error;
};

LmdbMetaSummary inspectLmdbMetaFile(const QString &path);
BadgerDirSummary inspectBadgerDirectory(const QString &path);
std::unique_ptr<Database> connectLocalKv(const ConnectionProfile &profile);

} // namespace quesail
