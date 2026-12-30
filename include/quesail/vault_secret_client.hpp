// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cloud_auth.hpp"

namespace quesail {

struct ConnectionProfile;

/// Returns true if the Vault path targets Database Secrets Engine credentials
/// (e.g., `database/creds/<role>` or `database/static-creds/<role>`).
bool isVaultDatabaseCredsPath(const QString &path);

/// Resolves a HashiCorp Vault secret directly over HTTP/HTTPS (no `vault` CLI required).
/// Supports Token / AppRole / Userpass auth, Enterprise `X-Vault-Namespace`,
/// KV v1/v2 auto-detection, and Database Secrets Engine dynamic/static creds with lease caching.
SecretResolutionResult resolveVaultSecretHttp(const SecretReference &ref,
                                              const Cancellation &cancel = cancellation(),
                                              int timeoutMs = 10000,
                                              bool useLeaseCache = true);

/// Drops any cached dynamic credential lease for the given reference (scrubbing memory).
void invalidateVaultLeaseCache(const SecretReference &ref);

/// Drops and scrubs all cached dynamic credential leases and Vault login tokens.
void clearVaultLeaseCache();

/// Builds a SecretReference for a transport field URI (SSH/TLS), inheriting Vault
/// endpoint and authentication context from `baseRef` when applicable.
SecretReference inheritVaultSecretReference(const QString &uri, const SecretReference &baseRef);

/// Resolves external secret URIs configured on SSH (password, passphrase, jump hops)
/// and SSL keystore password into session memory. Throws std::runtime_error on failure.
void resolveTransportExternalSecrets(ConnectionProfile &profile,
                                     const Cancellation &cancel = cancellation(),
                                     int timeoutMs = 10000);

} // namespace quesail
