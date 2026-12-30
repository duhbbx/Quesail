#pragma once
#include "components.hpp"
#include "export_paths.hpp"
#include "quesail/transport_test.hpp"
#include "quesail/types.hpp"
#include <QFormLayout>
#include <QPlainTextEdit>
#include <QRadioButton>
#include <QMap>
#include <functional>
#include <memory>
class QTableWidget;
class SqlEditor;
namespace quesail::ui { class ConnectionClusterOptionsHelper; }
class ConnectionOptionsEditor final:public QObject {
public:
    explicit ConnectionOptionsEditor(QWidget* parent);
    ~ConnectionOptionsEditor() override;
    static QVector<QPair<QString, QString>> parseJdbcDriverProperties(const QString& extraOptions);
    static QString formatJdbcDriverProperties(const QVector<QPair<QString, QString>>& properties);
    QWidget *advancedPage,*sslPage,*sshPage,*httpPage,*proxyPage,*notesPage;
    QFormLayout *advancedForm, *sessionForm, *sshForm;
    quesail::ui::CheckBox *tls,*savePassword,*externalAuthentication;
    quesail::ui::Select *oracleDriverMode,*oracleAddress,*oracleRole;
    QRadioButton *serviceName,*sid;
    QString hostKey;
    bool sshEnabled() const;
    bool sqliteEncrypted() const;
    bool sqliteInMemory() const;
    bool duckDbInMemory() const;
    bool duckDbMotherDuck() const;
    bool duckDbNeedsCredential() const;
    quesail::SqlServerAuthMode sqlServerAuthMode() const;
    quesail::SnowflakeAuthMode snowflakeAuthMode() const;
    std::function<void()> changed;
    std::function<void()> testSshRequested;
    std::function<void()> testSslRequested;
    std::function<void()> testHttpTunnelRequested;
    std::function<void()> testHttpProxyRequested;
    std::function<void()> testNetProxyRequested;
    std::function<void(quesail::TransportTestKind)> testTransportRequested;
    std::function<quesail::ui::ExportContext()> outputContext;
    void setTransportTesting(bool testing);
    void setTransportTestResult(quesail::TransportTestKind kind, const QString& text, const QString& colorHex = {}, const QString& detail = {});
    void setSshTestResult(const QString& text, const QString& colorHex = {}, const QString& detail = {});
    void setSslTestResult(const QString& text, const QString& colorHex = {}, const QString& detail = {});
    void setHttpTunnelTestResult(const QString& text, const QString& colorHex = {}, const QString& detail = {});
    void setHttpProxyTestResult(const QString& text, const QString& colorHex = {}, const QString& detail = {});
    void setNetProxyTestResult(const QString& text, const QString& colorHex = {}, const QString& detail = {});
    void setProfile(const quesail::ConnectionProfile&);
    void setSshDefaults(const quesail::SshSessionOptions &);
    void setJdbcDriverJar(const QString&);
    void apply(quesail::ConnectionProfile&)const;
    void updateKind(quesail::DatabaseKind);
    void resetHostKey();
    QLineEdit *hiveHttpPathEdit() const { return text_.value(QStringLiteral("hiveHttpPath")); }
    QLineEdit *hivePrincipalEdit() const { return text_.value(QStringLiteral("hivePrincipal")); }
    QSpinBox *connectTimeoutSpin() const { return number_.value(QStringLiteral("connectTimeout")); }
    QComboBox *charsetSelect() const { return select_.value(QStringLiteral("charset")); }
    QPlainTextEdit *extraOptionsEdit() const { return extraOptions_; }
    QLineEdit *jdbcConnectionUrlEdit() const { return text_.value(QStringLiteral("jdbcConnectionUrl")); }
private:
    quesail::DatabaseKind kind_=quesail::DatabaseKind::SQLite;
    QMap<QString,quesail::ui::TextInput*> text_;
    QMap<QString,quesail::ui::Select*> select_;
    QMap<QString,quesail::ui::NumberInput*> number_;
    QMap<QString,quesail::ui::CheckBox*> check_;
    QMap<QString,QWidget*> rows_;
    QPlainTextEdit *notes_, *sshStartup_, *extraOptions_;
    QWidget *jdbcPropsRow_ = nullptr;
    QTableWidget *jdbcPropsTable_ = nullptr;
    QWidget *sqlitePanel_ = nullptr;
    QWidget *duckDbPanel_ = nullptr;
    std::unique_ptr<quesail::ui::ConnectionClusterOptionsHelper> clusterOptions_;
    bool syncingJdbcProps_ = false;
    SqlEditor *initialSql_;
    QFormLayout *behaviorForm_, *sslForm_, *sshAuthForm_, *sshSessionForm_;
    quesail::SshSessionOptions sshDefaults_;
    QLabel *sshHeading_;
    quesail::ui::PushButton *testSshBtn_ = nullptr;
    quesail::ui::PushButton *testSslBtn_ = nullptr;
    quesail::ui::PushButton *testHttpTunnelBtn_ = nullptr;
    quesail::ui::PushButton *testHttpProxyBtn_ = nullptr;
    quesail::ui::PushButton *testNetProxyBtn_ = nullptr;
    QLabel *sshTestResult_ = nullptr;
    QLabel *sslTestResult_ = nullptr;
    QLabel *httpTunnelTestResult_ = nullptr;
    QLabel *httpProxyTestResult_ = nullptr;
    QLabel *netProxyTestResult_ = nullptr;
    bool transportTesting_ = false;
    void optionalNumber(QFormLayout*, const QString& flag, const QString& key,
                        const QString& label, int minimum, int maximum);
    quesail::ui::TextInput* input(QFormLayout*,QString key,QString label,bool password=false);
    quesail::ui::TextInput* file(QFormLayout*,QString key,QString label,bool directory=false,
                               const QString& defaultDir={},bool showHidden=false);
    quesail::ui::CheckBox* check(QFormLayout*,QString key,QString label);
    quesail::ui::NumberInput* number(QFormLayout*,QString key,QString label,int min,int max);
    quesail::ui::Select* select(QFormLayout*,QString key,QString label,const QStringList&,bool editable=false);
    void watch(QWidget*);
    void syncJdbcTableFromExtraOptions();
    void syncExtraOptionsFromJdbcTable();
    void updateEnabled();
    void updateDriverModeRows();
    void notify();
    void showSshSessionOptions(const quesail::SshSessionOptions &);
};
