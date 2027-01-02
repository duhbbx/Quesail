#pragma once

#include <Qt>

enum ItemRole {
    ProfileRole = Qt::UserRole,
    CatalogRole = Qt::UserRole + 2,
    LoadedRole,
    RequestRole,
    GroupRole,
    ConnectedRole,
    MutedIconRole,
    NavigationOrderRole,
    DatabaseArtworkRole,
    CatalogTruncatedRole,
    NavigationCountRole,
    NavigationCommentRole,
    PrefetchedCountRole,
    GroupOpenCountRole,
    CatalogFilteredOutRole,
    ChunkGenRole,
    CatalogCacheUpdatedMsRole,
    CatalogSwrPendingRole,
    CatalogForceStandardOnceRole,
    ServerSearchResultRole,
    GlobalSectionRole
};
