// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "types.hpp"

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVector>
#include <optional>

namespace quesail {

/**
 * Parsed HTTP WWW-Authenticate Bearer challenge returned by an OCI/Docker Registry V2 endpoint.
 */
struct WwwAuthBearerChallenge {
    QString realm;
    QString service;
    QString scope;
};

/**
 * Single layer entry from a Docker v2 schema2 or OCI image manifest.
 */
struct OciLayerInfo {
    QString digest;
    QString mediaType;
    qint64 sizeBytes = 0;
};

/**
 * Single platform manifest entry from a Docker manifest list or OCI image index.
 */
struct OciPlatformInfo {
    QString os;
    QString architecture;
    QString variant;
    QString digest;
    qint64 sizeBytes = 0;
};

/**
 * Parsed summary of an OCI / Docker Registry manifest or multi-arch image index.
 */
struct OciManifestSummary {
    QString digest;
    QString mediaType;
    QString configDigest;
    qint64 totalSizeBytes = 0;
    bool isIndex = false;
    QVector<OciLayerInfo> layers;
    QVector<OciPlatformInfo> platforms;
    QString prettyJson;
};

/**
 * Result of a mutating OCI Registry V2 operation (e.g. manifest deletion).
 */
struct OciOpResult {
    bool ok = false;
    QString message;
    QString error;
};

/**
 * Builds the normalized Registry V2 base URL (scheme + host + non-default port + optional path prefix).
 * Omits default ports (:443 for https, :80 for http) and strips trailing slashes or /v2 suffix.
 */
QString buildOciRegistryBaseUrl(const ConnectionProfile &profile);

/**
 * Parses a Bearer challenge from an HTTP WWW-Authenticate header value.
 * Returns std::nullopt if no Bearer scheme with a non-empty realm is present.
 */
std::optional<WwwAuthBearerChallenge> parseWwwAuthenticateBearer(const QByteArray &headerValue);

/**
 * Parses the JSON payload of GET /v2/_catalog into a sorted, deduplicated repository list.
 */
QStringList parseOciCatalogJson(const QByteArray &json);

/**
 * Parses the JSON payload of GET /v2/<repo>/tags/list into a sorted, deduplicated tag list.
 */
QStringList parseOciTagsJson(const QByteArray &json);

/**
 * Parses a Docker v2 schema2 manifest, OCI image manifest v1, Docker manifest list,
 * or OCI image index JSON payload into an OciManifestSummary.
 */
OciManifestSummary parseOciManifestJson(const QByteArray &json,
                                        const QString &digestHeader = {},
                                        int maxPrettyBytes = 256 * 1024);

/**
 * Formats a `docker pull` command for the given registry profile, repository, and tag/digest.
 * Strips URL scheme and omits default :443 / :80 ports.
 */
QString buildDockerPullCommand(const ConnectionProfile &profile,
                               const QString &repo,
                               const QString &tag);

/**
 * Checks connectivity against GET /v2/ with automatic 401 Bearer token exchange.
 * Uses profile.user / profile.password in memory only; never logs or persists credentials.
 */
bool testOciRegistryConnection(const ConnectionProfile &profile,
                               QString *infoOut = nullptr,
                               QString *errorOut = nullptr,
                               int timeoutMs = 6000);

/**
 * Lists repositories via GET /v2/_catalog?n=<maxRepos>.
 */
QStringList listOciRepositories(const ConnectionProfile &profile,
                                int maxRepos = 500,
                                QString *errorOut = nullptr);

/**
 * Lists tags for a repository via GET /v2/<repo>/tags/list.
 */
QStringList listOciTags(const ConnectionProfile &profile,
                        const QString &repo,
                        QString *errorOut = nullptr);

/**
 * Fetches and summarizes a manifest via GET /v2/<repo>/manifests/<reference>.
 */
OciManifestSummary fetchOciManifest(const ConnectionProfile &profile,
                                    const QString &repo,
                                    const QString &reference,
                                    QString *errorOut = nullptr);

/**
 * Deletes a manifest by digest via DELETE /v2/<repo>/manifests/<digest>.
 */
OciOpResult deleteOciManifest(const ConnectionProfile &profile,
                              const QString &repo,
                              const QString &digest);

} // namespace quesail
