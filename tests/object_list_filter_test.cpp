// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "bi_dashboard_dialogs.hpp"
#include "bi_dashboard_pane.hpp"
#include "chart_view_widget.hpp"
#include "chrome_buttons.hpp"
#include "object_list_filter.hpp"
#include "objects_pane.hpp"
#include "search_highlights.hpp"
#include "select.hpp"
#include "theme_style.hpp"

#include <QAbstractItemView>
#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QFormLayout>
#include <QFrame>
#include <QHBoxLayout>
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
#include <QTemporaryDir>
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

    void queryDatabaseAndSchemaLeadingIconLeftMarginIsCompact() {
        const QString prevStyle = QApplication::style() ? QApplication::style()->objectName() : QString();
        QApplication::setStyle(new ChromeStyle);
        const auto restoreStyle = qScopeGuard([prevStyle] {
            if (!prevStyle.isEmpty()) {
                if (auto *s = QStyleFactory::create(prevStyle))
                    QApplication::setStyle(s);
            }
        });

        QWidget toolbar;
        toolbar.setObjectName(QStringLiteral("queryToolbar"));
        auto *layout = new QHBoxLayout(&toolbar);
        layout->setContentsMargins(3, 3, 3, 3);
        layout->setSpacing(4);

        QPixmap solidPm(16, 16);
        solidPm.fill(QColor(0, 140, 220));
        const QIcon solidIcon(solidPm);

        auto makePicker = [&](const QString &objName, const QString &text) {
            auto *picker = new ContextSelect(&toolbar);
            picker->setObjectName(objName);
            picker->setEditable(true);
            picker->setMinimumWidth(140);
            picker->addItem(text, text);
            picker->setCurrentIndex(0);
            if (auto *edit = picker->lineEdit()) {
                auto *act = edit->addAction(solidIcon, QLineEdit::LeadingPosition);
                act->setObjectName(QStringLiteral("queryContextIcon"));
            }
            layout->addWidget(picker);
            return picker;
        };

        auto *dbPicker = makePicker(QStringLiteral("queryDatabase"), QStringLiteral("opengauss"));
        auto *schemaPicker = makePicker(QStringLiteral("querySchema"), QStringLiteral("default"));
        applyTheme(&toolbar);
        toolbar.show();
        QApplication::processEvents();

        auto closeColor = [](const QColor &a, const QColor &b, int tol) {
            return qAbs(a.red() - b.red()) <= tol &&
                   qAbs(a.green() - b.green()) <= tol &&
                   qAbs(a.blue() - b.blue()) <= tol;
        };

        for (auto *picker : {dbPicker, schemaPicker}) {
            auto *edit = picker->lineEdit();
            QVERIFY(edit);
            auto *iconBtn = edit->findChild<QToolButton *>();
            QVERIFY(iconBtn);
            const QImage img = picker->grab().toImage();
            const qreal dpr = img.devicePixelRatio();
            int firstIconX = -1;
            const int midY = img.height() / 2;
            const int scanLimit = qMin(img.width(), int(32 * dpr));
            for (int x = 0; x < scanLimit; ++x) {
                if (closeColor(img.pixelColor(x, midY), QColor(0, 140, 220), 25)) {
                    firstIconX = qRound(x / dpr);
                    break;
                }
            }
            const int btnX = iconBtn->mapTo(picker, QPoint(0, 0)).x();
            qInfo() << picker->objectName()
                    << "editX=" << edit->x()
                    << "btnX=" << btnX
                    << "btnW=" << iconBtn->width()
                    << "firstIconX=" << firstIconX;
            QVERIFY2(firstIconX >= 0,
                     qPrintable(QStringLiteral("%1 icon pixel not found").arg(picker->objectName())));
            QVERIFY2(firstIconX >= 3 && firstIconX <= 10,
                     qPrintable(QStringLiteral("%1 firstIconX=%2 (btnX=%3 editX=%4)")
                                    .arg(picker->objectName())
                                    .arg(firstIconX)
                                    .arg(btnX)
                                    .arg(edit->x())));
        }

        auto measureSolidIconX = [&](QWidget *target) {
            const QImage img = target->grab().toImage();
            const qreal dpr = img.devicePixelRatio();
            const int midY = img.height() / 2;
            const int scanLimit = qMin(img.width(), int(32 * dpr));
            for (int x = 0; x < scanLimit; ++x) {
                if (closeColor(img.pixelColor(x, midY), QColor(0, 140, 220), 25))
                    return qRound(x / dpr);
            }
            return -1;
        };

        auto replaceLeadingActionIcon = [&](QLineEdit *edit) {
            const auto acts = edit->actions();
            for (QAction *act : acts) {
                if (act && !act->icon().isNull()) {
                    act->setIcon(solidIcon);
                    break;
                }
            }
        };

        // 2. Direct TextInput with LeadingPosition icon.
        auto *directSearch = new TextInput;
        directSearch->setObjectName(QStringLiteral("directSearchTest"));
        directSearch->setFixedWidth(200);
        directSearch->addAction(solidIcon, QLineEdit::LeadingPosition);
        applyTheme(directSearch);
        directSearch->show();
        QApplication::processEvents();
        QCOMPARE(directSearch->property("hasLeadingIcon").toBool(), true);
        const int directIconX = measureSolidIconX(directSearch);
        qInfo() << "directSearch firstIconX=" << directIconX;
        QVERIFY2(directIconX >= 3 && directIconX <= 10,
                 qPrintable(QStringLiteral("directSearch firstIconX=%1").arg(directIconX)));
        directSearch->close();
        delete directSearch;

        // 3. TextInput accessed via QLineEdit* base pointer.
        auto *baseTyped = new TextInput;
        baseTyped->setObjectName(QStringLiteral("baseTypedSearchTest"));
        baseTyped->setFixedWidth(200);
        QLineEdit *asLineEdit = baseTyped;
        asLineEdit->addAction(solidIcon, QLineEdit::LeadingPosition);
        applyTheme(baseTyped);
        baseTyped->show();
        QApplication::processEvents();
        QCOMPARE(baseTyped->property("hasLeadingIcon").toBool(), true);
        const int baseIconX = measureSolidIconX(baseTyped);
        qInfo() << "baseTypedSearch firstIconX=" << baseIconX;
        QVERIFY2(baseIconX >= 3 && baseIconX <= 10,
                 qPrintable(QStringLiteral("baseTypedSearch firstIconX=%1").arg(baseIconX)));
        baseTyped->close();
        delete baseTyped;

        // 4. Plain TextInput with TrailingPosition action stays unmarked.
        auto *trailingOnly = new TextInput;
        trailingOnly->setObjectName(QStringLiteral("trailingOnlyTest"));
        trailingOnly->setFixedWidth(200);
        trailingOnly->setClearButtonEnabled(true);
        trailingOnly->addAction(solidIcon, QLineEdit::TrailingPosition);
        trailingOnly->setText(QStringLiteral("abc"));
        applyTheme(trailingOnly);
        trailingOnly->show();
        QApplication::processEvents();
        QCOMPARE(trailingOnly->property("hasLeadingIcon").toBool(), false);
        trailingOnly->close();
        delete trailingOnly;

        // 5. ObjectFilterBox (unifiedSearchBox="true") does not clip left edge.
        ObjectFilterBox unifiedFilter;
        unifiedFilter.setFixedWidth(260);
        auto *unifiedEdit = unifiedFilter.input();
        QVERIFY(unifiedEdit);
        replaceLeadingActionIcon(unifiedEdit);
        applyTheme(&unifiedFilter);
        unifiedFilter.show();
        QApplication::processEvents();
        const int unifiedIconX = measureSolidIconX(&unifiedFilter);
        qInfo() << "unifiedSearchBox firstIconX=" << unifiedIconX;
        QVERIFY2(unifiedIconX >= 3 && unifiedIconX <= 10,
                 qPrintable(QStringLiteral("unifiedSearchBox firstIconX=%1").arg(unifiedIconX)));
        unifiedFilter.close();

        // 6a. ContextSelect popup #contextPickerSearch.
        ContextSelect ctxPicker;
        ctxPicker.setFixedWidth(180);
        ctxPicker.addItem(QStringLiteral("alpha"), QStringLiteral("alpha"));
        ctxPicker.addItem(QStringLiteral("beta"), QStringLiteral("beta"));
        applyTheme(&ctxPicker);
        ctxPicker.show();
        ctxPicker.showPopup();
        QApplication::processEvents();
        auto *ctxSearch = ctxPicker.findChild<QLineEdit *>(QStringLiteral("contextPickerSearch"));
        if (!ctxSearch) {
            for (QWidget *top : QApplication::topLevelWidgets()) {
                if (auto *found = top->findChild<QLineEdit *>(QStringLiteral("contextPickerSearch"))) {
                    ctxSearch = found;
                    break;
                }
            }
        }
        QVERIFY(ctxSearch);
        replaceLeadingActionIcon(ctxSearch);
        QApplication::processEvents();
        const int ctxIconX = measureSolidIconX(ctxSearch);
        qInfo() << "contextPickerSearch firstIconX=" << ctxIconX;
        QVERIFY2(ctxIconX >= 3 && ctxIconX <= 10,
                 qPrintable(QStringLiteral("contextPickerSearch firstIconX=%1").arg(ctxIconX)));
        ctxPicker.hidePopup();
        ctxPicker.close();

        // 6b. Select popup #selectPopupSearch.
        Select selPicker;
        selPicker.setSearchMode(Select::SearchMode::Always);
        selPicker.setFixedWidth(180);
        selPicker.addItem(QStringLiteral("alpha"), QStringLiteral("alpha"));
        selPicker.addItem(QStringLiteral("beta"), QStringLiteral("beta"));
        applyTheme(&selPicker);
        selPicker.show();
        selPicker.showPopup();
        QApplication::processEvents();
        auto *selSearch = selPicker.findChild<QLineEdit *>(QStringLiteral("selectPopupSearch"));
        if (!selSearch) {
            for (QWidget *top : QApplication::topLevelWidgets()) {
                if (auto *found = top->findChild<QLineEdit *>(QStringLiteral("selectPopupSearch"))) {
                    selSearch = found;
                    break;
                }
            }
        }
        QVERIFY(selSearch);
        replaceLeadingActionIcon(selSearch);
        QApplication::processEvents();
        const int selIconX = measureSolidIconX(selSearch);
        qInfo() << "selectPopupSearch firstIconX=" << selIconX;
        QVERIFY2(selIconX >= 3 && selIconX <= 10,
                 qPrintable(QStringLiteral("selectPopupSearch firstIconX=%1").arg(selIconX)));
        selPicker.hidePopup();
        selPicker.close();
    }

    void objectsPaneShowsCommentColumnAndInspector() {
        using namespace quesail;
        ObjectsPane pane;
        applyTheme(&pane);
        ConnectionProfile profile;
        profile.id = QStringLiteral("pg1");
        profile.driver = DatabaseKind::PostgreSQL;
        profile.name = QStringLiteral("PG Local");
        CatalogNode folder;
        folder.kind = QStringLiteral("views");
        folder.database = QStringLiteral("app");
        folder.schema = QStringLiteral("public");
        folder.name = QStringLiteral("视图");
        pane.setContext(profile, folder);

        CatalogNode v1 = folder;
        v1.kind = QStringLiteral("view");
        v1.name = v1.object = QStringLiteral("v_active_users");
        v1.detail = QStringLiteral("VIEW");
        v1.comment = QStringLiteral("活跃用户视图");

        CatalogNode v2 = v1;
        v2.name = v2.object = QStringLiteral("v_empty_comment");
        v2.comment.clear();

        pane.setNodes({v1, v2}, true, false);
        pane.resize(960, 480);
        pane.show();
        QApplication::processEvents();

        auto *table = pane.findChild<QTableView *>(QStringLiteral("objectList"));
        auto *filter = pane.findChild<QLineEdit *>(QStringLiteral("objectListFilter"));
        QVERIFY(table && table->model() && filter);
        QCOMPARE(table->model()->columnCount(), 5);
        QCOMPARE(table->model()->headerData(4, Qt::Horizontal).toString(), QStringLiteral("注释"));

        const auto m1 = table->model()->match(table->model()->index(0, 0), Qt::DisplayRole,
                                              QStringLiteral("v_active_users"), 1, Qt::MatchExactly);
        const auto m2 = table->model()->match(table->model()->index(0, 0), Qt::DisplayRole,
                                              QStringLiteral("v_empty_comment"), 1, Qt::MatchExactly);
        QCOMPARE(m1.size(), 1);
        QCOMPARE(m2.size(), 1);
        QCOMPARE(table->model()->index(m1.front().row(), 4).data().toString(), QStringLiteral("活跃用户视图"));
        QCOMPARE(table->model()->index(m2.front().row(), 4).data().toString(), QStringLiteral("—"));

        table->selectRow(m1.front().row());
        QApplication::processEvents();
        bool foundInInspector = false;
        for (auto *label : pane.findChildren<QLabel *>(QStringLiteral("objectPropertyValue"))) {
            if (label->text() == QStringLiteral("活跃用户视图")) {
                foundInInspector = true;
                break;
            }
        }
        QVERIFY(foundInInspector);

        filter->setText(QStringLiteral("活跃用户"));
        QApplication::processEvents();
        QCOMPARE(table->model()->rowCount(), 1);
        QCOMPARE(table->model()->index(0, 0).data().toString(), QStringLiteral("v_active_users"));
    }

    void narrowSelectPopupFitsAllItemsWithoutEliding() {
        using namespace quesail::ui;
        QWidget host;
        applyTheme(&host);
        host.resize(400, 300);
        host.show();

        // Case A: mirrors Chart "类型" combo box (5 items, narrow closed width).
        {
            Select sel(&host);
            sel.addItems({QStringLiteral("柱状图"), QStringLiteral("折线图"),
                          QStringLiteral("面积图"), QStringLiteral("饼图"),
                          QStringLiteral("散点图")});
            sel.setGeometry(16, 16, 72, 28);
            sel.show();
            QApplication::processEvents();

            sel.showPopup();
            auto *popup = sel.view()->window();
            QTRY_VERIFY(popup->isVisible());
            QCOMPARE(popup->objectName(), QStringLiteral("selectPopup"));
            QVERIFY2(popup->width() > sel.width(),
                     qPrintable(QStringLiteral("popup=%1 sel=%2").arg(popup->width()).arg(sel.width())));
            QFont f = sel.view()->font();
            f.setWeight(QFont::DemiBold);
            const int availableLabelW = popup->width() - 8 - 6 - 12 - 27;
            const int textW = QFontMetrics(f).horizontalAdvance(QStringLiteral("柱状图"));
            QVERIFY2(availableLabelW >= textW,
                     qPrintable(QStringLiteral("labelW=%1 textW=%2 popupW=%3")
                                    .arg(availableLabelW).arg(textW).arg(popup->width())));
            sel.hidePopup();
            QApplication::processEvents();
        }

        // Case B: long labels with < 6 items expand popup to avoid elision.
        {
            Select sel(&host);
            const QString longest = QStringLiteral("PostgreSQL 16 (production-primary)");
            sel.addItems({QStringLiteral("SQLite"), longest, QStringLiteral("MySQL 8")});
            sel.setGeometry(16, 60, 80, 28);
            sel.show();
            QApplication::processEvents();

            sel.showPopup();
            auto *popup = sel.view()->window();
            QTRY_VERIFY(popup->isVisible());
            QFont f = sel.view()->font();
            f.setWeight(QFont::DemiBold);
            const int availableLabelW = popup->width() - 8 - 6 - 12 - 27;
            const int textW = QFontMetrics(f).horizontalAdvance(longest);
            QVERIFY2(availableLabelW >= textW,
                     qPrintable(QStringLiteral("labelW=%1 textW=%2 popupW=%3")
                                    .arg(availableLabelW).arg(textW).arg(popup->width())));
            sel.hidePopup();
            QApplication::processEvents();
        }

        // Case C: icon + text with < 6 items accounts for the 23px icon slot.
        {
            QPixmap px(16, 16);
            px.fill(Qt::red);
            const QIcon icon(px);
            Select sel(&host);
            sel.addItem(icon, QStringLiteral("柱状图对比"));
            sel.addItem(icon, QStringLiteral("折线图趋势"));
            sel.setGeometry(16, 104, 72, 28);
            sel.show();
            QApplication::processEvents();

            sel.showPopup();
            auto *popup = sel.view()->window();
            QTRY_VERIFY(popup->isVisible());
            QFont f = sel.view()->font();
            f.setWeight(QFont::DemiBold);
            const int availableLabelW = popup->width() - 8 - 6 - 12 - 23 - 27;
            const int textW = QFontMetrics(f).horizontalAdvance(QStringLiteral("柱状图对比"));
            QVERIFY2(availableLabelW >= textW,
                     qPrintable(QStringLiteral("labelW=%1 textW=%2 popupW=%3")
                                    .arg(availableLabelW).arg(textW).arg(popup->width())));
            sel.hidePopup();
            QApplication::processEvents();
        }
    }

    void chartViewWidgetHandlesLargeValuesAndSetSpec() {
        QueryResult result;
        result.columns = QStringList{QStringLiteral("month"), QStringLiteral("amount")};
        result.columnTypes = QStringList{QStringLiteral("text"), QStringLiteral("numeric")};
        result.rows = {
            {QStringLiteral("2026-12"), 784578408.0},
            {QStringLiteral("2026-11"), 980369564.0},
            {QStringLiteral("2026-10"), 1508542194.0},
            {QStringLiteral("2026-09"), 1945512228.0},
            {QStringLiteral("2026-08"), 1709393062.0},
            {QStringLiteral("2026-07"), 1790379520.0},
            {QStringLiteral("2026-06"), 2659714353.0},
            {QStringLiteral("2026-05"), 2566756809.0},
            {QStringLiteral("2026-04"), 2688293695.0},
            {QStringLiteral("2026-03"), 2366437643.0},
            {QStringLiteral("2026-02"), 1878333431.0},
            {QStringLiteral("2026-01"), 2286793638.0}
        };

        ChartViewWidget chart;
        chart.setObjectName(QStringLiteral("quickResultChart"));
        chart.xColumnSelect()->setObjectName(QStringLiteral("biCategory"));
        chart.yColumnSelect()->setObjectName(QStringLiteral("biMetric"));
        chart.setResult(result);

        auto *categoryCombo = chart.findChild<QComboBox *>(QStringLiteral("biCategory"));
        auto *metricCombo = chart.findChild<QComboBox *>(QStringLiteral("biMetric"));
        QVERIFY(categoryCombo && metricCombo);
        QCOMPARE(categoryCombo->currentText(), QStringLiteral("month"));
        QCOMPARE(metricCombo->currentText(), QStringLiteral("amount"));
        QCOMPARE(chart.spec().xColumn, 0);
        QCOMPARE(chart.spec().yColumn, 1);

        const ChartKind kinds[] = {
            ChartKind::Bar, ChartKind::HorizontalBar, ChartKind::StackedBar,
            ChartKind::Line, ChartKind::Area, ChartKind::Donut,
            ChartKind::Pie, ChartKind::Combo, ChartKind::Scatter, ChartKind::Kpi
        };
        for (const ChartKind kind : kinds) {
            ChartSpec s = chart.spec();
            s.kind = kind;
            s.maxCategories = 200;
            chart.setSpec(s);
            QCOMPARE(chart.spec().kind, kind);
            QCOMPARE(chart.spec().maxCategories, 200);

            for (const QSize sz : {QSize(520, 320), QSize(940, 560)}) {
                chart.resize(sz);
                chart.show();
                QApplication::processEvents();
                const QPixmap pm = chart.grab();
                QVERIFY(!pm.isNull());
                QVERIFY(pm.width() > 0 && pm.height() > 0);
            }
        }

        chart.applyRecommendation();
        chart.setCompactMode(true);
        const QPixmap compactPm = chart.grab();
        QVERIFY(!compactPm.isNull());
        chart.setCompactMode(false);

        // Verify Top-N NumberInput inner QLineEdit has enough width without double-padding clipping.
        applyTheme(&chart);
        auto *topN = chart.findChild<QSpinBox *>();
        QVERIFY(topN);
        topN->setValue(500);
        chart.resize(1100, 620);
        chart.show();
        QApplication::processEvents();
        auto *innerEdit = topN->findChild<QLineEdit *>();
        QVERIFY(innerEdit);
        const int neededW = innerEdit->fontMetrics().horizontalAdvance(QStringLiteral("500")) + 4;
        QVERIFY2(innerEdit->contentsRect().width() >= neededW,
                 qPrintable(QStringLiteral("innerEdit=%1 needed=%2 topN=%3")
                                .arg(innerEdit->contentsRect().width())
                                .arg(neededW)
                                .arg(topN->width())));
    }

    void biDashboardPaneSupportsV2CardsFiltersAndPresentationMode() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        BiDashboardPane pane(dir.filePath(QStringLiteral("bi.json")));

        BiDashboard d;
        d.id = QStringLiteral("dash-1");
        d.name = QStringLiteral("Exec Overview");
        d.params.push_back({QStringLiteral("days"), QStringLiteral("Days"), QStringLiteral("30"), QStringLiteral("30"),
                            QStringList{QStringLiteral("7"), QStringLiteral("30")}});
        BiDashboardCard kpi;
        kpi.id = QStringLiteral("k1");
        kpi.title = QStringLiteral("GMV");
        kpi.cardType = BiCardType::Kpi;
        kpi.colSpan = 4;
        kpi.heightPx = 210;
        d.cards.push_back(kpi);
        BiDashboardCard md;
        md.id = QStringLiteral("m1");
        md.title = QStringLiteral("Notes");
        md.cardType = BiCardType::Markdown;
        md.colSpan = 8;
        md.markdownContent = QStringLiteral("## Hello BI");
        d.cards.push_back(md);
        BiDashboardCard tbl;
        tbl.id = QStringLiteral("t1");
        tbl.title = QStringLiteral("Detail");
        tbl.cardType = BiCardType::Table;
        tbl.colSpan = 12;
        d.cards.push_back(tbl);

        pane.setDashboards({d});
        pane.resize(1100, 760);
        pane.show();
        QApplication::processEvents();

        auto *filterBar = pane.findChild<QFrame *>(QStringLiteral("biFilterBar"));
        QVERIFY(filterBar && filterBar->isVisible());
        pane.setPresentationMode(true);
        QVERIFY(pane.isPresentationMode());
        auto *pBar = pane.findChild<QWidget *>(QStringLiteral("biPresentationBar"));
        QVERIFY(pBar && pBar->isVisible());
        pane.setPresentationMode(false);
        QVERIFY(!pane.isPresentationMode());
        const QPixmap pm = pane.grab();
        QVERIFY(!pm.isNull());

        // Verify DashboardSettingsDialog QFormLayout is left-aligned and stretches fields.
        DashboardSettingsDialog settingsDlg(&d);
        settingsDlg.resize(620, 480);
        settingsDlg.show();
        QApplication::processEvents();
        auto *form = settingsDlg.findChild<QFormLayout *>();
        QVERIFY(form);
        QVERIFY(form->formAlignment().testFlag(Qt::AlignLeft));
        QCOMPARE(form->fieldGrowthPolicy(), QFormLayout::AllNonFixedFieldsGrow);
        auto *nameEdit = settingsDlg.findChild<QLineEdit *>();
        QVERIFY(nameEdit);
        QVERIFY2(nameEdit->width() >= 360,
                 qPrintable(QStringLiteral("nameEdit width=%1").arg(nameEdit->width())));

        // Verify EditBiCardDialog uses flat cardPanel sections, full-width title, and unclipped spinboxes,
        // and supports switching connection -> database -> schema via searchable Select dropdowns.
        ConnectionProfile sampleConn;
        sampleConn.id = QStringLiteral("conn-1");
        sampleConn.name = QStringLiteral("Prod DB");
        sampleConn.driver = DatabaseKind::PostgreSQL;
        sampleConn.database = QStringLiteral("analytics");

        ConnectionProfile secondConn;
        secondConn.id = QStringLiteral("conn-2");
        secondConn.name = QStringLiteral("Sales DB");
        secondConn.driver = DatabaseKind::PostgreSQL;
        secondConn.database = QStringLiteral("sales_db");

        quesail::ui::BiNamespaceProviders nsProviders;
        nsProviders.cachedDatabases = [](const QString &connId) -> QStringList {
            if (connId == QLatin1String("conn-1"))
                return QStringList{QStringLiteral("opengauss"), QStringLiteral("test"), QStringLiteral("analytics")};
            if (connId == QLatin1String("conn-2"))
                return QStringList{QStringLiteral("sales_db")};
            return {};
        };
        nsProviders.cachedSchemas = [](const QString &connId, const QString &db) -> QStringList {
            if (connId == QLatin1String("conn-1") && db == QLatin1String("test"))
                return QStringList{QStringLiteral("public"), QStringLiteral("hr")};
            if (connId == QLatin1String("conn-1") && db == QLatin1String("opengauss"))
                return QStringList{QStringLiteral("public")};
            return {};
        };

        EditBiCardDialog cardDlg({sampleConn, secondConn}, d.params, nullptr, BiCardType::Chart, nullptr, nsProviders);
        cardDlg.resize(720, 640);
        cardDlg.show();
        QApplication::processEvents();

        int visibleCardPanels = 0;
        for (auto *frame : cardDlg.findChildren<QFrame *>()) {
            if (frame->isVisible() && frame->property("cardPanel").toBool())
                ++visibleCardPanels;
        }
        QCOMPARE(visibleCardPanels, 3);

        QLineEdit *cardTitleEdit = nullptr;
        for (auto *edit : cardDlg.findChildren<QLineEdit *>()) {
            if (edit->placeholderText().contains(QStringLiteral("每日订单"))) {
                cardTitleEdit = edit;
                break;
            }
        }
        QVERIFY(cardTitleEdit);
        QVERIFY2(cardTitleEdit->width() >= 480,
                 qPrintable(QStringLiteral("cardTitleEdit width=%1").arg(cardTitleEdit->width())));

        int checkedSpins = 0;
        for (auto *spin : cardDlg.findChildren<QSpinBox *>()) {
            if (!spin->isVisible() || spin->maximum() > 500)
                continue;
            auto *innerEdit = spin->findChild<QLineEdit *>();
            QVERIFY(innerEdit);
            const int neededW = innerEdit->fontMetrics().horizontalAdvance(QStringLiteral("500")) + 4;
            QVERIFY2(innerEdit->contentsRect().width() >= neededW,
                     qPrintable(QStringLiteral("spin innerEdit=%1 needed=%2 spinW=%3 max=%4")
                                    .arg(innerEdit->contentsRect().width())
                                    .arg(neededW)
                                    .arg(spin->width())
                                    .arg(spin->maximum())));
            ++checkedSpins;
        }
        QCOMPARE(checkedSpins, 5);

        // Locate connection, database, and schema Select dropdowns.
        QComboBox *connSel = nullptr;
        QComboBox *dbSel = nullptr;
        QComboBox *schemaSel = nullptr;
        for (auto *sel : cardDlg.findChildren<QComboBox *>()) {
            if (sel->findData(QStringLiteral("conn-1")) >= 0)
                connSel = sel;
            else if (sel->lineEdit() && sel->lineEdit()->placeholderText() == QStringLiteral("可选数据库"))
                dbSel = sel;
            else if (sel->lineEdit() && sel->lineEdit()->placeholderText() == QStringLiteral("可选 Schema"))
                schemaSel = sel;
        }
        QVERIFY(connSel && dbSel && schemaSel);
        QCOMPARE(dbSel->count(), 3);
        QVERIFY(dbSel->findData(QStringLiteral("test")) >= 0);
        QVERIFY(dbSel->findData(QStringLiteral("opengauss")) >= 0);
        QVERIFY(dbSel->findData(QStringLiteral("analytics")) >= 0);

        // Switch database from analytics -> test and verify schema dropdown updates.
        const int testDbIdx = dbSel->findData(QStringLiteral("test"));
        dbSel->setCurrentIndex(testDbIdx);
        emit dbSel->activated(testDbIdx);
        QApplication::processEvents();
        QVERIFY(schemaSel->findData(QStringLiteral("hr")) >= 0);
        const int hrIdx = schemaSel->findData(QStringLiteral("hr"));
        schemaSel->setCurrentIndex(hrIdx);

        const BiDashboardCard data = cardDlg.cardData({});
        QCOMPARE(data.connectionId, QStringLiteral("conn-1"));
        QCOMPARE(data.database, QStringLiteral("test"));
        QCOMPARE(data.schema, QStringLiteral("hr"));

        // Switch connection -> conn-2 and verify database dropdown updates to sales_db.
        connSel->setCurrentIndex(connSel->findData(QStringLiteral("conn-2")));
        QApplication::processEvents();
        QCOMPARE(dbSel->count(), 1);
        QCOMPARE(dbSel->currentText(), QStringLiteral("sales_db"));
    }
};

QTEST_MAIN(ObjectListFilterTest)
#include "object_list_filter_test.moc"
