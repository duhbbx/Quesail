// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

/*
 * Quesail Native Driver Plugin C ABI (v1).
 *
 * Pure C ABI descriptor exported by dynamically loaded native driver plugins
 * via QUESAIL_DRIVER_PLUGIN_ENTRY_SYMBOL. No Qt types cross the descriptor
 * struct boundary so plugin discovery and ABI checks stay lightweight and
 * deterministic across builds.
 */

#include <cstddef>
#include <cstdint>

#define QUESAIL_DRIVER_PLUGIN_ABI_VERSION 1u
#define QUESAIL_DRIVER_PLUGIN_ENTRY_SYMBOL "quesail_driver_plugin_entry_v1"

#ifdef _WIN32
#define QUESAIL_DRIVER_PLUGIN_EXPORT extern "C" __declspec(dllexport)
#else
#define QUESAIL_DRIVER_PLUGIN_EXPORT extern "C" __attribute__((visibility("default")))
#endif

extern "C" {

struct QuesailExpiredPasswordHookArgs {
    const void *connectionProfilePtr;
    const char *oldPasswordUtf8;
    const char *newPasswordUtf8;
};

struct QuesailDriverPluginDescriptor {
    uint32_t abiVersion;
    uint32_t structSize;
    const char *pluginId;
    const char *displayName;
    const char *pluginVersion;
    const char *const *supportedDriverKeys;
    size_t supportedDriverCount;

    /*
     * Allocate a quesail::Database instance owned by the plugin module.
     * connectionProfilePtr points to a const quesail::ConnectionProfile.
     * On failure, writes a UTF-8 diagnostic to errorBuf (if non-null) and
     * returns nullptr.
     */
    void *(*createDatabase)(const void *connectionProfilePtr,
                            char *errorBuf,
                            size_t errorBufSize);

    /*
     * Destroy an instance previously returned by createDatabase so heap
     * ownership stays strictly inside the plugin module.
     */
    void (*destroyDatabase)(void *dbInstance);

    /*
     * Optional extension hook invoked by the host:
     *   - "isAvailable": returns 1 if runtime dependency is usable, else 0.
     *   - "odbcDriverName": argPtr points to const int* (SqlServerOdbcDriver);
     *     writes UTF-8 driver name to outBuf; returns 1 on success.
     *   - "changeExpiredPassword": argPtr points to
     *     const QuesailExpiredPasswordHookArgs*; returns 1 on success.
     */
    int (*invokeHook)(const char *hookName,
                      const void *argPtr,
                      char *outBuf,
                      size_t outBufSize,
                      char *errorBuf,
                      size_t errorBufSize);
};

typedef const QuesailDriverPluginDescriptor *(*QuesailDriverPluginEntryFn)();

} // extern "C"
