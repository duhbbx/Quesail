#pragma once

#include "quesail/query_parameters.hpp"
#include "quesail/sql_param_template.hpp"

#include <QHash>
#include <QVariant>
#include <QVector>
#include <optional>

class QWidget;

namespace quesail::ui {

struct TemplateParamPromptResult {
    QString renderedSql;
    QHash<QString, QVariant> values;
};

std::optional<QVector<QVariant>> promptQueryParameters(QWidget*, const QVector<QueryParameter>&);

std::optional<TemplateParamPromptResult> promptTemplateSqlParameters(
    QWidget *owner,
    DatabaseKind driver,
    const QString &sql,
    const QVector<SqlTemplateParam> &params,
    const SqlTemplateScanOptions &options = {});

} // namespace quesail::ui
