// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "git_repo_registry.hpp"

#include "quesail/local_store.hpp"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>

namespace {

constexpr const char *kRegistryKey = "git-script-repositories";
constexpr int kMaxMountedRepos = 50;

QString cleanRepoPath(const QString &path) {
    if (path.trimmed().isEmpty())
        return {};
    const QFileInfo info(path.trimmed());
    const QString canon = info.canonicalFilePath();
    return QDir::cleanPath(canon.isEmpty() ? info.absoluteFilePath() : canon);
}

QJsonObject readRegistryObj(const QString &dataDirectory) {
    if (dataDirectory.trimmed().isEmpty())
        return {};
    try {
        const auto bytes = quesail::localDocument(quesail::localStorePath(dataDirectory), QLatin1String(kRegistryKey));
        if (!bytes)
            return {};
        const QJsonDocument doc = QJsonDocument::fromJson(*bytes);
        return doc.isObject() ? doc.object() : QJsonObject{};
    } catch (...) {
        return {};
    }
}

void writeRegistryObj(const QString &dataDirectory, const QJsonObject &obj) {
    if (dataDirectory.trimmed().isEmpty())
        return;
    try {
        quesail::LocalStore store(quesail::localStorePath(dataDirectory));
        store.putDocument(QLatin1String(kRegistryKey), QJsonDocument(obj).toJson(QJsonDocument::Compact));
    } catch (...) {
        // Non-fatal persistence failure.
    }
}

} // namespace

QVector<MountedGitRepo> loadMountedGitRepos(const QString &dataDirectory) {
    QVector<MountedGitRepo> repos;
    const QJsonObject root = readRegistryObj(dataDirectory);
    const QJsonArray arr = root.value(QStringLiteral("repos")).toArray();
    for (const QJsonValue &val : arr) {
        if (!val.isObject())
            continue;
        const QJsonObject o = val.toObject();
        const QString p = cleanRepoPath(o.value(QStringLiteral("path")).toString());
        if (p.isEmpty())
            continue;
        QString label = o.value(QStringLiteral("label")).toString().trimmed();
        if (label.isEmpty())
            label = QFileInfo(p).fileName();
        repos.append(MountedGitRepo{p, label});
        if (int(repos.size()) >= kMaxMountedRepos)
            break;
    }
    return repos;
}

void saveMountedGitRepos(const QString &dataDirectory,
                         const QVector<MountedGitRepo> &repos,
                         const QString &activeRepoPath) {
    QJsonArray arr;
    for (int i = 0; i < int(repos.size()) && i < kMaxMountedRepos; ++i) {
        const QString p = cleanRepoPath(repos.at(i).path);
        if (p.isEmpty())
            continue;
        QJsonObject o;
        o.insert(QStringLiteral("path"), p);
        o.insert(QStringLiteral("label"), repos.at(i).label.trimmed().isEmpty()
                                              ? QFileInfo(p).fileName()
                                              : repos.at(i).label.trimmed());
        arr.append(o);
    }
    QJsonObject root;
    root.insert(QStringLiteral("version"), 1);
    root.insert(QStringLiteral("repos"), arr);
    root.insert(QStringLiteral("activePath"), cleanRepoPath(activeRepoPath));
    writeRegistryObj(dataDirectory, root);
}

QString loadActiveGitRepoPath(const QString &dataDirectory) {
    return cleanRepoPath(readRegistryObj(dataDirectory).value(QStringLiteral("activePath")).toString());
}

void addMountedGitRepo(const QString &dataDirectory,
                       const QString &repoPath,
                       const QString &label) {
    const QString clean = cleanRepoPath(repoPath);
    if (clean.isEmpty())
        return;
    QVector<MountedGitRepo> repos = loadMountedGitRepos(dataDirectory);
    repos.erase(std::remove_if(repos.begin(), repos.end(), [&](const MountedGitRepo &r) {
                    return cleanRepoPath(r.path) == clean;
                }),
                repos.end());
    MountedGitRepo next;
    next.path = clean;
    next.label = label.trimmed().isEmpty() ? QFileInfo(clean).fileName() : label.trimmed();
    repos.prepend(next);
    while (int(repos.size()) > kMaxMountedRepos)
        repos.removeLast();
    saveMountedGitRepos(dataDirectory, repos, clean);
}

void removeMountedGitRepo(const QString &dataDirectory, const QString &repoPath) {
    const QString clean = cleanRepoPath(repoPath);
    if (clean.isEmpty())
        return;
    QVector<MountedGitRepo> repos = loadMountedGitRepos(dataDirectory);
    repos.erase(std::remove_if(repos.begin(), repos.end(), [&](const MountedGitRepo &r) {
                    return cleanRepoPath(r.path) == clean;
                }),
                repos.end());
    const QString active = loadActiveGitRepoPath(dataDirectory);
    const QString nextActive = (active == clean)
                                   ? (repos.isEmpty() ? QString() : repos.first().path)
                                   : active;
    saveMountedGitRepos(dataDirectory, repos, nextActive);
}

void setActiveGitRepoPath(const QString &dataDirectory, const QString &repoPath) {
    if (dataDirectory.trimmed().isEmpty())
        return;
    const QString clean = cleanRepoPath(repoPath);
    try {
        quesail::LocalStore store(quesail::localStorePath(dataDirectory));
        QJsonObject root;
        if (const auto bytes = store.document(QLatin1String(kRegistryKey))) {
            const QJsonDocument doc = QJsonDocument::fromJson(*bytes);
            if (doc.isObject())
                root = doc.object();
        }
        if (root.isEmpty())
            root.insert(QStringLiteral("version"), 1);
        if (!root.contains(QStringLiteral("repos")))
            root.insert(QStringLiteral("repos"), QJsonArray{});
        root.insert(QStringLiteral("activePath"), clean);
        store.putDocument(QLatin1String(kRegistryKey), QJsonDocument(root).toJson(QJsonDocument::Compact));
    } catch (...) {
        // Non-fatal persistence failure.
    }
}
