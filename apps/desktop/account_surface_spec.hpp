// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"
#include "quesail/server_accounts.hpp"

#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

enum class AccountModelFamily {
    RelationalRbac,
    DocumentWideColumnRbac,
    RedisAcl,
    KvConfigAcl,
    FileOrExternalIam,
};

struct AccountSurfaceSpec {
    AccountModelFamily family = AccountModelFamily::RelationalRbac;
    QString familyBadgeKey;
    QString descriptionText;
    QString permissionsSectionTitleKey;
    QString enableActionLabelKey;
    QString disableActionLabelKey;
    QString passwordActionLabelKey;
    QString externalActionLabelKey;
    QString roleQualifierPlaceholderKey;
    QString createUserLabelKey;
    QString principalUserKindLabelKey;
    QString roleInputPlaceholderKey;

    bool showTypeFilter = true;
    bool showExternalButton = false;
    bool showRealmSwitcher = false;
    bool showIgniteManagementBar = false;
    bool showPermissionEditor = true;
    bool supportsBatchPrivilegeMatrix = true;
    bool supportsDenyAction = false;
    bool supportsClonePermissions = true;
    bool supportsPermissionDiff = true;
    bool supportsPgRls = false;

    bool supportsHostOnCreate = false;
    bool usesPasswordOnCreate = true;
    bool requiresOldPasswordOnChange = false;
    bool usesPermanentSpaceOnCreate = false;
    bool supportsTablespaceQuotaOnCreate = false;
    bool isYashanTablespace = false;
    bool hasPermanentQuota = false;
    bool roleTablespaces = false;

    bool lowercaseOnRename = false;
    bool objectLoadAllowsEmptySchema = false;
    bool supportsRoleQualifier = false;
    bool includeUsersInRolePicker = false;
    bool readDetailsFromCatalogStatus = false;
    bool isIgnite3Details = false;
    bool isIgnite2Known = false;
    bool isEtcdV2 = false;
    bool isNacos = false;
    bool isWeaviate = false;
    bool isDremio = false;
    bool isInformix = false;
    bool isSqlServerDb = false;
    bool isSqlServerInstance = false;
    bool isOracle = false;
    bool isTeradata = false;
    bool isMySqlFamilyEngine = false;
    bool isCockroach = false;
    bool isMongo = false;
    bool isRedis = false;
    bool isImpala = false;
    bool isIgnite3 = false;
    bool isIgnite2 = false;
};

AccountSurfaceSpec accountSurfaceSpec(AccountEngine engine,
                                      DatabaseKind driver,
                                      AccountRealm realm = AccountRealm::Database);

QString accountScopeObjectPlaceholderKey(AccountScope scope);
QString accountGrantOptionLabelKey(AccountEngine engine, AccountScope scope);
QString accountRevokeButtonLabelKey(AccountEngine engine, AccountScope scope);
bool accountDelegationAllowedForPrincipal(AccountEngine engine,
                                          AccountScope scope,
                                          PrincipalKind principalKind);
QString buildBatchAccountChangePreview(const ConnectionProfile &profile,
                                       const QVector<ServerAccountChange> &changes);
QVector<AccountEngine> allAccountEngines();

} // namespace quesail
