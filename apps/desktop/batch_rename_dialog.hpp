#pragma once

#include "components.hpp"
#include "quesail/batch_object_rename.hpp"

#include <QStringList>
#include <QVector>

class QFrame;
class QLabel;
class QPushButton;
class QTableWidget;
class SqlReadOnlyView;

namespace quesail::ui {

class BatchRenameDialog final : public Dialog {
public:
    BatchRenameDialog(const ConnectionProfile &profile,
                      const QVector<CatalogNode> &nodes,
                      const QStringList &existingSiblingNames,
                      QWidget *parent = nullptr);

    const BatchRenamePlan &plan() const { return plan_; }

private:
    void applyPrefix();
    void applySuffix();
    void applyFindReplace();
    void resetNames();
    void rebuildPlan();
    void applyBannerTheme();
    QStringList currentTargetNames() const;

    ConnectionProfile profile_;
    QVector<CatalogNode> nodes_;
    QStringList existingSiblingNames_;
    BatchRenamePlan plan_;
    bool updatingTable_ = false;

    TextInput *prefixInput_ = nullptr;
    TextInput *suffixInput_ = nullptr;
    TextInput *findInput_ = nullptr;
    TextInput *replaceInput_ = nullptr;
    QTableWidget *table_ = nullptr;
    QFrame *banner_ = nullptr;
    QLabel *bannerText_ = nullptr;
    Button *previewToggle_ = nullptr;
    QWidget *previewWrap_ = nullptr;
    SqlReadOnlyView *previewView_ = nullptr;
    QPushButton *executeBtn_ = nullptr;
};

} // namespace quesail::ui
