# Standalone AI assistant, RAG advisor, skills, and ChangePlan audit static library
# (extracted from quesail_core, ADR-0014).
# Headless tools that do not run AI/ChangePlan audit workflows (quesail-worker,
# quesail-driver-host, quesail-federate, quesail-local-databases) do not link it.

set(quesail_ai_sources
    include/quesail/ai_agent.hpp
    include/quesail/ai_local_cli.hpp
    src/core/ai_agent.cpp
    src/core/ai_local_cli.cpp
    src/core/ai_rag_advisor.cpp
    src/core/ai_skills.cpp
    src/core/change_plan_audit.cpp
)

add_library(quesail_ai STATIC ${quesail_ai_sources})
quesail_apply_host_qt_tools(quesail_ai)
target_include_directories(quesail_ai PUBLIC include PRIVATE src/core)
target_link_libraries(quesail_ai PUBLIC quesail_core ${QUESAIL_QT}::Network)
