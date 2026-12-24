// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "doris_page_host.hpp"
#include "quesail/doris_ingest_wizard.hpp"

#include <QVector>
#include <QWidget>

class QFrame;

namespace quesail::ui {

class CheckBox;
class MultiLineInput;
class NumberInput;
class PushButton;
class Select;
class TextInput;

class DorisIngestPage final : public QWidget {
public:
    explicit DorisIngestPage(DorisPageHost host, QWidget *parent = nullptr);

    void setBusy(bool busy);
    void refreshThemeStyles();
    void previewRoutineLoadCreateSql();
    void previewS3TvfInsertSql();
    void previewS3OutfileSql();
    void generateMigrationPlan();

private:
    QWidget *buildRoutineLoadCard();
    QWidget *buildS3TvfCard();
    QWidget *buildMigrationPlannerCard();

    DorisRoutineLoadCreateSpec buildRoutineLoadSpec() const;
    DorisS3TvfSpec buildS3TvfSpec() const;
    DorisMigrationPlanInput buildMigrationInput() const;
    void copyRoutineLoadRedactedSql();

    DorisPageHost host_;
    QVector<QFrame *> cards_;

    // Card 1: Kafka Routine Load
    TextInput *rlDbInput_ = nullptr;
    TextInput *rlJobInput_ = nullptr;
    TextInput *rlTableInput_ = nullptr;
    TextInput *rlBrokersInput_ = nullptr;
    TextInput *rlTopicInput_ = nullptr;
    Select *rlFormatSelect_ = nullptr;
    TextInput *rlSepInput_ = nullptr;
    TextInput *rlColumnsInput_ = nullptr;
    TextInput *rlWhereInput_ = nullptr;
    TextInput *rlJsonPathsInput_ = nullptr;
    CheckBox *rlStripArrayCheck_ = nullptr;
    NumberInput *rlConcurrentSpin_ = nullptr;
    NumberInput *rlBatchIntervalSpin_ = nullptr;
    NumberInput *rlBatchRowsSpin_ = nullptr;
    NumberInput *rlMaxErrorSpin_ = nullptr;
    TextInput *rlPartitionsInput_ = nullptr;
    Select *rlOffsetsSelect_ = nullptr;
    Select *rlProtocolSelect_ = nullptr;
    TextInput *rlSaslUserInput_ = nullptr;
    TextInput *rlSaslPassInput_ = nullptr;
    PushButton *rlPreviewBtn_ = nullptr;
    PushButton *rlCopyBtn_ = nullptr;

    // Card 2: S3 TVF Import / Outfile Export
    TextInput *s3UriInput_ = nullptr;
    Select *s3FormatSelect_ = nullptr;
    TextInput *s3SepInput_ = nullptr;
    TextInput *s3EndpointInput_ = nullptr;
    TextInput *s3RegionInput_ = nullptr;
    TextInput *s3AccessKeyInput_ = nullptr;
    TextInput *s3SecretKeyInput_ = nullptr;
    TextInput *s3TargetDbInput_ = nullptr;
    TextInput *s3TargetTableInput_ = nullptr;
    TextInput *s3ColumnsInput_ = nullptr;
    MultiLineInput *s3SelectInput_ = nullptr;
    CheckBox *s3DeleteExistingCheck_ = nullptr;
    NumberInput *s3MaxFileSizeSpin_ = nullptr;
    PushButton *s3PreviewImportBtn_ = nullptr;
    PushButton *s3PreviewExportBtn_ = nullptr;

    // Card 3: Cross-DB -> Doris Migration Planner
    Select *migSourceKindSelect_ = nullptr;
    TextInput *migTargetDbInput_ = nullptr;
    TextInput *migTargetTableInput_ = nullptr;
    Select *migKeyModelSelect_ = nullptr;
    TextInput *migKeyColsInput_ = nullptr;
    TextInput *migBucketColInput_ = nullptr;
    NumberInput *migBucketsSpin_ = nullptr;
    NumberInput *migReplSpin_ = nullptr;
    TextInput *migSampleFileInput_ = nullptr;
    MultiLineInput *migSourceDdlInput_ = nullptr;
    PushButton *migGenerateBtn_ = nullptr;
    MultiLineInput *migOutputDdl_ = nullptr;
    MultiLineInput *migOutputCurl_ = nullptr;
    MultiLineInput *migOutputNotes_ = nullptr;
};

} // namespace quesail::ui
