// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/oci_registry.hpp"
#include "quesail/types.hpp"

#include <QHash>
#include <QStringList>
#include <QWidget>
#include <cstdint>

class QEvent;
class QLabel;
class QPlainTextEdit;
class QSplitter;
class QTabWidget;
class QTableWidget;

namespace quesail::ui {

class PushButton;
class SingleLineStatusLabel;
class TextInput;

/**
 * OCI / Docker Registry V2 browser pane (Docker Registry, Harbor, GHCR, ACR).
 * Supports searchable repository catalog, tag list, manifest/index inspection,
 * docker pull command copy, and confirmed digest-based tag deletion.
 */
class OciRegistryPane final : public QWidget {
    Q_OBJECT
public:
    explicit OciRegistryPane(const quesail::ConnectionProfile &profile, QWidget *parent = nullptr);
    ~OciRegistryPane() override;

    void refreshRepositories();

protected:
    void changeEvent(QEvent *event) override;

private:
    void applyThemeVisuals();
    void applyRepoFilter();
    void setStatusMessage(const QString &message);
    QString selectedRepository() const;
    QString selectedTag() const;
    void loadTagsForRepository(const QString &repo);
    void loadSelectedManifest();
    void copySelectedDockerPull();
    void deleteSelectedTag();
    void confirmAndDeleteDigest(const QString &repo, const QString &tag, const QString &digest);
    void renderManifestSummary(const QString &repo,
                               const QString &tag,
                               const quesail::OciManifestSummary &summary);
    void updateTagRowSummary(const QString &repo,
                             const QString &tag,
                             const quesail::OciManifestSummary &summary);
    void clearDetailViews();

    quesail::ConnectionProfile profile_;
    QStringList allRepositories_;
    QString currentRepo_;
    QHash<QString, quesail::OciManifestSummary> manifestCache_;
    std::uint64_t reposGen_ = 0;
    std::uint64_t tagsGen_ = 0;
    std::uint64_t manifestGen_ = 0;

    QSplitter *mainSplitter_ = nullptr;
    QSplitter *rightSplitter_ = nullptr;
    TextInput *repoFilterInput_ = nullptr;
    PushButton *refreshReposBtn_ = nullptr;
    QTableWidget *reposTable_ = nullptr;
    QLabel *repoCountLabel_ = nullptr;

    QLabel *currentRepoLabel_ = nullptr;
    PushButton *viewManifestBtn_ = nullptr;
    PushButton *copyPullBtn_ = nullptr;
    PushButton *deleteTagBtn_ = nullptr;
    QTableWidget *tagsTable_ = nullptr;

    QTabWidget *detailTabs_ = nullptr;
    QTableWidget *layersTable_ = nullptr;
    QPlainTextEdit *manifestJsonEdit_ = nullptr;
    SingleLineStatusLabel *statusLabel_ = nullptr;
};

} // namespace quesail::ui
