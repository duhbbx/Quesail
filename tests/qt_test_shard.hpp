// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QApplication>
#include <QByteArray>
#include <QMetaMethod>
#include <QMetaObject>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QtTest>
#include <cstdio>

namespace quesail::test {

template <typename TestObject>
int runShardedQTest(int argc, char **argv) {
    QApplication app(argc, argv);
    app.setAttribute(Qt::AA_Use96Dpi, true);
    QTEST_DISABLE_KEYPAD_NAVIGATION

    QStringList forwarded;
    if (argc > 0 && argv && argv[0])
        forwarded.append(QString::fromLocal8Bit(argv[0]));

    bool sharded = false;
    int shardIndex = 0;
    int shardTotal = 0;

    for (int i = 1; i < argc; ++i) {
        const QString arg = QString::fromLocal8Bit(argv[i]);
        if (arg == QLatin1String("--shard") && i + 1 < argc) {
            const QString spec = QString::fromLocal8Bit(argv[++i]);
            const int slash = int(spec.indexOf(QLatin1Char('/')));
            bool okIdx = false;
            bool okTotal = false;
            shardIndex = (slash > 0) ? spec.left(slash).toInt(&okIdx) : 0;
            shardTotal = (slash > 0) ? spec.mid(slash + 1).toInt(&okTotal) : 0;
            if (!okIdx || !okTotal || shardIndex < 1 || shardTotal < 1 || shardIndex > shardTotal) {
                std::fprintf(stderr, "Invalid --shard value '%s' (expected <1..N>/<N>)\n",
                             qPrintable(spec));
                return 2;
            }
            sharded = true;
            continue;
        }
        forwarded.append(arg);
    }

    TestObject tc;
    QTEST_SET_MAIN_SOURCE_PATH

    if (!sharded)
        return QTest::qExec(&tc, forwarded);

    const QMetaObject *mo = tc.metaObject();
    QVector<QByteArray> slotNames;
    for (int i = mo->methodOffset(); i < mo->methodCount(); ++i) {
        const QMetaMethod method = mo->method(i);
        if (method.methodType() != QMetaMethod::Slot ||
            method.access() != QMetaMethod::Private ||
            method.parameterCount() != 0) {
            continue;
        }
        const QByteArray name = method.name();
        if (name == "initTestCase" || name == "initTestCase_data" ||
            name == "cleanupTestCase" || name == "init" || name == "cleanup" ||
            name.endsWith("_data")) {
            continue;
        }
        slotNames.append(name);
    }

    QStringList selected;
    for (int i = 0; i < int(slotNames.size()); ++i) {
        if ((i % shardTotal) == (shardIndex - 1))
            selected.append(QString::fromLatin1(slotNames.at(i)));
    }
    if (selected.isEmpty())
        return 0;

    forwarded.append(selected);
    return QTest::qExec(&tc, forwarded);
}

} // namespace quesail::test

#define QUESAIL_SHARDED_QTEST_MAIN(TestObject) \
    int main(int argc, char *argv[]) { \
        return quesail::test::runShardedQTest<TestObject>(argc, argv); \
    }
