// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "data_generation.hpp"

namespace quesail {

class LocalStore;

struct GenerationConfiguration {
    GenerationRequest request;
    QJsonObject rules;
};

QJsonObject generationConfigurations(const LocalStore&);
bool saveGenerationConfiguration(LocalStore&, const QString& name,
                                 const GenerationConfiguration&, bool replace = false);
bool deleteGenerationConfiguration(LocalStore&, const QString& name);
GenerationConfiguration generationConfigurationFromJson(const QJsonObject&);
GenerationConfiguration importGenerationConfiguration(const QString& path);
void exportGenerationConfiguration(const QString& path, const GenerationConfiguration&);

QJsonObject dataGeneratorPresets(const LocalStore&);
bool saveDataGeneratorPreset(LocalStore&, const QString& name,
                             const QJsonObject& presetJson, bool replace = false);
bool deleteDataGeneratorPreset(LocalStore&, const QString& name);

}
