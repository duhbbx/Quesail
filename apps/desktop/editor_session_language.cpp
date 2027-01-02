// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "editor.hpp"
#include "editor_diagnostics.hpp"

void SqlEditor::setSessionLanguageState(const quesail::SessionLanguageState &state) {
    if (sessionLanguageState_ == state)
        return;
    sessionLanguageState_ = state;
    if (diagnosticController_)
        diagnosticController_->setSessionLanguageState(state);
    refreshDiagnostics();
}

void SqlEditor::clearSessionLanguageState() {
    if (!sessionLanguageState_.hasAny())
        return;
    sessionLanguageState_ = quesail::SessionLanguageState{};
    if (diagnosticController_)
        diagnosticController_->setSessionLanguageState(sessionLanguageState_);
    refreshDiagnostics();
}
