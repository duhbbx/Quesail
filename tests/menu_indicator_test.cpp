#include "ai_assistant.hpp"
#include "components.hpp"
#include "connection_controller.hpp"
#include "message_dialog.hpp"
#include "theme_style.hpp"
#include "quesail/local_store.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/query_service.hpp"
#include "quesail/secret_store.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QCompleter>
#include <QFrame>
#include <QHash>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QMainWindow>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScopeGuard>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStringListModel>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QToolButton>
#include <QToolTip>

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

    void toolbarMenuOpensAtFullSizeOnFirstShow() {
        quesail::ui::setCurrentThemeMode(quesail::ui::ThemeMode::Dark);
        quesail::ui::MenuPopupStyle popupStyle;
        qApp->installEventFilter(&popupStyle);
        const auto removeFilter = qScopeGuard([&] { qApp->removeEventFilter(&popupStyle); });
        qApp->setStyleSheet(quesail::ui::menuStyleSheet(quesail::ui::ThemeMode::Dark));

        QMainWindow window;
        quesail::ui::applyTheme(&window, quesail::ui::ThemeMode::Dark);
        auto *stack = new QStackedWidget(&window);
        auto *placeholder = new QWidget;
        auto *page = new QWidget;

        auto *staticBtn = new QToolButton(page);
        staticBtn->setText(QStringLiteral("API Presets"));
        staticBtn->setGeometry(32, 32, 120, 30);
        auto *staticMenu = quesail::ui::attachToolbarMenu(staticBtn, Qt::AlignLeft);
        for (const char *label : {"Cluster Health GET /_cluster/health",
                                  "Cluster Stats GET /_cluster/stats",
                                  "Node Status GET /_cat/nodes?v",
                                  "Global Search POST /_search",
                                  "Analyze Text POST /_analyze"}) {
            staticMenu->addAction(QString::fromLatin1(label));
        }

        auto *dynamicBtn = new QToolButton(page);
        dynamicBtn->setText(QStringLiteral("Templates"));
        dynamicBtn->setGeometry(180, 32, 120, 30);
        auto *dynamicMenu = quesail::ui::attachToolbarMenu(dynamicBtn, Qt::AlignLeft);
        connect(dynamicMenu, &QMenu::aboutToShow, dynamicMenu, [dynamicMenu] {
            dynamicMenu->clear();
            for (const char *label : {"Dynamic Item 1 - GET /_cluster/health",
                                      "Dynamic Item 2 - GET /_cluster/stats",
                                      "Dynamic Item 3 - GET /_cat/nodes?v",
                                      "Dynamic Item 4 - POST /_search"}) {
                dynamicMenu->addAction(QString::fromLatin1(label));
            }
        });

        stack->addWidget(placeholder);
        stack->addWidget(page);
        window.setCentralWidget(stack);
        window.resize(480, 360);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        stack->setCurrentWidget(page);
        QApplication::processEvents();

        auto captureFirstOpen = [](QToolButton *button, QMenu *menu) {
            QSize actualSize;
            QSize hintSize;
            QTimer::singleShot(80, menu, [&] {
                actualSize = menu->size();
                hintSize = menu->sizeHint();
                menu->close();
            });
            button->showMenu();
            return qMakePair(actualSize, hintSize);
        };

        const auto [staticActual, staticHint] = captureFirstOpen(staticBtn, staticMenu);
        QVERIFY2(staticActual.isValid() && staticActual == staticHint && staticActual.height() >= 100,
                 qPrintable(QString("Static ToolbarMenu clipped on first open: actual=%1x%2 hint=%3x%4")
                                .arg(staticActual.width()).arg(staticActual.height())
                                .arg(staticHint.width()).arg(staticHint.height())));

        const auto [dynamicActual, dynamicHint] = captureFirstOpen(dynamicBtn, dynamicMenu);
        QVERIFY2(dynamicActual.isValid() && dynamicActual == dynamicHint && dynamicActual.height() >= 100,
                 qPrintable(QString("Dynamic ToolbarMenu clipped on first open: actual=%1x%2 hint=%3x%4")
                                .arg(dynamicActual.width()).arg(dynamicActual.height())
                                .arg(dynamicHint.width()).arg(dynamicHint.height())));
    }

    void aiQuestionFollowsPixelSizedUiFont() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto restoreFont = qScopeGuard([] {
            quesail::ui::setActiveUiFont({}, 12);
            quesail::ui::applyTheme(nullptr);
            quesail::ui::notifyThemeRefreshes();
        });

        quesail::ui::setActiveUiFont({}, 12);
        quesail::ui::applyTheme(nullptr);
        QVERIFY(QApplication::font().pointSize() < 0);
        QCOMPARE(QApplication::font().pixelSize(), 12);

        QHash<QString, quesail::AiProfileSecrets> secrets;
        AiAssistant assistant(
            dir.path(),
            [](bool) { return AiQueryContext{}; },
            [] { return QVector<quesail::ConnectionProfile>{}; },
            [](const AiQueryContext &, const QString &, quesail::AiDraftTarget) { return false; },
            [](const QJsonObject &) { return false; },
            [](const QString &) -> std::optional<quesail::ConnectionProfile> { return std::nullopt; },
            secrets,
            [] {},
            [] {},
            nullptr);
        assistant.show();
        QCoreApplication::processEvents();
        auto *question = assistant.findChild<QPlainTextEdit *>(QStringLiteral("aiQuestion"));
        QVERIFY(question);
        QVERIFY2(question->styleSheet().contains(QStringLiteral("font-size: 14px;")),
                 qPrintable(question->styleSheet()));
        QVERIFY(!question->styleSheet().contains(QStringLiteral("font-size: 8pt;")));
        QVERIFY(question->font().pixelSize() >= 14);

        quesail::ui::setActiveUiFont({}, 16);
        quesail::ui::applyTheme(&assistant);
        quesail::ui::notifyThemeRefreshes();
        QVERIFY2(question->styleSheet().contains(QStringLiteral("font-size: 17px;")),
                 qPrintable(question->styleSheet()));
        QCOMPARE(question->font().pixelSize(), 17);
    }

    void relativeFontHelpersHandlePixelAndPointFonts() {
        const QString origFamily = quesail::ui::currentUiFontFamily();
        const int origSizePx = quesail::ui::currentUiFontSizePx();
        const auto restoreFont = qScopeGuard([origFamily, origSizePx] {
            quesail::ui::setActiveUiFont(origFamily, origSizePx);
            quesail::ui::applyTheme(nullptr);
            quesail::ui::notifyThemeRefreshes();
        });

        QFont pxFont;
        pxFont.setPixelSize(13);
        QCOMPARE(pxFont.pointSize(), -1);
        QCOMPARE(quesail::ui::adjustedFont(pxFont, 4.0).pixelSize(), 17);
        QCOMPARE(quesail::ui::adjustedFont(pxFont, 1.0).pixelSize(), 14);
        QCOMPARE(quesail::ui::adjustedFont(pxFont, -1.5, 8.0).pixelSize(), 12);
        QCOMPARE(quesail::ui::adjustedFont(pxFont, -20.0, 9.0).pixelSize(), 9);
        QCOMPARE(quesail::ui::adjustedFont(pxFont, 4.0).pointSize(), -1);

        QFont ptFont;
        ptFont.setPointSizeF(12.0);
        QCOMPARE(quesail::ui::adjustedFont(ptFont, 1.5).pointSizeF(), 13.5);
        QCOMPARE(quesail::ui::adjustedFont(ptFont, -1.5, 8.0).pointSizeF(), 10.5);
        QCOMPARE(quesail::ui::adjustedFont(ptFont, -20.0, 8.0).pointSizeF(), 8.0);

        quesail::ui::setActiveUiFont(origFamily, 12);
        QWidget window;
        auto *label = new QLabel(QStringLiteral("Metric"), &window);
        window.show();
        QCoreApplication::processEvents();
        quesail::ui::applyTheme(&window, quesail::ui::activeThemeSpec());
        quesail::ui::applyRelativeFont(label, 4, true);
        QCOMPARE(label->font().pixelSize(), quesail::ui::currentUiFontSizePx() + 4);
        QVERIFY(label->font().bold());
        QVERIFY2(label->styleSheet().contains(
                     QStringLiteral("font-size:%1px;").arg(quesail::ui::currentUiFontSizePx() + 4)),
                 qPrintable(label->styleSheet()));

        quesail::ui::setActiveUiFont(origFamily, 16);
        quesail::ui::applyTheme(&window, quesail::ui::activeThemeSpec());
        quesail::ui::notifyThemeRefreshes();
        QCOMPARE(label->font().pixelSize(), 20);
        QVERIFY(label->font().bold());
        QVERIFY2(label->styleSheet().contains(QStringLiteral("font-size:20px;font-weight:700;")),
                 qPrintable(label->styleSheet()));
    }

    void lightThemeToolbarMenuIsNotBlack() {
        const QString origTheme = quesail::ui::currentThemeId();
        const auto restore = qScopeGuard([origTheme] {
            quesail::ui::setCurrentThemeId(origTheme);
            quesail::ui::applyTheme(nullptr);
            quesail::ui::notifyThemeRefreshes();
        });

        const QColor parsed = quesail::ui::parseThemeColor(QStringLiteral("rgba(252,253,255,0.98)"), QColor());
        QVERIFY(parsed.isValid());
        QCOMPARE(parsed.red(), 252);
        QCOMPARE(parsed.green(), 253);
        QCOMPARE(parsed.blue(), 255);

        quesail::ui::setCurrentThemeId(QStringLiteral("light"));
        quesail::ui::applyTheme(nullptr);

        QWidget host;
        auto *anchor = new QToolButton(&host);
        auto *menu = new quesail::ui::ToolbarMenu(anchor, Qt::AlignRight);
        menu->setObjectName(QStringLiteral("navSearchOptionsMenu"));
        menu->addAction(QStringLiteral("Exact"));
        menu->addAction(QStringLiteral("Fuzzy"));
        menu->resize(menu->sizeHint());

        QImage image(menu->size(), QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        menu->render(&image);
        const QColor sample = image.pixelColor(image.width() - 6, image.height() / 2);
        QVERIFY2(pixelLuminance(sample) > 230,
                 qPrintable(QStringLiteral("Expected bright light-theme popup, got %1 (lum=%2)")
                                .arg(sample.name())
                                .arg(pixelLuminance(sample))));
    }

    void cardPanelAndBadgeRefreshOnThemeSwitch() {
        const QString origTheme = quesail::ui::currentThemeId();
        const auto restore = qScopeGuard([origTheme] {
            quesail::ui::setCurrentThemeId(origTheme);
            quesail::ui::applyTheme(nullptr);
            quesail::ui::notifyThemeRefreshes();
        });

        quesail::ui::setCurrentThemeId(QStringLiteral("dark"));
        QWidget window;
        quesail::ui::applyTheme(&window, quesail::ui::activeThemeSpec());
        auto *frame = new QFrame(&window);
        quesail::ui::styleCardPanel(frame);
        auto *badge = quesail::ui::makeBadgeLabel(QStringLiteral("PROD"), QStringLiteral("prod"), &window);
        window.show();
        QCoreApplication::processEvents();

        const QString darkSurface = quesail::activeThemeSpec().colors.bgSurface;
        QVERIFY(frame->property("cardPanel").toBool());
        QVERIFY(frame->styleSheet().isEmpty());
        QVERIFY2(qApp->styleSheet().contains(darkSurface, Qt::CaseInsensitive),
                 qPrintable(qApp->styleSheet()));

        quesail::ui::setCurrentThemeId(QStringLiteral("light"));
        quesail::ui::applyTheme(&window, quesail::ui::activeThemeSpec());
        quesail::ui::notifyThemeRefreshes();

        const auto lightColors = quesail::activeThemeSpec().colors;
        QVERIFY(frame->styleSheet().isEmpty());
        QVERIFY(badge->property("badgeKind").toString() == QStringLiteral("prod"));
        QVERIFY(badge->styleSheet().isEmpty());
        QVERIFY2(qApp->styleSheet().contains(lightColors.bgSurface, Qt::CaseInsensitive),
                 qPrintable(qApp->styleSheet()));
        QVERIFY2(qApp->styleSheet().contains(lightColors.badgeProdBg, Qt::CaseInsensitive),
                 qPrintable(qApp->styleSheet()));
    }

    void flatStyleTokensPanelsAndTabsAcrossThemes() {
        const QString origTheme = quesail::ui::currentThemeId();
        const auto restore = qScopeGuard([origTheme] {
            quesail::ui::setCurrentThemeId(origTheme);
            quesail::ui::applyTheme(nullptr);
            quesail::ui::notifyThemeRefreshes();
        });

        QCOMPARE(quesail::ui::UiRadius::None, 0);
        QCOMPARE(quesail::ui::UiRadius::Micro, 2);
        QCOMPARE(quesail::ui::UiRadius::Control, 3);
        QCOMPARE(quesail::ui::UiRadius::Popup, 4);
        QCOMPARE(quesail::ui::popupCornerRadius, 4);

        QWidget window;
        auto *flat = new QFrame(&window);
        quesail::ui::styleCardPanel(flat);
        QVERIFY(flat->property("cardPanel").toBool());
        quesail::ui::styleFlatPanel(flat);
        QVERIFY(!flat->property("cardPanel").toBool());
        QVERIFY(flat->property("flatPanel").toBool());

        auto *strip = new QFrame(&window);
        quesail::ui::styleToolbarStrip(strip);
        QVERIFY(!strip->property("cardPanel").toBool());
        QVERIFY(!strip->property("flatPanel").toBool());
        QVERIFY(strip->property("toolbarStrip").toBool());

        for (const QString &themeId :
             {QStringLiteral("light"), QStringLiteral("dark"), QStringLiteral("light-yellow"), QStringLiteral("light-green")}) {
            quesail::ui::setCurrentThemeId(themeId);
            quesail::ui::applyTheme(&window, quesail::ui::activeThemeSpec());
            quesail::ui::notifyThemeRefreshes();
            const QString css = qApp->styleSheet();
            QVERIFY(css.contains(QStringLiteral("QFrame[flatPanel=\"true\"]")));
            QVERIFY(css.contains(QStringLiteral("QFrame[toolbarStrip=\"true\"]")));
            QVERIFY(css.contains(QStringLiteral("border-top-left-radius:0px; border-top-right-radius:0px;")));
        }
    }

    void connectionPasswordDialogDisplaysInfoAndPersistsSecret() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString storePath = dir.filePath(QStringLiteral("connections.sqlite"));

        quesail::ConnectionProfile profile;
        profile.id = QStringLiteral("mongo-orb-1");
        profile.name = QStringLiteral("OrbStack MongoDB 8 (Local)");
        profile.driver = quesail::DatabaseKind::MongoDb;
        profile.host = QStringLiteral("127.0.0.1");
        profile.port = 27017;
        profile.user = QStringLiteral("admin");
        profile.environment = quesail::ConnectionEnvironment::Development;
        profile.savePassword = false;
        profile.credentialSource = quesail::CredentialSource::Prompt;

        quesail::ProfileStore store(storePath);
        QVector<quesail::ConnectionProfile> profiles{profile};
        store.saveWorkspace({profiles, {}});

        ConnectionPasswordDialog dialog(profile, true);
        dialog.show();
        QApplication::processEvents();
        auto *infoCard = dialog.findChild<QFrame *>(QStringLiteral("connectionPasswordInfoCard"));
        auto *titleLbl = dialog.findChild<QLabel *>(QStringLiteral("connectionPasswordTitle"));
        auto *hostLbl = dialog.findChild<QLabel *>(QStringLiteral("connectionPasswordHost"));
        auto *portLbl = dialog.findChild<QLabel *>(QStringLiteral("connectionPasswordPort"));
        auto *userLbl = dialog.findChild<QLabel *>(QStringLiteral("connectionPasswordUser"));
        auto *pwLbl = dialog.findChild<QLabel *>(QStringLiteral("connectionPasswordLabel"));
        auto *pwInput = dialog.findChild<QLineEdit *>(QStringLiteral("connectionPasswordInput"));
        auto *rememberCheck = dialog.findChild<QCheckBox *>(QStringLiteral("connectionPasswordRemember"));
        QVERIFY(infoCard && titleLbl && hostLbl && portLbl && userLbl && pwLbl && pwInput && rememberCheck);
        QCOMPARE(titleLbl->text(), QStringLiteral("OrbStack MongoDB 8 (Local)"));
        QCOMPARE(hostLbl->text(), QStringLiteral("127.0.0.1"));
        QCOMPARE(portLbl->text(), QStringLiteral("27017"));
        QCOMPARE(userLbl->text(), QStringLiteral("admin"));
        QCOMPARE(pwInput->echoMode(), QLineEdit::Password);
        QVERIFY(rememberCheck->isVisible());
        QVERIFY(!rememberCheck->isChecked());
        // Host metadata stays left-aligned rather than centered.
        QVERIFY2(hostLbl->geometry().left() < infoCard->width() / 2,
                 qPrintable(QStringLiteral("hostLbl not left-aligned: left=%1 cardWidth=%2")
                                .arg(hostLbl->geometry().left())
                                .arg(infoCard->width())));
        // Password label and input sit on the same horizontally aligned row.
        QVERIFY2(pwLbl->geometry().right() < pwInput->geometry().left(),
                 qPrintable(QStringLiteral("pwLbl not left of pwInput: lblRight=%1 inputLeft=%2")
                                .arg(pwLbl->geometry().right())
                                .arg(pwInput->geometry().left())));
        QVERIFY2(qAbs(pwLbl->geometry().center().y() - pwInput->geometry().center().y()) <= 4,
                 qPrintable(QStringLiteral("pwLbl and pwInput not vertically centered: lblY=%1 inputY=%2")
                                .arg(pwLbl->geometry().center().y())
                                .arg(pwInput->geometry().center().y())));

        quesail::QueryService service;
        QWidget owner;
        ConnectionController controller(
            service, store, profiles, storePath,
            {[] { return QVector<quesail::ConnectionGroup>{}; },
             [] { return false; },
             [](const QString &) { return true; },
             nullptr},
            &owner);

        bool persistedSignal = false;
        QObject::connect(&controller, &ConnectionController::credentialsPersisted, &owner,
                         [&](const QString &id) { persistedSignal = (id == profile.id); });

        profile.password = QStringLiteral("s3cr3t-test-pw");
        QVERIFY(controller.persistRememberedPassword(profile));
        QVERIFY(persistedSignal);
        QVERIFY(profiles[0].savePassword);
        QCOMPARE(profiles[0].credentialSource, quesail::CredentialSource::LocalEncrypted);

        // Verify raw connections document never contains plaintext password.
        {
            quesail::LocalStore rawDb(storePath);
            const auto docBytes = rawDb.document(QStringLiteral("connections"));
            QVERIFY(docBytes.has_value());
            QVERIFY(!docBytes->contains("s3cr3t-test-pw"));
        }

        // Verify fresh load from disk recovers encrypted secret cleanly.
        auto reloaded = store.loadWorkspace();
        QCOMPARE(reloaded.connections.size(), 1);
        auto loaded = reloaded.connections[0];
        QVERIFY(loaded.savePassword);
        QCOMPARE(loaded.credentialSource, quesail::CredentialSource::LocalEncrypted);
        QVERIFY(loaded.password.isEmpty());
        QVERIFY(quesail::hasRememberedSecrets(loaded));
        loaded.credentialStorePath = storePath;
        quesail::loadConnectionSecrets(loaded);
        QCOMPARE(loaded.password, QStringLiteral("s3cr3t-test-pw"));

        // Verify authenticatedProfile succeeds silently without prompting.
        const auto auth = controller.authenticatedProfile(profile.id);
        QVERIFY(auth.has_value());
        QCOMPARE(auth->password, QStringLiteral("s3cr3t-test-pw"));

        // Verify rememberPassword() remains true after accept() hides the dialog.
        pwInput->setText(QStringLiteral("cassandra"));
        rememberCheck->setChecked(true);
        dialog.accept();
        QVERIFY(!dialog.isVisible());
        QVERIFY(dialog.rememberPassword());
        QCOMPARE(dialog.password(), QStringLiteral("cassandra"));

        // Verify allowRemember=false keeps rememberPassword() false after accept().
        ConnectionPasswordDialog disallowDialog(profile, false);
        auto *disallowCheck = disallowDialog.findChild<QCheckBox *>(QStringLiteral("connectionPasswordRemember"));
        QVERIFY(disallowCheck);
        disallowCheck->setChecked(true);
        disallowDialog.accept();
        QVERIFY(!disallowDialog.rememberPassword());

        // End-to-end promptPassword() regression: persists encrypted secret and updates profiles_ in-place.
        quesail::ConnectionProfile freshProfile = profile;
        freshProfile.password.clear();
        freshProfile.savePassword = false;
        freshProfile.credentialSource = quesail::CredentialSource::Prompt;
        freshProfile.secretsLoaded = false;
        QVector<quesail::ConnectionProfile> freshProfiles{freshProfile};
        quesail::ProfileStore freshStore(QDir(QFileInfo(storePath).absolutePath()).filePath(QStringLiteral("prompt-regression.sqlite")));
        freshStore.saveWorkspace({freshProfiles, {}});
        ConnectionController promptController(
            service, freshStore, freshProfiles,
            QDir(QFileInfo(storePath).absolutePath()).filePath(QStringLiteral("prompt-regression.sqlite")),
            {[] { return QVector<quesail::ConnectionGroup>{}; },
             [] { return false; },
             [](const QString &) { return true; },
             nullptr},
            &owner);
        const auto *beforePtr = &freshProfiles[0];
        bool promptPersisted = false;
        QObject::connect(&promptController, &ConnectionController::credentialsPersisted, &owner,
                         [&](const QString &id) { promptPersisted = (id == freshProfile.id); });
        QTimer::singleShot(0, &owner, [] {
            for (auto *w : QApplication::topLevelWidgets()) {
                if (auto *dlg = qobject_cast<ConnectionPasswordDialog *>(w); dlg && dlg->isVisible()) {
                    if (auto *pw = dlg->findChild<QLineEdit *>(QStringLiteral("connectionPasswordInput")))
                        pw->setText(QStringLiteral("cassandra-pw"));
                    if (auto *chk = dlg->findChild<QCheckBox *>(QStringLiteral("connectionPasswordRemember")))
                        chk->setChecked(true);
                    dlg->accept();
                    return;
                }
            }
        });
        QVERIFY(promptController.promptPassword(freshProfiles[0]));
        QCOMPARE(&freshProfiles[0], beforePtr);
        QVERIFY(promptPersisted);
        QVERIFY(freshProfiles[0].savePassword);
        QCOMPARE(freshProfiles[0].credentialSource, quesail::CredentialSource::LocalEncrypted);
        QCOMPARE(freshProfiles[0].password, QStringLiteral("cassandra-pw"));

        auto freshReloaded = freshStore.loadWorkspace();
        QCOMPARE(freshReloaded.connections.size(), 1);
        auto freshLoaded = freshReloaded.connections[0];
        QVERIFY(freshLoaded.savePassword);
        QCOMPARE(freshLoaded.credentialSource, quesail::CredentialSource::LocalEncrypted);
        freshLoaded.credentialStorePath =
            QDir(QFileInfo(storePath).absolutePath()).filePath(QStringLiteral("prompt-regression.sqlite"));
        quesail::loadConnectionSecrets(freshLoaded);
        QCOMPARE(freshLoaded.password, QStringLiteral("cassandra-pw"));
    }

    void messageDialogCopyButtonAndSelectableErrorLabelFilter() {
        quesail::ui::installSelectableTipLabelsFilter(qApp);

        quesail::ui::MessageDialog warnDlg(
            QMessageBox::Warning,
            QStringLiteral("查询失败"),
            QStringLiteral("主错误信息 ORA-00942"),
            QMessageBox::Ok);
        warnDlg.setInformativeText(QStringLiteral("补充说明"));
        warnDlg.setDetailedText(QStringLiteral("堆栈明细"));
        warnDlg.show();
        QCoreApplication::processEvents();

        auto *copyBtn = warnDlg.findChild<QPushButton *>(QStringLiteral("copyMessageDialogText"));
        auto *copiedHint = warnDlg.findChild<QLabel *>(QStringLiteral("messageDialogCopied"));
        auto *descLbl = warnDlg.findChild<QLabel *>(QStringLiteral("messageDescription"));
        QVERIFY(copyBtn && copyBtn->isVisible());
        QVERIFY(copiedHint && !copiedHint->isVisible());
        QVERIFY(descLbl);
        QVERIFY(descLbl->textInteractionFlags() & Qt::TextSelectableByMouse);
        QVERIFY(descLbl->textInteractionFlags() & Qt::TextSelectableByKeyboard);

        if (auto *cb = QApplication::clipboard())
            cb->clear();
        QTest::mouseClick(copyBtn, Qt::LeftButton);
        QVERIFY(copiedHint->isVisible());
        if (auto *cb = QApplication::clipboard()) {
            const QString copied = cb->text();
            QVERIFY(copied.contains(QStringLiteral("ORA-00942")));
            QVERIFY(copied.contains(QStringLiteral("补充说明")));
            QVERIFY(copied.contains(QStringLiteral("堆栈明细")));
        }

        quesail::ui::MessageDialog qDlg(
            QMessageBox::Question,
            QStringLiteral("确认操作"),
            QStringLiteral("是否继续？"),
            QMessageBox::Yes | QMessageBox::No);
        qDlg.show();
        QCoreApplication::processEvents();
        auto *qCopyBtn = qDlg.findChild<QPushButton *>(QStringLiteral("copyMessageDialogText"));
        QVERIFY(qCopyBtn && !qCopyBtn->isVisible());

        // Initially empty word-wrapped label becomes selectable via global filter.
        QWidget host;
        auto *wrapped = new QLabel(&host);
        wrapped->setWordWrap(true);
        host.show();
        wrapped->show();
        QCoreApplication::processEvents();
        wrapped->setText(QStringLiteral("动态写入的错误说明"));
        QVERIFY(wrapped->textInteractionFlags() & Qt::TextSelectableByMouse);

        // Non-word-wrapped plain label populated later with an error term becomes selectable on press.
        auto *plainErr = new QLabel(&host);
        plainErr->show();
        QCoreApplication::processEvents();
        plainErr->setText(QStringLiteral("连接失败: timeout"));
        QMouseEvent press(QEvent::MouseButtonPress, QPointF(4, 4), QPointF(4, 4),
                          Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QCoreApplication::sendEvent(plainErr, &press);
        QVERIFY(plainErr->textInteractionFlags() & Qt::TextSelectableByMouse);
    }

    void tooltipAndCompleterPopupsUseSingleRoundedBorderSurface() {
        const QString prevStyle = qApp->styleSheet();
        quesail::ui::MenuPopupStyle popupStyle;
        qApp->installEventFilter(&popupStyle);
        const auto cleanup = qScopeGuard([&] {
            QToolTip::hideText();
            qApp->removeEventFilter(&popupStyle);
            qApp->setStyleSheet(prevStyle);
        });
        qApp->setStyleSheet(quesail::ui::menuStyleSheet(quesail::activeThemeSpec()));

        QWidget host;
        host.resize(240, 120);
        host.show();
        QCoreApplication::processEvents();

        QToolTip::showText(host.mapToGlobal(QPoint(10, 10)),
                           QStringLiteral("折叠全部导航节点"), &host);
        QWidget *tip = nullptr;
        QTRY_VERIFY_WITH_TIMEOUT([&] {
            for (QWidget *w : QApplication::topLevelWidgets()) {
                if (w && w->isVisible() && w->inherits("QTipLabel")) {
                    tip = w;
                    return true;
                }
            }
            return false;
        }(), 2000);
        QVERIFY(tip);
        QVERIFY(tip->windowFlags() & Qt::FramelessWindowHint);
        QVERIFY(tip->windowFlags() & Qt::NoDropShadowWindowHint);
        QVERIFY(tip->testAttribute(Qt::WA_TranslucentBackground));
        QVERIFY(!tip->autoFillBackground());

        QImage img(tip->size(), QImage::Format_ARGB32);
        img.fill(Qt::transparent);
        tip->render(&img);
        QVERIFY2(qAlpha(img.pixel(0, 0)) < 64,
                 qPrintable(QStringLiteral("expected translucent corner pixel at (0,0), got alpha=%1")
                                .arg(qAlpha(img.pixel(0, 0)))));
        QCOMPARE(qAlpha(img.pixel(img.width() / 2, img.height() / 2)), 255);

        // Fallback in MenuPopupStyle must also style an unstyled QCompleter popup.
        QLineEdit edit(&host);
        auto *completer = new QCompleter(new QStringListModel({QStringLiteral("/_search"), QStringLiteral("/_cat")}, &edit), &edit);
        edit.setCompleter(completer);
        auto *popup = completer->popup();
        QVERIFY(popup);
        popup->ensurePolished();
        QVERIFY(popup->property("_quesailPopupListStyled").toBool());
        QVERIFY(popup->windowFlags() & Qt::FramelessWindowHint);
        QVERIFY(popup->windowFlags() & Qt::NoDropShadowWindowHint);
        QVERIFY(popup->testAttribute(Qt::WA_TranslucentBackground));
    }
};

QTEST_MAIN(MenuIndicatorTest)
#include "menu_indicator_test.moc"
