#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>

namespace {

bool isQuesailSourceRoot(const QDir &dir) {
    return dir.exists(QStringLiteral("CMakeLists.txt")) &&
           dir.exists(QStringLiteral("packaging/scoop/quesail.json")) &&
           dir.exists(QStringLiteral("scripts/audit-package-footprint.sh"));
}

QString resolveSourceRoot() {
#ifdef QUESAIL_SOURCE_DIR
    const QDir configured(QString::fromUtf8(QUESAIL_SOURCE_DIR));
    if (isQuesailSourceRoot(configured))
        return configured.absolutePath();
#endif

    const QFileInfo selfInfo(QString::fromUtf8(__FILE__));
    if (selfInfo.exists()) {
        QDir fromFile = selfInfo.absoluteDir();
        if (fromFile.cdUp() && isQuesailSourceRoot(fromFile))
            return fromFile.absolutePath();
    }

    const QStringList startPoints{
        QDir::currentPath(),
        QCoreApplication::applicationDirPath(),
    };
    for (const QString &start : startPoints) {
        QDir probe(start);
        for (int depth = 0; depth < 6; ++depth) {
            if (isQuesailSourceRoot(probe))
                return probe.absolutePath();
            if (!probe.cdUp())
                break;
        }
    }
    return {};
}

QByteArray readRequiredFile(const QString &root, const QString &relativePath, QString *errorMessage) {
    const QString fullPath = QDir(root).filePath(relativePath);
    QFile file(fullPath);
    if (!file.exists()) {
        if (errorMessage)
            *errorMessage = QStringLiteral("Missing file: %1").arg(fullPath);
        return {};
    }
    if (!file.open(QIODevice::ReadOnly)) {
        if (errorMessage)
            *errorMessage = QStringLiteral("Failed to open %1: %2").arg(fullPath, file.errorString());
        return {};
    }
    const QByteArray data = file.readAll();
    if (data.trimmed().isEmpty()) {
        if (errorMessage)
            *errorMessage = QStringLiteral("File is empty: %1").arg(fullPath);
        return {};
    }
    return data;
}

bool containsHardcodedCredential(const QString &content, QString *matchedRule = nullptr) {
    struct Rule {
        const char *name;
        const char *pattern;
    };
    static const Rule kRules[] = {
        {"private_key_block", "-----BEGIN [A-Z ]*PRIVATE KEY-----"},
        {"github_classic_pat", "ghp_[A-Za-z0-9]{20,}"},
        {"github_fine_pat", "github_pat_[A-Za-z0-9_]{20,}"},
        {"gitlab_pat", "glpat-[A-Za-z0-9_-]{20,}"},
        {"aws_access_key", "AKIA[0-9A-Z]{16}"},
        {"slack_token", "xox[baprs]-[A-Za-z0-9-]{10,}"},
        {"openai_style_key", "sk-[A-Za-z0-9]{20,}"},
        {"credential_assignment", "(?i)(password|passwd|api_key|apikey|secret_key|access_token|auth_token|bearer)\\s*[:=]\\s*[\"'][^\"']{4,}[\"']"},
        {"url_embedded_credentials", "(?i)[a-z][a-z0-9+.-]*://[^/\\s:@]+:[^/\\s:@]{3,}@"},
    };
    for (const auto &rule : kRules) {
        const QRegularExpression re(QString::fromLatin1(rule.pattern));
        if (re.match(content).hasMatch()) {
            if (matchedRule)
                *matchedRule = QString::fromLatin1(rule.name);
            return true;
        }
    }
    return false;
}

bool writeSampleFile(const QString &path, const QByteArray &payload) {
    QFileInfo info(path);
    if (!QDir().mkpath(info.absolutePath()))
        return false;
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    return file.write(payload) == payload.size();
}

} // namespace

class PackagingManifestTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        sourceRoot_ = resolveSourceRoot();
        QVERIFY2(!sourceRoot_.isEmpty(), "Could not locate Quesail source root via QUESAIL_SOURCE_DIR or relative fallback");
    }

    void scoopManifestIsValidJsonWithExpectedSchema() {
        QString err;
        const QByteArray raw = readRequiredFile(sourceRoot_, QStringLiteral("packaging/scoop/quesail.json"), &err);
        QVERIFY2(!raw.isEmpty(), qPrintable(err));

        const QString text = QString::fromUtf8(raw);
        QString secretRule;
        QVERIFY2(!containsHardcodedCredential(text, &secretRule), qPrintable(secretRule));

        QJsonParseError parseError{};
        const QJsonDocument doc = QJsonDocument::fromJson(raw, &parseError);
        QVERIFY2(parseError.error == QJsonParseError::NoError, qPrintable(parseError.errorString()));
        QVERIFY(doc.isObject());

        const QJsonObject obj = doc.object();
        QCOMPARE(obj.value(QStringLiteral("version")).toString(), QStringLiteral("0.59.39"));
        QCOMPARE(obj.value(QStringLiteral("license")).toString(), QStringLiteral("Apache-2.0"));
        QVERIFY(!obj.value(QStringLiteral("description")).toString().trimmed().isEmpty());
        QVERIFY(obj.value(QStringLiteral("homepage")).toString().contains(QStringLiteral("Quesail")));

        const QJsonObject arch = obj.value(QStringLiteral("architecture")).toObject();
        const QJsonObject x64 = arch.value(QStringLiteral("64bit")).toObject();
        QVERIFY(x64.value(QStringLiteral("url")).toString().contains(QStringLiteral("0.59.39")));
        QVERIFY(x64.value(QStringLiteral("url")).toString().endsWith(QStringLiteral(".zip")));

        const QJsonArray bins = obj.value(QStringLiteral("bin")).toArray();
        QStringList binList;
        for (const QJsonValue &entry : bins)
            binList.append(entry.toString());
        QVERIFY(binList.contains(QStringLiteral("quesail.exe")));
        QVERIFY(binList.contains(QStringLiteral("quesail-cli.exe")));
    }

    void npmPackageJsonAndBinWrapperAreValid() {
        QString err;
        const QByteArray pkgRaw = readRequiredFile(sourceRoot_, QStringLiteral("packaging/npm/package.json"), &err);
        QVERIFY2(!pkgRaw.isEmpty(), qPrintable(err));

        const QString pkgText = QString::fromUtf8(pkgRaw);
        QString secretRule;
        QVERIFY2(!containsHardcodedCredential(pkgText, &secretRule), qPrintable(secretRule));

        QJsonParseError parseError{};
        const QJsonDocument doc = QJsonDocument::fromJson(pkgRaw, &parseError);
        QVERIFY2(parseError.error == QJsonParseError::NoError, qPrintable(parseError.errorString()));
        QVERIFY(doc.isObject());

        const QJsonObject obj = doc.object();
        QCOMPARE(obj.value(QStringLiteral("name")).toString(), QStringLiteral("@quesail/mcp-cli"));
        QCOMPARE(obj.value(QStringLiteral("version")).toString(), QStringLiteral("0.59.39"));
        QCOMPARE(obj.value(QStringLiteral("license")).toString(), QStringLiteral("Apache-2.0"));

        const QJsonObject bin = obj.value(QStringLiteral("bin")).toObject();
        QCOMPARE(bin.value(QStringLiteral("quesail-mcp")).toString(), QStringLiteral("bin/quesail-mcp.js"));

        const QJsonObject engines = obj.value(QStringLiteral("engines")).toObject();
        QVERIFY(!engines.value(QStringLiteral("node")).toString().trimmed().isEmpty());

        const QByteArray wrapperRaw = readRequiredFile(sourceRoot_, QStringLiteral("packaging/npm/bin/quesail-mcp.js"), &err);
        QVERIFY2(!wrapperRaw.isEmpty(), qPrintable(err));
        const QString wrapperText = QString::fromUtf8(wrapperRaw);
        QVERIFY(wrapperText.startsWith(QStringLiteral("#!/usr/bin/env node\n")));
        QVERIFY(wrapperText.contains(QStringLiteral("quesail-cli")));
        QVERIFY(wrapperText.contains(QStringLiteral("\"mcp\"")));
        QVERIFY2(!containsHardcodedCredential(wrapperText, &secretRule), qPrintable(secretRule));
    }

    void homebrewWingetAndFlatpakManifestsContainExpectedMetadata() {
        struct ManifestSpec {
            const char *path;
            QStringList requiredTokens;
        };
        const QList<ManifestSpec> specs = {
            {"packaging/homebrew/quesail.rb",
             {QStringLiteral("cask \"quesail\""), QStringLiteral("0.59.39"), QStringLiteral("Quesail.app"), QStringLiteral("quesail-cli")}},
            {"packaging/homebrew/quesail-cli.rb",
             {QStringLiteral("class QuesailCli < Formula"), QStringLiteral("0.59.39"), QStringLiteral("quesail-cli"), QStringLiteral("quesail-sql")}},
            {"packaging/winget/quesail.yaml",
             {QStringLiteral("PackageIdentifier: Quesail.Quesail"), QStringLiteral("PackageVersion: 0.59.39"), QStringLiteral("quesail-cli"), QStringLiteral("Apache-2.0")}},
            {"packaging/flatpak/app.quesail.Database.yml",
             {QStringLiteral("app-id: app.quesail.Database"), QStringLiteral("command: quesail"), QStringLiteral("0.59.39"), QStringLiteral("quesail-sql")}},
        };

        for (const auto &spec : specs) {
            QString err;
            const QByteArray raw = readRequiredFile(sourceRoot_, QString::fromLatin1(spec.path), &err);
            QVERIFY2(!raw.isEmpty(), qPrintable(err));

            const QString text = QString::fromUtf8(raw);
            QString secretRule;
            QVERIFY2(!containsHardcodedCredential(text, &secretRule),
                     qPrintable(QStringLiteral("%1 matched %2").arg(QString::fromLatin1(spec.path), secretRule)));

            for (const QString &token : spec.requiredTokens) {
                QVERIFY2(text.contains(token),
                         qPrintable(QStringLiteral("%1 missing token: %2").arg(QString::fromLatin1(spec.path), token)));
            }
        }
    }

    void footprintAuditScriptExistsAndAuditsSyntheticBundle() {
        QString err;
        const QString relPath = QStringLiteral("scripts/audit-package-footprint.sh");
        const QByteArray raw = readRequiredFile(sourceRoot_, relPath, &err);
        QVERIFY2(!raw.isEmpty(), qPrintable(err));

        const QString text = QString::fromUtf8(raw);
        QVERIFY(text.startsWith(QStringLiteral("#!/usr/bin/env bash\n")));
        QString secretRule;
        QVERIFY2(!containsHardcodedCredential(text, &secretRule), qPrintable(secretRule));

        const QString scriptPath = QDir(sourceRoot_).filePath(relPath);
#ifndef Q_OS_WIN
        QVERIFY(QFileInfo(scriptPath).isExecutable());

        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString bundleRoot = tempDir.filePath(QStringLiteral("Quesail.app"));

        QVERIFY(writeSampleFile(bundleRoot + QStringLiteral("/Contents/MacOS/quesail"), QByteArray(4096, 'b')));
        QVERIFY(writeSampleFile(bundleRoot + QStringLiteral("/Contents/MacOS/quesail-cli"), QByteArray(2048, 'c')));
        QVERIFY(writeSampleFile(bundleRoot + QStringLiteral("/Contents/Frameworks/QtCore.framework/Versions/A/QtCore"), QByteArray(8192, 'q')));
        QVERIFY(writeSampleFile(bundleRoot + QStringLiteral("/Contents/Resources/jdbc/quesail-jdbc-bridge.jar"), QByteArray(1024, 'j')));
        QVERIFY(writeSampleFile(bundleRoot + QStringLiteral("/Contents/Frameworks/libvterm.dylib"), QByteArray(512, 'v')));
        QVERIFY(writeSampleFile(bundleRoot + QStringLiteral("/Contents/Resources/licenses/Quesail-LICENSE"), QByteArray(256, 'r')));

        QProcess proc;
        proc.start(QStringLiteral("bash"), {scriptPath, QStringLiteral("--json"), QStringLiteral("--top"), QStringLiteral("5"), bundleRoot});
        QVERIFY(proc.waitForFinished(10000));
        QCOMPARE(proc.exitStatus(), QProcess::NormalExit);
        QCOMPARE(proc.exitCode(), 0);

        const QByteArray stdoutBytes = proc.readAllStandardOutput();
        QJsonParseError parseError{};
        const QJsonDocument jsonDoc = QJsonDocument::fromJson(stdoutBytes, &parseError);
        QVERIFY2(parseError.error == QJsonParseError::NoError, qPrintable(parseError.errorString()));
        QVERIFY(jsonDoc.isObject());

        const QJsonObject report = jsonDoc.object();
        QCOMPARE(report.value(QStringLiteral("totalFiles")).toVariant().toInt(), 6);
        QCOMPARE(report.value(QStringLiteral("totalBytes")).toVariant().toLongLong(), qint64(4096 + 2048 + 8192 + 1024 + 512 + 256));

        const QJsonArray components = report.value(QStringLiteral("components")).toArray();
        QCOMPARE(components.size(), 5);
        for (const QJsonValue &val : components) {
            const QJsonObject comp = val.toObject();
            QVERIFY2(comp.value(QStringLiteral("bytes")).toVariant().toLongLong() > 0,
                     qPrintable(QStringLiteral("Expected non-zero bytes for component %1")
                                    .arg(comp.value(QStringLiteral("id")).toString())));
        }
#endif
    }

    void prepareReleaseDryRunAndPrereleaseManifestWork() {
        QString python = QStandardPaths::findExecutable(QStringLiteral("python3"));
        if (python.isEmpty())
            python = QStandardPaths::findExecutable(QStringLiteral("python"));
        if (python.isEmpty())
            QSKIP("Python interpreter not found");

        QProcess prepareProc;
        prepareProc.setWorkingDirectory(sourceRoot_);
        prepareProc.start(python, {
            QDir(sourceRoot_).filePath(QStringLiteral("scripts/prepare-release.py")),
            QStringLiteral("--type"), QStringLiteral("beta"),
            QStringLiteral("--dry-run"),
        });
        QVERIFY(prepareProc.waitForFinished(15000));
        QCOMPARE(prepareProc.exitStatus(), QProcess::NormalExit);
        QVERIFY2(prepareProc.exitCode() == 0,
                 qPrintable(QString::fromUtf8(prepareProc.readAllStandardError())));
        const QString prepareOut = QString::fromUtf8(prepareProc.readAllStandardOutput());
        QVERIFY(prepareOut.contains(QStringLiteral("-beta.")));
        QVERIFY(prepareOut.contains(QStringLiteral("## 重点更新 / Highlights")));

        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString assetDir = tempDir.filePath(QStringLiteral("assets"));
        QVERIFY(writeSampleFile(assetDir + QStringLiteral("/Quesail-0.61.0-Win11-x64-Portable.zip"), QByteArray("zip")));
        QVERIFY(writeSampleFile(assetDir + QStringLiteral("/Quesail-0.61.0-macOS-Arm-Portable.zip"), QByteArray("mac")));
        QVERIFY(writeSampleFile(assetDir + QStringLiteral("/Quesail-0.61.0-Linux-x86_64-Portable.tar.gz"), QByteArray("lin")));
        const QString notesIn = tempDir.filePath(QStringLiteral("notes.md"));
        const QString notesOut = tempDir.filePath(QStringLiteral("combined.md"));
        QVERIFY(writeSampleFile(notesIn, QByteArray("# Quesail 0.61.0-beta.1\n\n- Beta preview\n")));

        QProcess manifestProc;
        manifestProc.setWorkingDirectory(sourceRoot_);
        manifestProc.start(python, {
            QDir(sourceRoot_).filePath(QStringLiteral("scripts/generate-release-manifest.py")),
            QStringLiteral("--dir"), assetDir,
            QStringLiteral("--version"), QStringLiteral("0.61.0-beta.1"),
            QStringLiteral("--asset-version"), QStringLiteral("0.61.0"),
            QStringLiteral("--channel"), QStringLiteral("beta"),
            QStringLiteral("--repo"), QStringLiteral("duhbbx/Quesail"),
            QStringLiteral("--tag"), QStringLiteral("v0.61.0-beta.1"),
            QStringLiteral("--notes"), notesIn,
            QStringLiteral("--write-release-notes"), notesOut,
        });
        QVERIFY(manifestProc.waitForFinished(15000));
        QCOMPARE(manifestProc.exitStatus(), QProcess::NormalExit);
        QVERIFY2(manifestProc.exitCode() == 0,
                 qPrintable(QString::fromUtf8(manifestProc.readAllStandardError())));

        const QByteArray manifestRaw = readRequiredFile(assetDir, QStringLiteral("quesail-release-manifest.json"), nullptr);
        const QJsonObject manifest = QJsonDocument::fromJson(manifestRaw).object();
        QCOMPARE(manifest.value(QStringLiteral("version")).toString(), QStringLiteral("0.61.0-beta.1"));
        QCOMPARE(manifest.value(QStringLiteral("channel")).toString(), QStringLiteral("beta"));
        QCOMPARE(manifest.value(QStringLiteral("artifacts")).toArray().size(), 3);

        const QString combined = QString::fromUtf8(readRequiredFile(tempDir.path(), QStringLiteral("combined.md"), nullptr));
        QVERIFY(combined.contains(QStringLiteral("Quesail-0.61.0-Win11-x64-Portable.zip")));
        QVERIFY(combined.contains(QStringLiteral("Quesail-0.61.0-macOS-Arm-Portable.zip")));
        QVERIFY(combined.contains(QStringLiteral("Quesail-0.61.0-Linux-x86_64-Portable.tar.gz")));
    }

private:
    QString sourceRoot_;
};

QTEST_GUILESS_MAIN(PackagingManifestTest)

#include "packaging_manifest_test.moc"
