#pragma once

#include "quesail/debugger.hpp"
#include <QHash>
#include <QMap>
#include <QRect>
#include <QString>
#include <QVector>
#include <optional>

class SqlEditor;
namespace quesail::ui {
class DiagnosticCard;
}

class EditorDebugOverlay final {
  public:
    explicit EditorDebugOverlay(SqlEditor &editor);

    void setVariables(const QVector<quesail::DebugVariable> &variables,
                      int activeLine = 0, bool isReplay = false);
    void clear();
    void setLineProfile(const QSet<int> &executableLines,
                        const QMap<int, quesail::DebugLineProfile> &lineStats);
    void clearLineProfile();
    void setVariableSlice(const QString &varName, const QSet<int> &writeLines,
                          const QSet<int> &readLines);
    void clearVariableSlice();
    QString slicedVariable() const { return slicedVar_; }
    QSet<int> sliceWriteLines() const { return sliceWriteLines_; }
    QSet<int> sliceReadLines() const { return sliceReadLines_; }
    int coveredLineCount() const;
    int uncoveredLineCount() const;
    QString profileTextForLine(int line) const;
    bool hasVariables() const { return !varMap_.isEmpty(); }
    QString inlineTextForLine(int line) const;
    bool lineHasChangedValue(int line) const;
    std::optional<quesail::DebugVariable> variableAtPosition(int pos) const;
    void paint(const QRect &clipRect, int debugLine,
               const QString &debugError) const;
    bool tryShowTooltip(int pos, const QRect &caretRect,
                        quesail::ui::DiagnosticCard *card) const;

  private:
    struct InlineLine {
        QString text;
        bool changed = false;
    };

    void rebuildInlineLines();
    static QString formatValuePreview(const quesail::DebugVariable &v);
    static QString formatFullValue(const quesail::DebugVariable &v);

    SqlEditor &editor_;
    QHash<QString, quesail::DebugVariable> varMap_;
    QMap<int, InlineLine> inlineLines_;
    QSet<int> executableLines_;
    QMap<int, quesail::DebugLineProfile> lineStats_;
    QString slicedVar_;
    QSet<int> sliceWriteLines_;
    QSet<int> sliceReadLines_;
    int activeLine_ = 0;
    bool isReplay_ = false;
};
