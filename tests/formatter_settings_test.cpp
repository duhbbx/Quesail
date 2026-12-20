#include "application_settings.hpp"
#include <QTemporaryDir>
#include <QtTest>

class FormatterSettingsTest : public QObject {
  Q_OBJECT
private slots:
  void persistsCustomProfilesAndDialectOverrides() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("settings.json"));
    ApplicationSettings s;
    s.activeFormatPreset = QStringLiteral("River");
    s.discoverProjectFormatConfig = false;
    s.customFormatProfiles.push_back(
        {QStringLiteral("TeamSQL"), QStringLiteral("IndentWidth: 4\nKeywordCase: Lower\n")});
    s.dialectFormatOverrides.insert(QStringLiteral("postgresql"),
                                    QStringLiteral("IndentWidth: 6\n"));
    saveApplicationSettings(path, s);

    const auto loaded = loadApplicationSettings(path);
    QCOMPARE(loaded.activeFormatPreset, QStringLiteral("River"));
    QCOMPARE(loaded.discoverProjectFormatConfig, false);
    QCOMPARE(loaded.customFormatProfiles.size(), 1);
    QCOMPARE(loaded.customFormatProfiles.front().name, QStringLiteral("TeamSQL"));
    QCOMPARE(loaded.dialectFormatOverrides.value(QStringLiteral("postgresql")),
             QStringLiteral("IndentWidth: 6\n"));

    const QByteArray bundle = exportSanitizedSettingsBundle(loaded);
    ApplicationSettings imported;
    QVERIFY(importSanitizedSettingsBundle(bundle, imported));
    QCOMPARE(imported.activeFormatPreset, QStringLiteral("River"));
    QCOMPARE(imported.discoverProjectFormatConfig, false);
    QCOMPARE(imported.customFormatProfiles.size(), 1);
    QCOMPARE(imported.dialectFormatOverrides.value(QStringLiteral("postgresql")),
             QStringLiteral("IndentWidth: 6\n"));
  }
};

QTEST_MAIN(FormatterSettingsTest)
#include "formatter_settings_test.moc"
