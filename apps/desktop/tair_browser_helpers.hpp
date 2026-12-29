// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"

#include <QString>

class QFormLayout;
class QWidget;

namespace quesail::ui {
class JsonCodeEdit;
class NumberInput;
class TextInput;
}

namespace quesail::ui::tair {

bool promptCreateRedisOrTairKey(QWidget *parent,
                                bool isTairConnection,
                                quesail::RedisOperationRequest *outRequest);

bool configureTairEditForm(const QString &selectedType,
                           QFormLayout *form,
                           quesail::RedisOperationRequest *change,
                           quesail::ui::TextInput *field,
                           quesail::ui::TextInput *score,
                           quesail::ui::JsonCodeEdit *value,
                           quesail::ui::NumberInput *extraTtl,
                           quesail::ui::NumberInput *extraVer);

bool isTairScoreEditable(const QString &selectedType);
bool isTairRemovableType(const QString &selectedType);
bool isMemberInspectableType(const QString &selectedType);
bool isScoreAddableType(const QString &selectedType);
bool validateScoreForType(const QString &selectedType, const QString &scoreText);
quesail::RedisEditKind editKindForMemberType(const QString &selectedType);

} // namespace quesail::ui::tair
