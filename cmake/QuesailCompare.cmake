# Standalone schema/data compare and ER compare/layout/routing/SVG-export
# static library (extracted from quesail_core, ADR-0016).
# Shared ER reverse-engineering/model foundation (er_model, er_diagrams,
# er_reverse, er_reverse_ext_queries) remains in quesail_core.
# Headless tools that do not run compare/ER layout workflows (quesail-cli,
# quesail-federate, quesail-local-databases, quesail-driver-host) do not link it.

set(quesail_compare_sources
    src/core/data_compare.cpp
    src/core/schema_data_compare.cpp
    src/core/schema_compare.cpp
    src/core/schema_compare_partitions.cpp
    src/core/firebird_schema_compare.cpp
    src/core/mariadb_schema_compare.cpp
    src/core/er_compare.cpp
    src/core/er_layout.cpp
    src/core/er_routing.cpp
    src/core/er_svg_export.cpp
    src/core/compare_runtime.cpp
)

add_library(quesail_compare STATIC ${quesail_compare_sources})
quesail_apply_host_qt_tools(quesail_compare)
target_include_directories(quesail_compare PUBLIC include PRIVATE src/core)
target_link_libraries(quesail_compare PUBLIC quesail_core)
