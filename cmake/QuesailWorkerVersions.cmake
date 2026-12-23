# Read independent SemVer worker versions from apps/tools/worker-versions.json.
if(DEFINED _QUESAIL_WORKER_VERSIONS_INCLUDED)
    return()
endif()
set(_QUESAIL_WORKER_VERSIONS_INCLUDED TRUE)

set(QUESAIL_WORKER_VERSIONS_FILE "${CMAKE_SOURCE_DIR}/apps/tools/worker-versions.json")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${QUESAIL_WORKER_VERSIONS_FILE}")
file(READ "${QUESAIL_WORKER_VERSIONS_FILE}" _quesail_worker_versions_json)

function(quesail_worker_version worker_id out_var)
    string(JSON _ver ERROR_VARIABLE _err GET "${_quesail_worker_versions_json}" "workers" "${worker_id}" "version")
    if(_err OR NOT _ver)
        message(FATAL_ERROR "Missing version for worker '${worker_id}' in ${QUESAIL_WORKER_VERSIONS_FILE}: ${_err}")
    endif()
    set(${out_var} "${_ver}" PARENT_SCOPE)
endfunction()
