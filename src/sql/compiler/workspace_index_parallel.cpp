// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/workspace_index.hpp"
#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <fstream>
#include <limits>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#if defined(__MINGW32__) && defined(__GNUC__) && __GNUC__ < 9
#define QUESAIL_SQL_NO_STD_FILESYSTEM 1
#else
#include <filesystem>
#endif

namespace quesail::sql::compiler {
namespace {

std::string lowerAsciiParallel(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) out.push_back(static_cast<char>(std::tolower(c)));
  return out;
}

std::size_t resolveWorkerCount(std::size_t requested, std::size_t taskCount) noexcept {
  if (taskCount == 0U) return 0U;
  std::size_t workers = requested;
  if (workers == 0U) {
    const std::size_t hw = static_cast<std::size_t>(std::thread::hardware_concurrency());
    workers = std::clamp<std::size_t>(hw == 0U ? 1U : hw, 1U, 8U);
  } else {
    workers = std::clamp<std::size_t>(workers, 1U, 64U);
  }
  return std::min(workers, taskCount);
}

#ifndef QUESAIL_SQL_NO_STD_FILESYSTEM
std::string pathToFileUriParallel(const std::filesystem::path &path) {
  std::error_code ec;
  std::filesystem::path norm = std::filesystem::weakly_canonical(path, ec);
  if (ec) norm = path.lexically_normal();
  std::string generic = norm.generic_string();
  if (generic.empty()) return {};
  if (generic.front() == '/') return "file://" + generic;
  return "file:///" + generic;
}

bool isSqlExtensionParallel(const std::filesystem::path &p) {
  return lowerAsciiParallel(p.extension().string()) == ".sql";
}

bool isSkippedDirParallel(const std::string &name) {
  if (name.empty() || name == "." || name == "..") return false;
  if (name.front() == '.') return true;
  const std::string low = lowerAsciiParallel(name);
  return low == "node_modules" || low == "build" || low == "target" || low == "dist" ||
         low == "__pycache__";
}

bool isPathWithinRoot(const std::filesystem::path &target,
                      const std::filesystem::path &canonicalRoot) {
  auto rIt = canonicalRoot.begin();
  auto tIt = target.begin();
  for (; rIt != canonicalRoot.end(); ++rIt, ++tIt) {
    if (tIt == target.end() || *rIt != *tIt) return false;
  }
  return true;
}

std::int64_t fileMtimeNsParallel(const std::filesystem::path &p, std::error_code &ec) {
  const auto ftime = std::filesystem::last_write_time(p, ec);
  if (ec) return 0;
  const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(ftime.time_since_epoch());
  return static_cast<std::int64_t>(ns.count());
}
#endif

} // namespace

WorkspaceScanStats SqlWorkspaceStubIndex::upsertDocumentsParallel(
    const std::vector<ParallelIndexBatchItem> &items,
    std::size_t workerCount) {
  WorkspaceScanStats stats;
  if (items.empty()) return stats;

  // Deduplicate by URI (last occurrence wins to match sequential upsertDocument).
  std::unordered_map<std::string_view, std::size_t> lastIndexByUri;
  lastIndexByUri.reserve(items.size());
  for (std::size_t i = 0; i < items.size(); ++i) {
    if (items[i].uri.empty()) {
      ++stats.skippedFiles;
      continue;
    }
    lastIndexByUri[items[i].uri] = i;
  }

  std::vector<std::size_t> order;
  order.reserve(lastIndexByUri.size());
  for (const auto &kv : lastIndexByUri) {
    order.push_back(kv.second);
  }
  std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
    return items[a].uri < items[b].uri;
  });

  stats.scannedFiles = order.size();
  if (order.empty()) return stats;

  struct WorkSlot {
    const ParallelIndexBatchItem *item = nullptr;
    std::string_view clampedSql;
    std::uint64_t contentHash = 0;
    bool needsParse = true;
    bool failed = false;
    std::vector<WorkspaceReferenceHit> hits;
  };

  const WorkspaceObjectMetadata emptyMeta;
  std::vector<WorkSlot> slots(order.size());
  for (std::size_t i = 0; i < order.size(); ++i) {
    const ParallelIndexBatchItem &item = items[order[i]];
    WorkSlot &slot = slots[i];
    slot.item = &item;
    slot.clampedSql = item.sql.size() > maxDocBytes_
                          ? std::string_view(item.sql.data(), maxDocBytes_)
                          : std::string_view(item.sql);
    slot.contentHash = computeDocumentHash(
        slot.clampedSql, item.docKind, item.dialect, item.options.extension, emptyMeta);
  }

  std::vector<std::size_t> parseIndices;
  parseIndices.reserve(slots.size());
  {
    std::lock_guard<std::mutex> lock(mutex_);
    for (std::size_t i = 0; i < slots.size(); ++i) {
      const auto it = docs_.find(slots[i].item->uri);
      if (it != docs_.end() && it->second.contentHash == slots[i].contentHash) {
        slots[i].needsParse = false;
      } else {
        parseIndices.push_back(i);
      }
    }
  }

  auto runParseBatch = [&](const std::vector<std::size_t> &indices) {
    if (indices.empty()) return;
    auto parseOne = [&](std::size_t slotIdx) {
      WorkSlot &slot = slots[slotIdx];
      try {
        slot.hits = parseDocumentHits(slot.item->uri,
                                      slot.item->docKind,
                                      slot.item->dialect,
                                      slot.item->options,
                                      slot.clampedSql);
        slot.failed = false;
      } catch (...) {
        slot.hits.clear();
        slot.failed = true;
      }
    };

    const std::size_t threadCount = resolveWorkerCount(workerCount, indices.size());
    if (threadCount <= 1U) {
      for (std::size_t slotIdx : indices) {
        parseOne(slotIdx);
      }
      return;
    }

    std::atomic<std::size_t> nextIdx{0};
    std::vector<std::thread> workers;
    workers.reserve(threadCount);
    for (std::size_t t = 0; t < threadCount; ++t) {
      workers.emplace_back([&]() {
        for (;;) {
          const std::size_t pos = nextIdx.fetch_add(1U, std::memory_order_relaxed);
          if (pos >= indices.size()) break;
          parseOne(indices[pos]);
        }
      });
    }
    for (auto &w : workers) {
      w.join();
    }
  };

  runParseBatch(parseIndices);

  // Merge in deterministic URI-sorted order so LRU eviction and index contents match single-threaded runs.
  std::vector<std::size_t> retryIndices;
  for (int attempt = 0; attempt < 2; ++attempt) {
    retryIndices.clear();
    {
      std::lock_guard<std::mutex> lock(mutex_);
      for (std::size_t i = 0; i < slots.size(); ++i) {
        WorkSlot &slot = slots[i];
        const ParallelIndexBatchItem &item = *slot.item;
        const auto existing = docs_.find(item.uri);
        if (existing != docs_.end() && existing->second.contentHash == slot.contentHash) {
          existing->second.stamp = nextStamp_++;
          if (item.mtimeNs != 0 || item.byteSize != 0) {
            existing->second.mtimeNs = item.mtimeNs;
            existing->second.byteSize = item.byteSize;
          }
          if (attempt == 0) ++stats.cacheHitFiles;
          continue;
        }
        if (!slot.needsParse) {
          // Concurrent writer changed this URI between snapshot and merge.
          if (attempt == 0) {
            slot.needsParse = true;
            retryIndices.push_back(i);
            continue;
          }
          ++stats.skippedFiles;
          continue;
        }
        if (slot.failed) {
          ++stats.skippedFiles;
          continue;
        }
        if (existing == docs_.end() && docs_.size() >= maxDocuments_) {
          std::string evictUri;
          std::uint64_t oldest = std::numeric_limits<std::uint64_t>::max();
          for (const auto &kv : docs_) {
            if (kv.second.stamp < oldest) {
              oldest = kv.second.stamp;
              evictUri = kv.first;
            }
          }
          if (!evictUri.empty()) docs_.erase(evictUri);
        }

        StubEntry entry;
        entry.uri = item.uri;
        entry.docKind = item.docKind;
        entry.dialect = item.dialect;
        entry.extension = item.options.extension;
        entry.contentHash = slot.contentHash;
        entry.mtimeNs = item.mtimeNs;
        entry.byteSize = item.byteSize;
        entry.stamp = nextStamp_++;
        if (item.docKind == WorkspaceDocKind::DatabaseView ||
            item.docKind == WorkspaceDocKind::DatabaseRoutine ||
            item.docKind == WorkspaceDocKind::DatabaseTrigger) {
          entry.metadata.definition = std::string(slot.clampedSql);
        }
        entry.hits = std::move(slot.hits);
        docs_[item.uri] = std::move(entry);
        ++stats.reparsedFiles;
      }
    }
    if (retryIndices.empty()) break;
    runParseBatch(retryIndices);
  }

  return stats;
}

WorkspaceScanStats SqlWorkspaceStubIndex::indexDirectoryParallel(
    const std::string &rootPath,
    Dialect dialect,
    const LanguageOptions &options,
    const WorkspaceScanOptions &scanOptions,
    std::size_t workerCount) {
#ifdef QUESAIL_SQL_NO_STD_FILESYSTEM
  (void)workerCount;
  return scanDirectory(rootPath, dialect, scanOptions, options);
#else
  WorkspaceScanStats stats;
  if (rootPath.empty()) return stats;

  std::error_code ec;
  const std::filesystem::path rawRoot(rootPath);
  if (!std::filesystem::exists(rawRoot, ec) || !std::filesystem::is_directory(rawRoot, ec)) {
    return stats;
  }

  std::filesystem::path canonicalRoot = std::filesystem::canonical(rawRoot, ec);
  if (ec) {
    ec.clear();
    canonicalRoot = std::filesystem::weakly_canonical(rawRoot, ec);
    ec.clear();
  }

  std::string rootUriPrefix = pathToFileUriParallel(canonicalRoot);
  if (!rootUriPrefix.empty() && rootUriPrefix.back() != '/') rootUriPrefix.push_back('/');

  struct CandidateFile {
    std::filesystem::path path;
    std::string uri;
    std::uint64_t byteSize = 0;
    std::int64_t mtimeNs = 0;
  };
  std::vector<CandidateFile> candidates;

  std::filesystem::recursive_directory_iterator it(
      rawRoot, std::filesystem::directory_options::skip_permission_denied, ec);
  const std::filesystem::recursive_directory_iterator end;

  while (it != end && !ec) {
    const std::filesystem::directory_entry &de = *it;
    const std::filesystem::path &entryPath = de.path();
    const std::string fname = entryPath.filename().string();

    std::error_code symEc;
    const bool isSym = de.is_symlink(symEc);
    if (symEc) {
      it.increment(ec);
      continue;
    }

    if (isSym) {
      const std::filesystem::path resolved = std::filesystem::canonical(entryPath, symEc);
      if (symEc || !isPathWithinRoot(resolved, canonicalRoot)) {
        it.disable_recursion_pending();
        it.increment(ec);
        continue;
      }
    }

    std::error_code typeEc;
    if (de.is_directory(typeEc) && !typeEc) {
      if (static_cast<std::size_t>(it.depth()) >= scanOptions.maxDepth ||
          isSkippedDirParallel(fname)) {
        it.disable_recursion_pending();
      }
      it.increment(ec);
      continue;
    }

    typeEc.clear();
    if (!de.is_regular_file(typeEc) || typeEc || !isSqlExtensionParallel(entryPath)) {
      it.increment(ec);
      continue;
    }

    std::error_code statEc;
    const std::uint64_t fsize = static_cast<std::uint64_t>(de.file_size(statEc));
    if (statEc) {
      ++stats.skippedFiles;
      it.increment(ec);
      continue;
    }
    const std::int64_t mtime = fileMtimeNsParallel(entryPath, statEc);
    statEc.clear();

    CandidateFile cf;
    cf.path = entryPath;
    cf.uri = pathToFileUriParallel(entryPath);
    cf.byteSize = fsize;
    cf.mtimeNs = mtime;
    candidates.push_back(std::move(cf));
    it.increment(ec);
  }

  // Deterministic URI sort guarantees identical maxFiles cutoffs and LRU behavior across runs.
  std::sort(candidates.begin(), candidates.end(), [](const CandidateFile &a, const CandidateFile &b) {
    return a.uri < b.uri;
  });

  std::unordered_set<std::string> seenUris;
  std::vector<CandidateFile> toRead;
  toRead.reserve(std::min(candidates.size(), scanOptions.maxFiles));

  {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto &cf : candidates) {
      if (stats.scannedFiles >= scanOptions.maxFiles) {
        ++stats.skippedFiles;
        continue;
      }
      ++stats.scannedFiles;

      if (cf.byteSize > scanOptions.maxFileBytes) {
        ++stats.skippedFiles;
        continue;
      }

      seenUris.insert(cf.uri);
      const auto found = docs_.find(cf.uri);
      if (found != docs_.end() &&
          found->second.docKind == WorkspaceDocKind::ScriptFile &&
          found->second.dialect == dialect &&
          found->second.extension == options.extension &&
          found->second.mtimeNs != 0 &&
          found->second.mtimeNs == cf.mtimeNs &&
          found->second.byteSize == cf.byteSize) {
        found->second.stamp = nextStamp_++;
        ++stats.cacheHitFiles;
        continue;
      }

      toRead.push_back(std::move(cf));
    }
  }

  std::vector<ParallelIndexBatchItem> batch;
  batch.reserve(toRead.size());
  for (auto &cf : toRead) {
    std::ifstream fileIn(cf.path, std::ios::binary);
    if (!fileIn) {
      ++stats.skippedFiles;
      continue;
    }
    std::string content(static_cast<std::size_t>(cf.byteSize), '\0');
    if (cf.byteSize > 0U &&
        !fileIn.read(&content[0], static_cast<std::streamsize>(cf.byteSize))) {
      ++stats.skippedFiles;
      continue;
    }

    ParallelIndexBatchItem item;
    item.uri = std::move(cf.uri);
    item.docKind = WorkspaceDocKind::ScriptFile;
    item.dialect = dialect;
    item.sql = std::move(content);
    item.options = options;
    item.mtimeNs = cf.mtimeNs;
    item.byteSize = cf.byteSize;
    batch.push_back(std::move(item));
  }

  if (!batch.empty()) {
    const WorkspaceScanStats batchStats = upsertDocumentsParallel(batch, workerCount);
    stats.reparsedFiles += batchStats.reparsedFiles;
    stats.cacheHitFiles += batchStats.cacheHitFiles;
    stats.skippedFiles += batchStats.skippedFiles;
  }

  // Prune deleted ScriptFile entries rooted under rootPath.
  {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto mapIt = docs_.begin(); mapIt != docs_.end();) {
      if (mapIt->second.docKind == WorkspaceDocKind::ScriptFile &&
          !rootUriPrefix.empty() &&
          mapIt->first.compare(0, rootUriPrefix.size(), rootUriPrefix) == 0 &&
          seenUris.count(mapIt->first) == 0U) {
        mapIt = docs_.erase(mapIt);
        ++stats.removedFiles;
      } else {
        ++mapIt;
      }
    }
  }

  return stats;
#endif
}

} // namespace quesail::sql::compiler
