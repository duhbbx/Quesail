// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "application_settings.hpp"
#include "editor.hpp"
#include "font_picker_helpers.hpp"
#include "quesail/local_store.hpp"
#include "select.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QPushButton>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

using namespace quesail;
using namespace quesail::ui;

class FontSettingsTest final : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        registerBundledAndCustomUiFonts();
    }

    void monospaceFontsPrioritizedAndPreviewedInEditorAndUiDropdowns() {
        const QStringList mono = availableMonospaceFontFamilies();
        QVERIFY(!mono.isEmpty());

        Select editorCombo;
        populateFontSelect(&editorCombo, FontPickerKind::Editor, {});
        QVERIFY(editorCombo.count() > 1);
        QCOMPARE(editorCombo.itemData(0).toString(), QString{});

        for (int i = 1; i < editorCombo.count(); ++i) {
            const QString fam = editorCombo.itemData(i).toString();
            QVERIFY2(!fam.isEmpty(), qPrintable(QStringLiteral("empty itemData at row %1").arg(i)));
            const QVariant fontVar = editorCombo.itemData(i, Qt::FontRole);
            if (fontVar.isValid()) {
                const QFont previewFont = fontVar.value<QFont>();
                QCOMPARE(previewFont.family().compare(fam, Qt::CaseInsensitive), 0);
            }
        }
        QVERIFY(editorCombo.itemData(1, Qt::FontRole).isValid());

        // First non-default entries in Editor combo must match availableMonospaceFontFamilies().
        QCOMPARE(editorCombo.itemData(1).toString(), mono.first());
        QVERIFY(editorCombo.itemText(1).contains(QStringLiteral("等宽")));

        Select uiCombo;
        populateFontSelect(&uiCombo, FontPickerKind::Ui, {});
        QCOMPARE(uiCombo.itemData(0).toString(), QString{});
        QVERIFY(uiCombo.findData(QStringLiteral("LXGW Neo XiHei")) >= 0);

        bool foundCuratedMonoInUi = false;
        for (const QString &fam : curatedMonospaceFontFamilies()) {
            const int idx = uiCombo.findData(fam);
            if (idx >= 0) {
                foundCuratedMonoInUi = true;
                QVERIFY(uiCombo.itemData(idx, Qt::FontRole).isValid());
                break;
            }
        }
        QVERIFY(foundCuratedMonoInUi);
    }

    void resolveEditorSqlFontUsesSelectedFamilyAndMonospaceFallback() {
        const QStringList mono = availableMonospaceFontFamilies();
        QVERIFY(!mono.isEmpty());
        const QString chosen = mono.first();

        const QFont selected = sqlTextFont(chosen, 15);
        QCOMPARE(selected.pointSize(), 15);
        QCOMPARE(selected.family().compare(chosen, Qt::CaseInsensitive), 0);

        setActiveEditorFont({}, 12);
        const QFont fallback = sqlTextFont({}, 13);
        QCOMPARE(fallback.pointSize(), 13);
        QCOMPARE(fallback.styleHint(), QFont::Monospace);
        QVERIFY(fallback.fixedPitch());
    }

    void preferencesAllowsIndependentUiAndEditorFontConfiguration() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString storePath = quesail::localStorePath(dir.path());
        ApplicationSettings initial;
        saveApplicationSettings(storePath, initial);

        QWidget host;
        const QStringList mono = availableMonospaceFontFamilies();
        QVERIFY(!mono.isEmpty());
        const QString chosenEditorFont = mono.first();

        bool allControlsPresent = false;
        bool syncedCorrectly = false;
        bool uiUntouched = false;
        bool editorUntouched = false;

        ApplicationSettings saved;
        bool accepted = false;
        QTimer::singleShot(0, &host, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog)
                return;
            auto *uiCombo = dialog->findChild<QComboBox *>(QStringLiteral("settingsUiFontFamily"));
            auto *uiSize = dialog->findChild<QSpinBox *>(QStringLiteral("settingsUiFontSize"));
            auto *genEdCombo = dialog->findChild<QComboBox *>(QStringLiteral("settingsGeneralEditorFontFamily"));
            auto *genEdSize = dialog->findChild<QSpinBox *>(QStringLiteral("settingsGeneralEditorFontSize"));
            auto *edCombo = dialog->findChild<QComboBox *>(QStringLiteral("settingsEditorFontFamily"));
            auto *edSize = dialog->findChild<QSpinBox *>(QStringLiteral("settingsEditorFontSize"));
            auto *edImport = dialog->findChild<QPushButton *>(QStringLiteral("settingsImportEditorFont"));
            allControlsPresent = uiCombo && uiSize && genEdCombo && genEdSize && edCombo && edSize && edImport;
            if (!allControlsPresent) {
                dialog->reject();
                return;
            }

            const QString initialUiFam = uiCombo->currentData().toString();
            const int edIdx = genEdCombo->findData(chosenEditorFont);
            if (edIdx >= 0)
                genEdCombo->setCurrentIndex(edIdx);
            genEdSize->setValue(16);
            syncedCorrectly = (edCombo->currentData().toString() == chosenEditorFont) && (edSize->value() == 16);
            uiUntouched = (uiCombo->currentData().toString() == initialUiFam);

            const int xiheiIdx = uiCombo->findData(QStringLiteral("LXGW Neo XiHei"));
            if (xiheiIdx >= 0)
                uiCombo->setCurrentIndex(xiheiIdx);
            uiSize->setValue(14);
            editorUntouched = (edCombo->currentData().toString() == chosenEditorFont) &&
                              (genEdCombo->currentData().toString() == chosenEditorFont) &&
                              (edSize->value() == 16) &&
                              (genEdSize->value() == 16);

            if (auto *box = dialog->findChild<QDialogButtonBox *>())
                box->button(QDialogButtonBox::Save)->click();
        });

        accepted = editApplicationSettings(
            &host, storePath, quesail::sql::compiler::Dialect::PostgreSQL,
            QStringLiteral("SELECT 1;"));
        QVERIFY(accepted);
        QVERIFY(allControlsPresent);
        QVERIFY(syncedCorrectly);
        QVERIFY(uiUntouched);
        QVERIFY(editorUntouched);

        const ApplicationSettings reloaded = loadApplicationSettings(storePath);
        QCOMPARE(reloaded.uiFontFamily, QStringLiteral("LXGW Neo XiHei"));
        QCOMPARE(reloaded.uiFontSize, 14);
        QCOMPARE(reloaded.editorFontFamily, chosenEditorFont);
        QCOMPARE(reloaded.editorFontSize, 16);
    }
};

QTEST_MAIN(FontSettingsTest)
#include "font_settings_test.moc"
