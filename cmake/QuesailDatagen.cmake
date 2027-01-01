# Standalone relational and document data-generation static library
# (extracted from quesail_core, ADR-0015).
# Headless tools that do not generate synthetic data (quesail-cli,
# quesail-worker, quesail-federate, quesail-local-databases,
# quesail-driver-host) do not link it.

set(quesail_datagen_sources
    src/core/data_generation.cpp
    src/core/data_generation_conflict.cpp
    src/core/data_generation_external_loader.cpp
    src/core/data_generation_pushdown.cpp
    src/core/data_generation_scale.cpp
    src/core/data_generation_unique.cpp
    src/core/document_data_generation.cpp
    src/core/generation_configuration.cpp
    src/core/generation_regex.cpp
    src/core/generation_rules.cpp
    src/core/data_generation_helpers.cpp
    src/core/datagen_runtime.cpp
)

add_library(quesail_datagen STATIC ${quesail_datagen_sources})
quesail_apply_host_qt_tools(quesail_datagen)
target_include_directories(quesail_datagen PUBLIC include PRIVATE src/core)
target_link_libraries(quesail_datagen PUBLIC quesail_core)
if(QUESAIL_QT STREQUAL "Qt6")
    target_link_libraries(quesail_datagen PRIVATE Qt6::Core5Compat)
endif()
