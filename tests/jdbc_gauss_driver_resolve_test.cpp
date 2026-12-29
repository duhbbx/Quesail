// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/driver_packages.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest/QtTest>

class JdbcGaussDriverResolveTest : public QObject {
    Q_OBJECT

private:
    static QString locateBridgeJar() {
        const QString base = QCoreApplication::applicationDirPath();
        for (const QString& candidate : {base + "/../Resources/jdbc", base + "/jdbc", base + "/../jdbc"}) {
            const QString jarPath = candidate + "/quesail-jdbc-bridge.jar";
            if (QFileInfo::exists(jarPath))
                return QFileInfo(jarPath).absoluteFilePath();
        }
        return {};
    }

    static QString locateJdkTool(const QString& name, const QString& javaBin) {
        if (!javaBin.isEmpty()) {
            const QString sibling = QFileInfo(javaBin).absolutePath() + '/' + name
#ifdef Q_OS_WIN
                + ".exe"
#endif
                ;
            if (QFileInfo(sibling).isExecutable())
                return sibling;
        }
        return QStandardPaths::findExecutable(name);
    }

    static bool writeTextFile(const QString& path, const QByteArray& content) {
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile file(path);
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
            return false;
        return file.write(content) == content.size();
    }

    static bool runProcess(const QString& program, const QStringList& args, const QString& workDir,
                           QByteArray* stdOut = nullptr, QByteArray* stdErr = nullptr) {
        QProcess proc;
        proc.setWorkingDirectory(workDir);
        proc.start(program, args);
        if (!proc.waitForStarted(5000))
            return false;
        if (!proc.waitForFinished(30000)) {
            proc.kill();
            proc.waitForFinished(3000);
            return false;
        }
        if (stdOut) *stdOut = proc.readAllStandardOutput();
        if (stdErr) *stdErr = proc.readAllStandardError();
        return proc.exitStatus() == QProcess::NormalExit && proc.exitCode() == 0;
    }

    static QByteArray mockDriverSource(const QString& pkg, const QString& cls, const QString& acceptedPrefix) {
        return QStringLiteral(
            "package %1;\n"
            "import java.sql.*;\n"
            "import java.util.Properties;\n"
            "import java.util.logging.Logger;\n"
            "public class %2 implements java.sql.Driver {\n"
            "  public Connection connect(String url, Properties info) { return null; }\n"
            "  public boolean acceptsURL(String url) { return url != null && url.startsWith(\"%3\"); }\n"
            "  public DriverPropertyInfo[] getPropertyInfo(String url, Properties info) { return new DriverPropertyInfo[0]; }\n"
            "  public int getMajorVersion() { return 1; }\n"
            "  public int getMinorVersion() { return 0; }\n"
            "  public boolean jdbcCompliant() { return false; }\n"
            "  public Logger getParentLogger() throws SQLFeatureNotSupportedException { throw new SQLFeatureNotSupportedException(); }\n"
            "}\n").arg(pkg, cls, acceptedPrefix).toUtf8();
    }

    static bool buildDriverJar(const QString& javac, const QString& jarTool, const QString& root,
                               const QString& jarName, const QString& fqcn, const QString& acceptedPrefix,
                               bool writeServiceFile) {
        const QString work = root + "/build-" + jarName;
        const QString srcDir = work + "/src";
        const QString clsDir = work + "/classes";
        QDir().mkpath(srcDir);
        QDir().mkpath(clsDir);
        const int dot = fqcn.lastIndexOf('.');
        const QString pkg = fqcn.left(dot);
        const QString cls = fqcn.mid(dot + 1);
        const QString relPath = QString(pkg).replace('.', '/') + '/' + cls + ".java";
        if (!writeTextFile(srcDir + '/' + relPath, mockDriverSource(pkg, cls, acceptedPrefix)))
            return false;
        QByteArray err;
        if (!runProcess(javac, QStringList{"--release", "17", "-d", clsDir, srcDir + '/' + relPath}, work, nullptr, &err)) {
            qWarning("javac failed for %s: %s", qPrintable(fqcn), err.constData());
            return false;
        }
        if (writeServiceFile) {
            if (!writeTextFile(clsDir + "/META-INF/services/java.sql.Driver", (fqcn + "\n").toUtf8()))
                return false;
        }
        if (!runProcess(jarTool, QStringList{"--create", "--file", root + '/' + jarName, "-C", clsDir, "."}, work, nullptr, &err)) {
            qWarning("jar failed for %s: %s", qPrintable(jarName), err.constData());
            return false;
        }
        return true;
    }

private slots:
    void resolvesMultiVariantGaussJarsAndAdaptsUrlSchemes() {
        const QString bridgeJar = locateBridgeJar();
        if (bridgeJar.isEmpty())
            QSKIP("JDBC bridge jar unavailable in test build directory");
        QString javaBin = QStandardPaths::findExecutable("java");
        const QString javac = locateJdkTool("javac", javaBin);
        const QString jarTool = locateJdkTool("jar", javaBin);
        if (javaBin.isEmpty())
            javaBin = locateJdkTool("java", javac);
        if (javaBin.isEmpty() || javac.isEmpty() || jarTool.isEmpty())
            QSKIP("JDK java/javac/jar tools unavailable");

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString root = dir.path();

        QVERIFY(buildDriverJar(javac, jarTool, root, "gsjdbc4.jar",
                               "org.postgresql.Driver", "jdbc:postgresql:", false));
        QVERIFY(buildDriverJar(javac, jarTool, root, "opengauss-jdbc-7.0.0-og.jar",
                               "org.opengauss.Driver", "jdbc:opengauss:", false));
        QVERIFY(buildDriverJar(javac, jarTool, root, "gsjdbc200.jar",
                               "com.huawei.gauss200.jdbc.Driver", "jdbc:gaussdb:", false));
        QVERIFY(buildDriverJar(javac, jarTool, root, "custom-renamed.jar",
                               "com.huawei.opengauss.jdbc.Driver", "jdbc:opengauss:", true));
        QVERIFY(buildDriverJar(javac, jarTool, root, "gaussdbjdbc.jar",
                               "com.huawei.gaussdb.jdbc.Driver", "jdbc:gaussdb:", false));
        QVERIFY(buildDriverJar(javac, jarTool, root, "fake-mysql.jar",
                               "com.mysql.cj.jdbc.Driver", "jdbc:mysql:", true));

        const QByteArray verifierSource =
            "package app.quesail.jdbc;\n"
            "import java.net.URL;\n"
            "import java.net.URLClassLoader;\n"
            "import java.nio.file.Path;\n"
            "import java.sql.Driver;\n"
            "public class GaussResolveCheck {\n"
            "  static GaussDriverResolver.Resolved<Driver> run(Path jar, String cls, String url) throws Exception {\n"
            "    try (URLClassLoader loader = new URLClassLoader(new URL[] { jar.toUri().toURL() }, GaussResolveCheck.class.getClassLoader())) {\n"
            "      return GaussDriverResolver.resolve(jar, cls, url,\n"
            "          name -> (Driver) Class.forName(name, true, loader).getDeclaredConstructor().newInstance(),\n"
            "          d -> d);\n"
            "    }\n"
            "  }\n"
            "  static void expect(Path jar, String reqCls, String reqUrl, String expCls, String expUrl) throws Exception {\n"
            "    var res = run(jar, reqCls, reqUrl);\n"
            "    if (!expCls.equals(res.driverClass()) || !expUrl.equals(res.url()))\n"
            "      throw new AssertionError(jar.getFileName() + \": got \" + res.driverClass() + \" \" + res.url() + \", expected \" + expCls + \" \" + expUrl);\n"
            "  }\n"
            "  static void expectMissing(Path jar, String reqCls, String reqUrl) throws Exception {\n"
            "    try {\n"
            "      var res = run(jar, reqCls, reqUrl);\n"
            "      throw new AssertionError(jar.getFileName() + \": expected ClassNotFoundException, got \" + res.driverClass());\n"
            "    } catch (ClassNotFoundException expected) {}\n"
            "  }\n"
            "  public static void main(String[] args) throws Exception {\n"
            "    Path root = Path.of(args[0]);\n"
            "    expect(root.resolve(\"gsjdbc4.jar\"), \"com.huawei.gaussdb.jdbc.Driver\", \"jdbc:gaussdb://127.0.0.1:8000/db\",\n"
            "           \"org.postgresql.Driver\", \"jdbc:postgresql://127.0.0.1:8000/db\");\n"
            "    expect(root.resolve(\"opengauss-jdbc-7.0.0-og.jar\"), \"com.huawei.gaussdb.jdbc.Driver\", \"jdbc:gaussdb://127.0.0.1:8000/db\",\n"
            "           \"org.opengauss.Driver\", \"jdbc:opengauss://127.0.0.1:8000/db\");\n"
            "    expect(root.resolve(\"gsjdbc200.jar\"), \"com.huawei.gaussdb.jdbc.Driver\", \"jdbc:gaussdb://127.0.0.1:8000/db\",\n"
            "           \"com.huawei.gauss200.jdbc.Driver\", \"jdbc:gaussdb://127.0.0.1:8000/db\");\n"
            "    expect(root.resolve(\"custom-renamed.jar\"), \"com.huawei.gaussdb.jdbc.Driver\", \"jdbc:gaussdb://127.0.0.1:8000/db\",\n"
            "           \"com.huawei.opengauss.jdbc.Driver\", \"jdbc:opengauss://127.0.0.1:8000/db\");\n"
            "    expect(root.resolve(\"gaussdbjdbc.jar\"), \"com.huawei.gaussdb.jdbc.Driver\", \"jdbc:postgresql://127.0.0.1:8000/db\",\n"
            "           \"com.huawei.gaussdb.jdbc.Driver\", \"jdbc:gaussdb://127.0.0.1:8000/db\");\n"
            "    expectMissing(root.resolve(\"gsjdbc4.jar\"), \"com.mysql.cj.jdbc.Driver\", \"jdbc:mysql://127.0.0.1:3306/db\");\n"
            "    expectMissing(root.resolve(\"fake-mysql.jar\"), \"com.huawei.gaussdb.jdbc.Driver\", \"jdbc:gaussdb://127.0.0.1:8000/db\");\n"
            "    System.out.println(\"OK\");\n"
            "  }\n"
            "}\n";

        const QString checkDir = root + "/check";
        const QString checkSrc = checkDir + "/app/quesail/jdbc/GaussResolveCheck.java";
        QVERIFY(writeTextFile(checkSrc, verifierSource));
        QByteArray out, err;
        QVERIFY2(runProcess(javac, QStringList{"--release", "17", "-cp", bridgeJar, "-d", checkDir, checkSrc},
                            root, &out, &err), err.constData());
        const QString cp = bridgeJar + QDir::listSeparator() + checkDir;
        QVERIFY2(runProcess(javaBin, QStringList{"-cp", cp, "app.quesail.jdbc.GaussResolveCheck", root},
                            root, &out, &err), err.constData());
        QCOMPARE(QString::fromUtf8(out).trimmed(), QStringLiteral("OK"));
    }
};

QTEST_MAIN(JdbcGaussDriverResolveTest)
#include "jdbc_gauss_driver_resolve_test.moc"
