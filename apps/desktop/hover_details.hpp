#pragma once

#include "popup_surface.hpp"
#include <QIcon>
#include <QList>
#include <QPointer>
#include <QTimer>
#include <functional>

class QVBoxLayout;

namespace quesail::ui {

class HoverDetails final : public PopupSurface {
public:
    enum class Placement { FollowCursor, Below };
    struct Row {
        QString key;
        QString value;
        QIcon icon = {};
    };
    struct Content {
        QRect anchor;
        QIcon icon;
        QString title;
        QList<Row> rows;
    };
    using Resolve = std::function<Content(const QPoint&)>;

    HoverDetails(QWidget& surface, Placement placement, Resolve resolve);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    void changeEvent(QEvent* event) override;

private:
    void applyThemeStyle();
    bool present(const Content& content, const QPoint& cursor);
    void positionCard(const QPoint& cursor);

    QWidget& surface_;
    Placement placement_;
    Resolve resolve_;
    QPointer<QWidget> window_;
    QRect anchor_;
    QVBoxLayout* layout_;
    QTimer expiry_;
    bool applyingStyle_ = false;
};

} // namespace quesail::ui
