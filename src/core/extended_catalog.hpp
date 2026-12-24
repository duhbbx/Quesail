#pragma once
#include "quesail/catalog.hpp"
#include "quesail/metadata_cache.hpp"
namespace quesail {
CatalogResult loadExtendedCatalog(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
QVector<bool> countOlapCatalogFolders(Database&, const ConnectionProfile&, const QVector<CatalogNode>&,
                                      QVector<CatalogChildCount>&, bool showSystemObjects,
                                      const Cancellation& cancel, const Cancellation& readToken);
MetadataSnapshot collectExtendedMetadata(Database&, const ConnectionProfile&, const QString&, const Cancellation&, bool searchOnly);
QString extendedPreview(const ConnectionProfile&, const CatalogNode&);
QString extendedDefinition(const ConnectionProfile&, const CatalogNode&);
}
