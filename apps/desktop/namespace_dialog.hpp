#pragma once
#include "components.hpp"
#include "quesail/query_service.hpp"
class QLabel;
class SqlReadOnlyView;
namespace quesail::ui { class DropImpactPanel; }
class NamespaceDialog final : public quesail::ui::Dialog {
  Q_OBJECT
public:
  NamespaceDialog(const quesail::ConnectionProfile &, quesail::NamespaceKind,
                  quesail::QueryService &, QWidget *parent = nullptr, const QString &keyspace = {});
  quesail::NamespaceDraft draft() const;
  bool partialResult() const { return partial_; }
  void accept() override;
  void reject() override;

private:
  quesail::ConnectionProfile profile_;
  quesail::NamespaceKind kind_;
  quesail::QueryService &service_;
  quesail::NamespaceOptions options_;
  QString optionsId_, createId_;
  const QString keyspace_;
  quesail::ui::TextInput *firstCollection_ = nullptr;
  quesail::ui::MultiLineInput *replication_ = nullptr;
  quesail::ui::CheckBox *durableWrites_ = nullptr;
  bool loading_ = false, applying_ = false, partial_ = false;
  bool pathEditedByUser_ = false;
  QWidget *form_;
  quesail::ui::TextInput *name_, *path_;
  quesail::ui::Select *owner_, *charset_, *collation_;
  quesail::ui::Select *sqlCompatibility_ = nullptr;
  quesail::ui::TextInput *password_, *confirmPassword_;
  quesail::ui::Select *tablespace_, *temporaryTablespace_;
  quesail::ui::NumberInput *quota_;
  quesail::ui::CheckBox *grantSession_, *locked_;
  quesail::ui::PushButton *retry_;
  QDialogButtonBox *buttons_;
  SqlReadOnlyView *preview_;
  QLabel *message_;
  void updatePreview();
  void loadOptions();
  void updateCollations(bool resetIncompatible = false);
};

class NamespaceDropDialog final : public quesail::ui::Dialog {
public:
  NamespaceDropDialog(quesail::DatabaseKind, quesail::NamespaceKind,
                      const QString &name, const QString &sql, QWidget *parent, bool cascade = false,
                      bool requireNameConfirm = true,
                      const std::optional<quesail::ConnectionProfile> &impactProfile = {},
                      bool canCheckDependencies = false);
  void done(int result) override;
  void setSubmit(std::function<bool()> submit);
  void setSubmitWithCascade(std::function<bool(bool cascade)> submit);
  void setSqlBuilder(std::function<QString(bool cascade)> builder);
  bool isCascade() const { return cascade_; }
  bool allowDropBoundUser() const { return boundUserDropMode_; }
  void finish(const quesail::NamespaceResult&);

private:
  void setApplying(bool);
  void refreshCascadeAvailability();
  void applyCascadeMode(bool cascade);
  void enterBoundUserDropMode(const QString &ownerUser);
  void applyTargetBlocker(const QString &blocker);
  QString buildWarningText(bool cascade) const;
  QString buildCommandTitle(bool cascade) const;
  std::function<bool()> submit_;
  std::function<bool(bool cascade)> submitWithCascade_;
  std::function<QString(bool cascade)> sqlBuilder_;
  quesail::DatabaseKind driver_ = quesail::DatabaseKind::Unknown;
  quesail::NamespaceKind kind_ = quesail::NamespaceKind::Schema;
  bool cascade_ = false;
  bool cascadeSupported_ = false;
  bool boundUserDropMode_ = false;
  QString boundOwnerUser_;
  QString targetBlocker_;
  QString initialSql_;
  std::optional<quesail::ConnectionProfile> impactProfile_;
  bool applying_ = false;
  bool requireNameConfirm_ = true;
  quesail::ui::DropImpactPanel *impactPanel_ = nullptr;
  QLabel *titleLabel_ = nullptr;
  QLabel *warningLabel_ = nullptr;
  SqlReadOnlyView *preview_ = nullptr;
  QWidget *cascadePanel_ = nullptr;
  quesail::ui::CheckBox *cascadeCheck_ = nullptr;
  QLabel *cascadeHint_ = nullptr;
  QWidget *cascadePrompt_ = nullptr;
  quesail::ui::Button *switchToCascadeBtn_ = nullptr;
  QPushButton *drop_ = nullptr, *cancel_ = nullptr;
  QLabel* feedback_ = nullptr;
  const QString name_;
  quesail::ui::TextInput *confirmation_;
};
