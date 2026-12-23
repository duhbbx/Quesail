#pragma once

#include "application_settings.hpp"
#include "quesail/connection_options.hpp"
#include "quesail/types.hpp"

#include <QPointer>
#include <QString>
#include <QWidget>
#include <optional>

class QEvent;
class QPaintEvent;

namespace quesail::ui {

/**
 * Non-interactive, mouse-transparent diagonal watermark overlay rendered strictly
 * for ConnectionEnvironment::Production views using theme-derived low-alpha tokens.
 */
class EnvWatermarkOverlay final : public QWidget {
    Q_OBJECT

public:
    explicit EnvWatermarkOverlay(QWidget *parent = nullptr);
    ~EnvWatermarkOverlay() override;

    void configure(quesail::ConnectionEnvironment env,
                   const QString &connectionName = {},
                   const QString &user = {});
    void setEnvironment(quesail::ConnectionEnvironment env);
    void setSshEnvironment(quesail::SshEnvironment sshEnv,
                           quesail::ConnectionEnvironment fallbackEnv = quesail::ConnectionEnvironment::Unspecified);
    void setConnectionInfo(const QString &connectionName, const QString &user);

    quesail::ConnectionEnvironment environment() const { return environment_; }
    QString connectionName() const { return connectionName_; }
    QString user() const { return user_; }
    bool isActive() const {
        return environment_ == quesail::ConnectionEnvironment::Production && effectiveSettings().enabled;
    }
    QString watermarkText() const;

    static ProductionWatermarkSettings globalSettings();
    static void setGlobalSettings(const ProductionWatermarkSettings &settings);
    void setStyleOverride(const ProductionWatermarkSettings &settings);
    void clearStyleOverride();
    ProductionWatermarkSettings effectiveSettings() const;

    void attachToParent(QWidget *parent);

public slots:
    void refreshTheme();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void paintEvent(QPaintEvent *event) override;

private:
    void syncGeometryToParent();
    void updateVisibilityAndRaise();

    QPointer<QWidget> watchedParent_;
    quesail::ConnectionEnvironment environment_ = quesail::ConnectionEnvironment::Unspecified;
    QString connectionName_;
    QString user_;
    std::optional<ProductionWatermarkSettings> styleOverride_;
};

} // namespace quesail::ui
