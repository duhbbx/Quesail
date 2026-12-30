// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "object_list_filter.hpp"
#include "objects_pane.hpp"
#include "search_highlights.hpp"
#include "select.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QPainter>
#include <QPixmap>
#include <QScopeGuard>
#include <QScrollBar>
#include <QStyleFactory>
#include <QStyleOptionComboBox>
#include <QStyleOptionViewItem>
#include <QTableView>
#include <QTest>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItem>

using namespace quesail;
using namespace quesail::ui;

namespace {

int countHighlightTintedPixels(const QImage &img, const QColor &warningColor) {
    int count = 0;
    for (int y = 0; y < img.height(); ++y) {
        for (int x = 0; x < img.width(); ++x) {
            const QColor px = img.pixelColor(x, y);
            const int dr = qAbs(px.red() - warningColor.red());
            const int dg = qAbs(px.green() - warningColor.green());
            const int db = qAbs(px.blue() - warningColor.blue());
            if (px.red() > px.blue() + 12 && (dr + dg + db) < 280)
                ++count;
        }
    }
    return count;
}

CatalogNode makeTableNode(const QString &name) {
    CatalogNode n;
    n.kind = QStringLiteral("table");
    n.database = QStringLiteral("golf_booking");
    n.schema = QStringLiteral("golf_booking");
    n.name = name;
    n.object = name;
    return n;
}

} // namespace

class ObjectListFilterTest final : public QObject {
    Q_OBJECT

private slots:
    void comboBoxEditFieldHasNoExcessRightGap() {
        const QString prevStyleName = QApplication::style() ? QApplication::style()->objectName() : QString();
        auto *chromeStyle = new ChromeStyle;
        QApplication::setStyle(chromeStyle);
        const auto restore = qScopeGuard([prevStyleName] {
            quesail::setCurrentThemeId(QStringLiteral("light"));
            if (!prevStyleName.isEmpty()) {
                if (auto *s = QStyleFactory::create(prevStyleName))
                    QApplication::setStyle(s);
            }
        });

        ContextSelect combo;
        applyTheme(&combo);
        QPixmap pm(16, 16);
        pm.fill(Qt::blue);
        combo.addItem(QIcon(pm), QStringLiteral("太空高尔夫生产库"), QStringLiteral("c1"));
        combo.resize(170, 26);
        combo.show();
        QApplication::processEvents();

        QStyleOptionComboBox opt;
        opt.initFrom(&combo);
        opt.rect = combo.rect();
        opt.subControls = QStyle::SC_All;
        const QRect editField = combo.style()->subControlRect(QStyle::CC_ComboBox, &opt, QStyle::SC_ComboBoxEditField, &combo);
        const QRect arrow = combo.style()->subControlRect(QStyle::CC_ComboBox, &opt, QStyle::SC_ComboBoxArrow, &combo);
        const int gap = arrow.left() - editField.right() - 1;
        QVERIFY2(gap <= 8, qPrintable(QStringLiteral("Excess right gap=%1 (edit=%2,%3 arrow=%4,%5)")
                                          .arg(gap).arg(editField.left()).arg(editField.right())
                                          .arg(arrow.left()).arg(arrow.right())));
        QVERIFY(combo.property("elideCurrentText").toBool());
        combo.close();
    }

    void searchableSelectPopupsShrinkCleanlyWithoutSpuriousScrollbar() {
        const QString prevStyleName = QApplication::style() ? QApplication::style()->objectName() : QString();
        QApplication::setStyle(new ChromeStyle);
        const auto restore = qScopeGuard([prevStyleName] {
            quesail::setCurrentThemeId(QStringLiteral("light"));
            if (!prevStyleName.isEmpty()) {
                if (auto *s = QStyleFactory::create(prevStyleName))
                    QApplication::setStyle(s);
            }
        });

        auto checkPopup = [](QComboBox &combo, const char *popupName, const char *searchName, const char *listName) {
            applyTheme(&combo);
            for (int i = 0; i < 15; ++i)
                combo.addItem(i == 7 ? QStringLiteral("phone") : QStringLiteral("col_%1").arg(i));
            combo.resize(180, 26);
            combo.show();
            QApplication::processEvents();

            combo.showPopup();
            QApplication::processEvents();
            auto *popup = combo.findChild<QWidget *>(QLatin1String(popupName));
            auto *search = combo.findChild<QLineEdit *>(QLatin1String(searchName));
            auto *list = combo.findChild<QAbstractItemView *>(QLatin1String(listName));
            QVERIFY2(popup && search && list, popupName);
            QVERIFY(popup->isVisible());

            search->setText(QStringLiteral("ph"));
            QApplication::processEvents();
            QTest::qWait(20);

            QVERIFY2(popup->height() <= 105,
                     qPrintable(QStringLiteral("%1 did not shrink: height=%2").arg(popupName).arg(popup->height())));
            QVERIFY2(search->y() <= 12,
                     qPrintable(QStringLiteral("%1 search drifted down: y=%2").arg(popupName).arg(search->y())));
            QVERIFY2(list->y() - (search->y() + search->height()) <= 10,
                     qPrintable(QStringLiteral("%1 gap between search and list=%2")
                                    .arg(popupName).arg(list->y() - (search->y() + search->height()))));
            QVERIFY2(!list->verticalScrollBar()->isVisible(),
                     qPrintable(QStringLiteral("%1 shows spurious scrollbar for 1 row").arg(popupName)));
            combo.hidePopup();
            combo.close();
        };

        ContextSelect ctx(nullptr, ContextSelect::View::FieldList);
        checkPopup(ctx, "contextPickerPopup", "contextPickerSearch", "contextPickerList");

        Select sel;
        sel.setSearchMode(Select::SearchMode::Always);
        checkPopup(sel, "selectSearchPopup", "selectPopupSearch", "selectPopupList");
    }

    void objectsPaneFilterHighlightsAndPinsMatchesOnTop() {
        const QString prevStyleName = QApplication::style() ? QApplication::style()->objectName() : QString();
        QApplication::setStyle(new ChromeStyle);
        const auto restore = qScopeGuard([prevStyleName] {
            quesail::setCurrentThemeId(QStringLiteral("light"));
            if (!prevStyleName.isEmpty()) {
                if (auto *s = QStyleFactory::create(prevStyleName))
                    QApplication::setStyle(s);
            }
        });

        ObjectsPane pane;
        applyTheme(&pane);
        ConnectionProfile profile;
        profile.id = QStringLiteral("p1");
        profile.driver = DatabaseKind::MySQL;
        profile.name = QStringLiteral("Prod");
        CatalogNode folder;
        folder.kind = QStringLiteral("tables");
        folder.database = QStringLiteral("golf_booking");
        folder.schema = QStringLiteral("golf_booking");
        folder.name = QStringLiteral("tables");
        pane.setContext(profile, folder);
        pane.setNodes({
            makeTableNode(QStringLiteral("audit_log")),
            makeTableNode(QStringLiteral("bay_order")),
            makeTableNode(QStringLiteral("course_order")),
            makeTableNode(QStringLiteral("order_payment")),
            makeTableNode(QStringLiteral("users")),
        }, true, false);
        pane.resize(900, 480);
        pane.show();
        QApplication::processEvents();

        auto *filter = pane.findChild<QLineEdit *>(QStringLiteral("objectListFilter"));
        auto *toggle = pane.findChild<QToolButton *>(QStringLiteral("objectListFilterOnlyMatches"));
        auto *table = pane.findChild<QTableView *>(QStringLiteral("objectList"));
        auto *count = pane.findChild<QLabel *>(QStringLiteral("objectBrowserCount"));
        QVERIFY(filter && toggle && table && count);
        QVERIFY(toggle->isChecked());
        QCOMPARE(toggle->toolButtonStyle(), Qt::ToolButtonTextBesideIcon);
        QCOMPARE(toggle->text(), QStringLiteral("仅匹配"));
        QVERIFY(!toggle->icon().isNull());
        QVERIFY(toggle->property("optionsActive").toBool());

        filter->setText(QStringLiteral("order"));
        QApplication::processEvents();
        QCOMPARE(table->model()->rowCount(), 3);

        // Verify search highlight actually paints despite sortRole (QString) sharing Qt::UserRole + 1.
        const QModelIndex firstIdx = table->model()->index(0, 0);
        QCOMPARE(firstIdx.data(Qt::DisplayRole).toString(), QStringLiteral("bay_order"));
        QStyleOptionViewItem opt;
        opt.rect = QRect(0, 0, 220, 24);
        opt.font = table->font();
        opt.fontMetrics = table->fontMetrics();
        opt.palette = table->palette();
        opt.widget = table;
        opt.state = QStyle::State_Enabled | QStyle::State_Active;
        opt.features |= QStyleOptionViewItem::HasDisplay;
        opt.text = firstIdx.data(Qt::DisplayRole).toString();
        QImage img(220, 24, QImage::Format_ARGB32_Premultiplied);
        img.fill(Qt::white);
        QPainter painter(&img);
        const bool painted = paintViewSearchHighlights(&painter, *table->style(), opt, firstIdx);
        painter.end();
        QVERIFY2(painted, "paintViewSearchHighlights failed (likely Qt::UserRole + 1 collision)");
        const int tinted = countHighlightTintedPixels(img, QColor(quesail::activeThemeSpec().colors.warning));
        QVERIFY2(tinted >= 20, qPrintable(QStringLiteral("Expected highlight pixels, got %1").arg(tinted)));

        // Uncheck "only show matches": all 5 rows shown, 3 matches pinned on top under BOTH sort orders.
        toggle->click();
        QApplication::processEvents();
        QVERIFY(!toggle->isChecked());
        QCOMPARE(toggle->text(), QStringLiteral("置顶"));
        QVERIFY(!toggle->icon().isNull());
        QVERIFY(!toggle->property("optionsActive").toBool());
        for (const QString &themeId : quesail::builtinThemeIds()) {
            quesail::setCurrentThemeId(themeId);
            applyTheme(&pane);
            QCOMPARE(toggle->toolButtonStyle(), Qt::ToolButtonTextBesideIcon);
            QCOMPARE(toggle->text(), QStringLiteral("置顶"));
            QVERIFY(!toggle->icon().isNull());
        }
        quesail::setCurrentThemeId(QStringLiteral("light"));
        applyTheme(&pane);
        QCOMPARE(table->model()->rowCount(), 5);
        QVERIFY(count->text().contains(QStringLiteral("3")));
        QVERIFY(count->text().contains(QStringLiteral("5")));

        for (Qt::SortOrder order : {Qt::AscendingOrder, Qt::DescendingOrder}) {
            table->sortByColumn(0, order);
            QApplication::processEvents();
            for (int r = 0; r < 3; ++r) {
                const QModelIndex idx = table->model()->index(r, 0);
                QVERIFY2(idx.data(Qt::DisplayRole).toString().contains(QStringLiteral("order")),
                         qPrintable(idx.data(Qt::DisplayRole).toString()));
                QVERIFY(!idx.data(searchMatchMutedRole).toBool());
            }
            for (int r = 3; r < 5; ++r) {
                const QModelIndex idx = table->model()->index(r, 0);
                QVERIFY(!idx.data(Qt::DisplayRole).toString().contains(QStringLiteral("order")));
                QVERIFY(idx.data(searchMatchMutedRole).toBool());
            }
        }

        // Wildcard + exclusion: "!payment" excludes order_payment.
        table->sortByColumn(0, Qt::AscendingOrder);
        filter->setText(QStringLiteral("order,!payment"));
        QApplication::processEvents();
        QCOMPARE(table->model()->rowCount(), 5);
        QCOMPARE(table->model()->index(0, 0).data(Qt::DisplayRole).toString(), QStringLiteral("bay_order"));
        QCOMPARE(table->model()->index(1, 0).data(Qt::DisplayRole).toString(), QStringLiteral("course_order"));
        QVERIFY(table->model()->index(2, 0).data(searchMatchMutedRole).toBool());
        toggle->click();
        QApplication::processEvents();
        QCOMPARE(table->model()->rowCount(), 2);
        pane.close();
    }

    void treeWidgetFilterPinsMatchesAndRestoresOrder() {
        QTreeWidget tree;
        tree.setHeaderHidden(true);
        auto *root = new QTreeWidgetItem(&tree, QStringList{QStringLiteral("public")});
        new QTreeWidgetItem(root, QStringList{QStringLiteral("alpha")});
        new QTreeWidgetItem(root, QStringList{QStringLiteral("bay_order")});
        new QTreeWidgetItem(root, QStringList{QStringLiteral("middle")});
        new QTreeWidgetItem(root, QStringList{QStringLiteral("course_order")});
        new QTreeWidgetItem(root, QStringList{QStringLiteral("zeta")});

        auto matcher = [](QTreeWidgetItem *item) {
            return item->text(0).contains(QStringLiteral("order"), Qt::CaseInsensitive);
        };

        // Only matches mode hides non-matching items.
        applyTreeWidgetObjectFilter(&tree, QStringLiteral("order"), true, matcher, false);
        QVERIFY(!root->isHidden());
        QVERIFY(root->child(0)->isHidden());
        QVERIFY(!root->child(1)->isHidden());
        QCOMPARE(root->child(1)->text(0), QStringLiteral("bay_order"));

        // Show all mode pins matches to top and mutes non-matching items.
        applyTreeWidgetObjectFilter(&tree, QStringLiteral("order"), false, matcher, false);
        QCOMPARE(root->child(0)->text(0), QStringLiteral("bay_order"));
        QCOMPARE(root->child(1)->text(0), QStringLiteral("course_order"));
        QCOMPARE(root->child(2)->text(0), QStringLiteral("alpha"));
        QCOMPARE(root->child(3)->text(0), QStringLiteral("middle"));
        QCOMPARE(root->child(4)->text(0), QStringLiteral("zeta"));
        for (int i = 0; i < 2; ++i) {
            QVERIFY(!root->child(i)->isHidden());
            QVERIFY(!root->child(i)->data(0, searchMatchMutedRole).toBool());
        }
        for (int i = 2; i < 5; ++i) {
            QVERIFY(!root->child(i)->isHidden());
            QVERIFY(root->child(i)->data(0, searchMatchMutedRole).toBool());
        }

        // Clearing filter restores original order and unmutes all items.
        applyTreeWidgetObjectFilter(&tree, QString{}, false, matcher, false);
        QCOMPARE(root->child(0)->text(0), QStringLiteral("alpha"));
        QCOMPARE(root->child(1)->text(0), QStringLiteral("bay_order"));
        QCOMPARE(root->child(2)->text(0), QStringLiteral("middle"));
        QCOMPARE(root->child(3)->text(0), QStringLiteral("course_order"));
        QCOMPARE(root->child(4)->text(0), QStringLiteral("zeta"));
        for (int i = 0; i < 5; ++i)
            QVERIFY(!root->child(i)->data(0, searchMatchMutedRole).toBool());
    }

    void contextSelectPopupStaysBoundedAndStableBetweenMatchesAndEmpty() {
        QWidget host;
        host.setGeometry(40, 40, 960, 760);
        auto *composer = new QFrame(&host);
        composer->setGeometry(560, 620, 360, 110);
        auto *picker = new ContextSelect(composer);
        picker->setGeometry(8, 8, 170, 24);
        picker->setPopupBoundsWidget(composer);
        picker->setPopupMaxRows(7);
        picker->setPreferPopupAbove(true);
        picker->addItems(QStringList{
            QStringLiteral("本地 Redis"),
            QStringLiteral("mysql-wire"),
            QStringLiteral("pg-wire"),
            QStringLiteral("navidog-dec04-ob-plan-tmpfs-navidog-dec04-ob-read-plan.jjywqv"),
            QStringLiteral("navidog-owned-influx3-starter"),
            QStringLiteral("navidog-owned-influx2-starter"),
            QStringLiteral("navidog-owned-mqtt-starter"),
            QStringLiteral("navidog-owned-nacos-starter"),
            QStringLiteral("alpha"),
            QStringLiteral("beta"),
            QStringLiteral("gamma"),
            QStringLiteral("delta"),
        });
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));

        picker->showPopup();
        auto *popup = picker->findChild<QFrame *>(QStringLiteral("contextPickerPopup"));
        auto *search = picker->findChild<QLineEdit *>(QStringLiteral("contextPickerSearch"));
        auto *list = picker->findChild<QListView *>(QStringLiteral("contextPickerList"));
        auto *empty = picker->findChild<QLabel *>(QStringLiteral("contextPickerEmpty"));
        QVERIFY(popup && search && list && empty);
        QTRY_VERIFY(popup->isVisible());

        const int composerLeft = composer->mapToGlobal(QPoint(0, 0)).x();
        const int composerRight = composerLeft + composer->width() - 1;
        const int pickerTop = picker->mapToGlobal(QPoint(0, 0)).y();
        QVERIFY(popup->width() <= composer->width());
        QVERIFY(popup->x() >= composerLeft);
        QVERIFY(popup->x() + popup->width() - 1 <= composerRight);
        QVERIFY(popup->y() + popup->height() <= pickerTop);

        search->setText(QStringLiteral("re"));
        QTRY_VERIFY(list->isVisible());
        const QRect matchRect = popup->geometry();
        QVERIFY(matchRect.y() + matchRect.height() <= pickerTop);

        search->setText(QStringLiteral("rrrr"));
        QTRY_VERIFY(empty->isVisible());
        QVERIFY(!list->isVisible());
        QVERIFY(popup->y() + popup->height() <= pickerTop);
        QCOMPARE(popup->geometry(), matchRect);
        picker->hidePopup();

        // Also verify Select(SearchMode::Always) opened above stays locked in geometry on empty match.
        Select sel(composer);
        sel.setGeometry(8, 40, 170, 24);
        sel.setSearchMode(Select::SearchMode::Always);
        sel.addItems(QStringList{QStringLiteral("one"), QStringLiteral("two"), QStringLiteral("three"),
                                 QStringLiteral("four"), QStringLiteral("five"), QStringLiteral("six"),
                                 QStringLiteral("seven"), QStringLiteral("eight")});
        sel.show();
        sel.showPopup();
        auto *selPopup = sel.findChild<QFrame *>(QStringLiteral("selectSearchPopup"));
        auto *selSearch = sel.findChild<QLineEdit *>(QStringLiteral("selectPopupSearch"));
        auto *selEmpty = sel.findChild<QLabel *>(QStringLiteral("selectPopupEmpty"));
        QVERIFY(selPopup && selSearch && selEmpty);
        QTRY_VERIFY(selPopup->isVisible());
        const int selTop = sel.mapToGlobal(QPoint(0, 0)).y();
        if (selPopup->y() + selPopup->height() <= selTop) {
            const QRect selRect = selPopup->geometry();
            selSearch->setText(QStringLiteral("zzzzzz"));
            QTRY_VERIFY(selEmpty->isVisible());
            QVERIFY(selPopup->y() + selPopup->height() <= selTop);
            QCOMPARE(selPopup->geometry(), selRect);
        }
        sel.hidePopup();
    }

    void contextSelectMatchesUnifiedSelectDropdownStyle() {
        const auto &c = quesail::activeThemeSpec().colors;
        auto closeColor = [](const QColor &a, const QColor &b, int tol = 18) {
            return qAbs(a.red() - b.red()) <= tol &&
                   qAbs(a.green() - b.green()) <= tol &&
                   qAbs(a.blue() - b.blue()) <= tol;
        };

        QWidget host;
        host.setGeometry(40, 40, 480, 320);
        auto *picker = new ContextSelect(&host);
        picker->setGeometry(16, 16, 220, 28);
        picker->addItem(QStringLiteral("alpha_db"), QStringLiteral("alpha_db"));
        picker->addItem(QStringLiteral("beta_db"), QStringLiteral("beta_db"));
        picker->setCurrentIndex(1);
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));

        picker->showPopup();
        auto *popup = picker->findChild<QFrame *>(QStringLiteral("contextPickerPopup"));
        auto *list = picker->findChild<QListView *>(QStringLiteral("contextPickerList"));
        QVERIFY(popup && list && list->model() && list->itemDelegate());
        QTRY_VERIFY(popup->isVisible());

        const int expectedHeight = qMax(30, list->fontMetrics().height() + 10);
        QCOMPARE(list->sizeHintForRow(1), expectedHeight);

        const QSize imgSize(240, expectedHeight);
        QImage img(imgSize, QImage::Format_ARGB32_Premultiplied);
        img.fill(QColor(c.bgSurface));
        {
            QPainter p(&img);
            QStyleOptionViewItem opt;
            opt.initFrom(list);
            opt.rect = QRect(0, 0, imgSize.width(), imgSize.height());
            opt.font = list->font();
            opt.fontMetrics = list->fontMetrics();
            opt.state |= QStyle::State_Enabled;
            list->itemDelegate()->paint(&p, opt, list->model()->index(1, 0));
        }

        const QRect row = QRect(0, 0, imgSize.width(), imgSize.height()).adjusted(3, 1, -3, -1);
        // Outer horizontal margin stays surface background (inset row matches Select).
        QVERIFY(closeColor(img.pixelColor(1, row.center().y()), QColor(c.bgSurface), 6));
        // Selected row uses accentSoft fill, not a solid left accent bar.
        QVERIFY(closeColor(img.pixelColor(row.left() + 8, row.top() + 3), QColor(c.accentSoft), 8));
        int accentBarPixels = 0;
        for (int y = row.center().y() - 6; y <= row.center().y() + 6; ++y) {
            if (closeColor(img.pixelColor(row.left() + 4, y), QColor(c.accent), 12))
                ++accentBarPixels;
        }
        QCOMPARE(accentBarPixels, 0);

        // Right-aligned checkmark renders in accentText inside [row.right() - 22, row.right() - 8].
        int rightCheckPixels = 0;
        for (int y = row.center().y() - 6; y <= row.center().y() + 6; ++y) {
            for (int x = row.right() - 22; x <= row.right() - 8; ++x) {
                if (closeColor(img.pixelColor(x, y), QColor(c.accentText), 40))
                    ++rightCheckPixels;
            }
        }
        QVERIFY2(rightCheckPixels > 0, "Expected right-aligned checkmark pixels on selected ContextSelect row");

        // With copyContextNames enabled, checkmark shifts left of copy button and clicking copy copies without closing.
        picker->setProperty("copyContextNames", true);
        QImage copyImg(imgSize, QImage::Format_ARGB32_Premultiplied);
        copyImg.fill(QColor(c.bgSurface));
        {
            QPainter p(&copyImg);
            QStyleOptionViewItem opt;
            opt.initFrom(list);
            opt.rect = QRect(0, 0, imgSize.width(), imgSize.height());
            opt.font = list->font();
            opt.fontMetrics = list->fontMetrics();
            opt.state |= QStyle::State_Enabled;
            list->itemDelegate()->paint(&p, opt, list->model()->index(1, 0));
        }
        constexpr int copyWidth = 28;
        int shiftedCheckPixels = 0;
        for (int y = row.center().y() - 6; y <= row.center().y() + 6; ++y) {
            for (int x = row.right() - copyWidth - 18; x <= row.right() - copyWidth - 4; ++x) {
                if (closeColor(copyImg.pixelColor(x, y), QColor(c.accentText), 40))
                    ++shiftedCheckPixels;
            }
        }
        QVERIFY2(shiftedCheckPixels > 0, "Expected checkmark shifted left of copy button");

        QApplication::clipboard()->setText(QStringLiteral("sentinel"));
        const QModelIndex row0 = list->model()->index(0, 0);
        const QRect row0Inset = list->visualRect(row0).adjusted(3, 1, -3, -1);
        const QPoint copyClickPos(row0Inset.right() - copyWidth / 2, row0Inset.center().y());
        QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, copyClickPos);
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("alpha_db"));
        QCOMPARE(picker->currentIndex(), 1);
        QVERIFY(popup->isVisible());
        picker->hidePopup();
    }
};

QTEST_MAIN(ObjectListFilterTest)
#include "object_list_filter_test.moc"
