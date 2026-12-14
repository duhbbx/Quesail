#include "components.hpp"

#include <QApplication>
#include <QImage>
#include <QMainWindow>
#include <QMenu>
#include <QPainter>
#include <QSpinBox>
#include <QTest>
#include <QToolButton>

#include <algorithm>
#include <cmath>

namespace {

int maxChannelDiff(const QColor &a, const QColor &b) {
    return std::max({std::abs(a.red() - b.red()),
                     std::abs(a.green() - b.green()),
                     std::abs(a.blue() - b.blue())});
}

int pixelLuminance(const QColor &c) {
    return (299 * c.red() + 587 * c.green() + 114 * c.blue()) / 1000;
}

struct RenderedGlyphMetrics {
    QRect bounds;
    int minLuminance = 255;
    int maxLuminance = 0;
    int pixelCount = 0;
};

RenderedGlyphMetrics scanRectGlyph(const QImage &img, const QRect &scanRect, const QColor &bg) {
    RenderedGlyphMetrics m;
    const QRect clamped = scanRect.intersected(img.rect());
    for (int y = clamped.top(); y <= clamped.bottom(); ++y) {
        for (int x = clamped.left(); x <= clamped.right(); ++x) {
            const QColor px = img.pixelColor(x, y);
            if (maxChannelDiff(px, bg) > 28) {
                if (m.bounds.isNull())
                    m.bounds = QRect(x, y, 1, 1);
                else
                    m.bounds = m.bounds.united(QRect(x, y, 1, 1));
                const int lum = pixelLuminance(px);
                m.minLuminance = std::min(m.minLuminance, lum);
                m.maxLuminance = std::max(m.maxLuminance, lum);
                ++m.pixelCount;
            }
        }
    }
    return m;
}

QImage renderWidgetToImage(QWidget &widget) {
    widget.ensurePolished();
    if (auto *menu = qobject_cast<QMenu *>(&widget))
        menu->adjustSize();
    else
        widget.adjustSize();
    const QSize sz = widget.size().expandedTo(QSize(40, 24));
    widget.resize(sz);
    QImage img(sz, QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);
    QPainter painter(&img);
    widget.render(&painter);
    return img;
}

}  // namespace

class MenuIndicatorTest final : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        qApp->setStyle(new quesail::ui::ChromeStyle);
    }

    void testMenuSubmenuArrowIsCompactAndContrasting() {
        for (const auto mode : {quesail::ui::ThemeMode::Light, quesail::ui::ThemeMode::Dark}) {
            quesail::ui::setCurrentThemeMode(mode);
            QMainWindow window;
            quesail::ui::applyTheme(&window, mode);

            // Standard context QMenu (unselected + selected)
            QMenu menu(&window);
            menu.setMinimumWidth(220);
            auto *groupMenu = menu.addMenu(QStringLiteral("管理组"));
            auto *moveMenu = groupMenu->addMenu(QStringLiteral("移动到分组"));
            moveMenu->addAction(QStringLiteral("默认组"));
            auto *groupAction = groupMenu->menuAction();
            menu.addAction(QStringLiteral("刷新"));

            // Selected submenu row
            menu.setActiveAction(groupAction);
            const QImage selectedImg = renderWidgetToImage(menu);
            const QRect rowRect = menu.actionGeometry(groupAction);
            QVERIFY(rowRect.isValid());

            const QColor selectedBg = selectedImg.pixelColor(rowRect.right() - 34, rowRect.center().y());
            const QRect arrowZone(rowRect.right() - 22, rowRect.top() + 3, 17, rowRect.height() - 6);
            const auto selectedArrow = scanRectGlyph(selectedImg, arrowZone, selectedBg);

            QVERIFY2(selectedArrow.pixelCount > 0,
                     qPrintable(QString("Expected submenu right-arrow pixels in mode=%1").arg(int(mode))));
            QVERIFY2(selectedArrow.bounds.height() <= 12 && selectedArrow.bounds.width() <= 10,
                     qPrintable(QString("Oversized submenu arrow: %1x%2")
                                    .arg(selectedArrow.bounds.width())
                                    .arg(selectedArrow.bounds.height())));
            QVERIFY2(selectedArrow.maxLuminance > 200,
                     qPrintable(QString("Expected light/white selected submenu arrow, got maxLum=%1")
                                    .arg(selectedArrow.maxLuminance)));

            // Unselected submenu row
            menu.setActiveAction(nullptr);
            const QImage unselectedImg = renderWidgetToImage(menu);
            const QColor unselectedBg = unselectedImg.pixelColor(rowRect.right() - 34, rowRect.center().y());
            const QRect unselectedZone(rowRect.right() - 22, rowRect.top() + 1, 20, rowRect.height() - 2);
            const auto unselectedArrow = scanRectGlyph(unselectedImg, unselectedZone, unselectedBg);
            QVERIFY(unselectedArrow.pixelCount > 0);
            QVERIFY(unselectedArrow.bounds.height() <= 12 && unselectedArrow.bounds.width() <= 10);

            // Light toolbarPopup selected row should use contrasting dark navy (#194c79) chevron
            if (mode == quesail::ui::ThemeMode::Light) {
                QMenu popupMenu(&window);
                popupMenu.setObjectName(QStringLiteral("toolbarPopup"));
                popupMenu.setMinimumWidth(220);
                auto *sub = popupMenu.addMenu(QStringLiteral("移动到分组"));
                sub->addAction(QStringLiteral("开发"));
                auto *subAct = sub->menuAction();
                popupMenu.setActiveAction(subAct);
                const QImage popupImg = renderWidgetToImage(popupMenu);
                const QRect popupRow = popupMenu.actionGeometry(subAct);
                const QColor popupBg = popupImg.pixelColor(popupRow.right() - 34, popupRow.center().y());
                const QRect popupZone(popupRow.right() - 22, popupRow.top() + 3, 17, popupRow.height() - 6);
                const auto popupArrow = scanRectGlyph(popupImg, popupZone, popupBg);
                QVERIFY(popupArrow.pixelCount > 0);
                QVERIFY(popupArrow.bounds.height() <= 12 && popupArrow.bounds.width() <= 10);
                QVERIFY2(popupArrow.minLuminance < 110,
                         qPrintable(QString("Expected dark navy toolbarPopup arrow, got minLum=%1")
                                        .arg(popupArrow.minLuminance)));
            }
        }
    }

    void testMenuCheckmarkAndColumnStyle() {
        quesail::ui::setCurrentThemeMode(quesail::ui::ThemeMode::Light);
        QMainWindow window;
        quesail::ui::applyTheme(&window, quesail::ui::ThemeMode::Light);

        quesail::ui::ContextMenu menu(&window);
        menu.setMinimumWidth(220);
        auto *checkedAct = menu.addAction(QStringLiteral("   "));
        checkedAct->setCheckable(true);
        checkedAct->setChecked(true);
        auto *sub = menu.addMenu(QStringLiteral("管理组"));
        sub->addAction(QStringLiteral("新建组"));

        // Verify checkable checkmark renders compactly
        const QImage img = renderWidgetToImage(menu);
        const QRect checkRow = menu.actionGeometry(checkedAct);
        QVERIFY(checkRow.isValid());
        const QColor bg = img.pixelColor(checkRow.right() - 34, checkRow.center().y());
        const QRect checkZone(checkRow.left() + 2, checkRow.top() + 2, 22, checkRow.height() - 4);
        const auto checkGlyph = scanRectGlyph(img, checkZone, bg);
        QVERIFY(checkGlyph.pixelCount > 0);
        QVERIFY(checkGlyph.bounds.height() <= 12 && checkGlyph.bounds.width() <= 12);

        // Verify submenu arrow inside ContextMenu (and ColumnStyle drawPrimitive) is also compact
        const QRect subRow = menu.actionGeometry(sub->menuAction());
        const QRect arrowZone(subRow.right() - 22, subRow.top() + 1, 20, subRow.height() - 2);
        const auto arrowGlyph = scanRectGlyph(img, arrowZone, bg);
        QVERIFY(arrowGlyph.pixelCount > 0);
        QVERIFY(arrowGlyph.bounds.height() <= 12 && arrowGlyph.bounds.width() <= 10);
    }

    void testToolButtonAndSpinBoxIndicators() {
        for (const auto mode : {quesail::ui::ThemeMode::Light, quesail::ui::ThemeMode::Dark}) {
            quesail::ui::setCurrentThemeMode(mode);
            QMainWindow window;
            quesail::ui::applyTheme(&window, mode);

            auto *btn = new QToolButton(&window);
            btn->setText(QStringLiteral("JSON 格式"));
            btn->setProperty("toolbarMenu", true);
            btn->setPopupMode(QToolButton::InstantPopup);
            auto *btnMenu = new QMenu(btn);
            btnMenu->addAction(QStringLiteral("格式化"));
            btn->setMenu(btnMenu);
            btn->ensurePolished();
            btn->resize(btn->sizeHint().expandedTo(QSize(110, 28)));

            const QImage btnImg = renderWidgetToImage(*btn);
            const QColor btnBg = btnImg.pixelColor(4, btnImg.height() - 4);
            const QRect btnZone(btnImg.width() - 20, 0, 20, btnImg.height());
            const auto btnArrow = scanRectGlyph(btnImg, btnZone, btnBg);
            QVERIFY2(btnArrow.pixelCount > 0, "Expected QToolButton::menu-indicator pixels");
            QVERIFY2(btnArrow.bounds.height() <= 12 && btnArrow.bounds.width() <= 12,
                     qPrintable(QString("Oversized toolbutton menu-indicator: %1x%2")
                                    .arg(btnArrow.bounds.width())
                                    .arg(btnArrow.bounds.height())));

            auto *spin = new QSpinBox(&window);
            spin->setRange(0, 100);
            spin->setValue(42);
            spin->ensurePolished();
            spin->resize(100, 28);

            const QImage spinImg = renderWidgetToImage(*spin);
            const QColor spinBg = spinImg.pixelColor(spinImg.width() / 2, 4);
            const QRect spinZone(spinImg.width() - 21, 2, 19, spinImg.height() - 4);
            const auto spinArrows = scanRectGlyph(spinImg, spinZone, spinBg);
            QVERIFY2(spinArrows.pixelCount > 0, "Expected QSpinBox up/down indicator pixels");
            QVERIFY2(spinArrows.bounds.width() <= 12,
                     qPrintable(QString("Oversized spin arrows width: %1").arg(spinArrows.bounds.width())));
        }
    }
};

QTEST_MAIN(MenuIndicatorTest)
#include "menu_indicator_test.moc"
