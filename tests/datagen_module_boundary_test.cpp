// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include <QTemporaryDir>
#include <QtTest>

#include "quesail/data_generation.hpp"
#include "quesail/datagen_hooks.hpp"
#include "quesail/datagen_runtime.hpp"
#include "quesail/document_data_generation.hpp"
#include "quesail/generation_configuration.hpp"
#include "quesail/local_store.hpp"

using namespace quesail;

class DatagenModuleBoundaryTest final : public QObject {
    Q_OBJECT

private slots:
    void hooksStartUnsetAndActivateIdempotently() {
        registerTableGenerateDataHook(nullptr);
        registerFastLoadSessionGuardFactory(nullptr);
        QVERIFY(tableGenerateDataHook() == nullptr);
        QVERIFY(fastLoadSessionGuardFactory() == nullptr);

        installDatagenRuntimeHooks();
        const auto firstHook = tableGenerateDataHook();
        const auto firstFactory = fastLoadSessionGuardFactory();
        QVERIFY(firstHook != nullptr);
        QVERIFY(firstFactory != nullptr);

        installDatagenRuntimeHooks();
        QVERIFY(tableGenerateDataHook() == firstHook);
        QVERIFY(fastLoadSessionGuardFactory() == firstFactory);
    }

    void targetKindAndUnifiedSupportWork() {
        QCOMPARE(dataGenerationTargetKind(DatabaseKind::Elasticsearch),
                 DataGenerationTargetKind::Elasticsearch);
        QCOMPARE(dataGenerationTargetKind(DatabaseKind::MongoDb),
                 DataGenerationTargetKind::MongoDb);
        QCOMPARE(dataGenerationTargetKind(DatabaseKind::SQLite),
                 DataGenerationTargetKind::Relational);
        QVERIFY(supportsUnifiedDataGeneration(DatabaseKind::Elasticsearch));
        QVERIFY(supportsUnifiedDataGeneration(DatabaseKind::MongoDb));
        QVERIFY(supportsUnifiedDataGeneration(DatabaseKind::SQLite));
    }

    void documentGenerationAndConfigRoundTrip() {
        const auto specs = defaultDocumentFieldSpecs(DatabaseKind::Elasticsearch);
        QVERIFY(!specs.isEmpty());

        DocumentGenerationSpec genSpec;
        genSpec.targetKind = DataGenerationTargetKind::Elasticsearch;
        genSpec.targetObject = QStringLiteral("orders");
        genSpec.count = 3;
        genSpec.seed = 42;
        genSpec.fields = specs;

        const auto docs = generateDocumentBatch(genSpec, 0, 3);
        QCOMPARE(int(docs.size()), 3);

        const auto serializedSpec = serializeDocumentGenerationSpec(genSpec);
        const auto restoredSpec = parseDocumentGenerationSpec(serializedSpec);
        QCOMPARE(restoredSpec.targetObject, genSpec.targetObject);
        QCOMPARE(restoredSpec.count, genSpec.count);
        QCOMPARE(restoredSpec.seed, genSpec.seed);
        QCOMPARE(int(restoredSpec.fields.size()), int(genSpec.fields.size()));

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        LocalStore store(localStorePath(dir.path()));

        GenerationConfiguration cfg;
        cfg.request.size = QStringLiteral("25");
        cfg.request.seed = 7;
        cfg.rules.insert(
            QStringLiteral("name"),
            QJsonObject{{QStringLiteral("kind"), generationRuleKeys().first()},
                        {QStringLiteral("value"), QString()},
                        {QStringLiteral("distribution"), QString()}});
        QVERIFY(saveGenerationConfiguration(store, QStringLiteral("boundary-preset"), cfg, true));

        const auto allConfigs = generationConfigurations(store);
        QVERIFY(allConfigs.contains(QStringLiteral("boundary-preset")));
        const auto restoredCfg =
            generationConfigurationFromJson(allConfigs.value(QStringLiteral("boundary-preset")).toObject());
        QCOMPARE(restoredCfg.request.size, cfg.request.size);
        QCOMPARE(restoredCfg.request.seed, cfg.request.seed);
        QVERIFY(deleteGenerationConfiguration(store, QStringLiteral("boundary-preset")));
    }
};

QTEST_GUILESS_MAIN(DatagenModuleBoundaryTest)
#include "datagen_module_boundary_test.moc"
