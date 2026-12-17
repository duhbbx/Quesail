#!/usr/bin/env python3
"""Patch MariaDB Connector/C Schannel headers for MinGW 8.1 compatibility."""
from pathlib import Path
import sys


MINGW_COMPAT_BLOCK = """
#ifdef __MINGW32__
#include <winternl.h>
#ifndef STATUS_ENTRYPOINT_NOT_FOUND
#define STATUS_ENTRYPOINT_NOT_FOUND ((LONG)0xC0000139L)
#endif
#ifndef SP_PROT_TLS1_3_CLIENT
#define SP_PROT_TLS1_3_CLIENT 0x00002000
#endif
#ifndef SP_PROT_TLS1_3_SERVER
#define SP_PROT_TLS1_3_SERVER 0x00001000
#endif
#ifndef SCH_CREDENTIALS_VERSION
#define SCH_CREDENTIALS_VERSION 0x00000005
typedef enum _eTlsAlgorithmUsage {
  TlsParametersCngAlgUsageKeyExchange,
  TlsParametersCngAlgUsageEncryption,
  TlsParametersCngAlgUsageDigest,
  TlsParametersCngAlgUsageSignature,
  TlsParametersCngAlgUsageKeyAgreement,
  TlsParametersCngAlgUsageEphemeralKeyExchange
} eTlsAlgorithmUsage;
typedef struct _CRYPTO_SETTINGS {
  eTlsAlgorithmUsage eAlgorithmUsage;
  UNICODE_STRING strCngAlgId;
  DWORD cChainingModes;
  PUNICODE_STRING rgstrChainingModes;
  DWORD dwMinBitLength;
  DWORD dwMaxBitLength;
} CRYPTO_SETTINGS, *PCRYPTO_SETTINGS;
typedef struct _TLS_PARAMETERS {
  DWORD cAlpnIds;
  PUNICODE_STRING rgstrAlpnIds;
  DWORD grbitDisabledProtocols;
  DWORD cDisabledCrypto;
  PCRYPTO_SETTINGS pDisabledCrypto;
  DWORD dwFlags;
} TLS_PARAMETERS, *PTLS_PARAMETERS;
typedef struct _SCH_CREDENTIALS {
  DWORD dwVersion;
  DWORD dwCredFormat;
  DWORD cCreds;
  PCCERT_CONTEXT *paCred;
  HCERTSTORE hRootStore;
  DWORD cMappers;
  struct _HMAPPER **aphMappers;
  DWORD dwSessionLifespan;
  DWORD dwFlags;
  DWORD cTlsParameters;
  PTLS_PARAMETERS pTlsParameters;
} SCH_CREDENTIALS, *PSCH_CREDENTIALS;
#endif
#endif
"""


def patch_libmariadb_cmake(src_root: Path) -> None:
    cmake_file = src_root / "libmariadb" / "CMakeLists.txt"
    if not cmake_file.is_file():
        return
    text = cmake_file.read_text(encoding="utf-8")
    updated = text
    old_libs = "SET(SYSTEM_LIBS ${SYSTEM_LIBS} ${LIBMARIADB_PLUGIN_LIBS} ${ZSTD_LIBRARY} ${ZLIB_LIBRARIES})"
    new_libs = (
        "SET(SYSTEM_LIBS ${SYSTEM_LIBS} ${LIBMARIADB_PLUGIN_LIBS})\n"
        "IF(ZSTD_FOUND AND ZSTD_LIBRARY)\n"
        "  SET(SYSTEM_LIBS ${SYSTEM_LIBS} ${ZSTD_LIBRARY})\n"
        "ENDIF()\n"
        "IF(WITH_EXTERNAL_ZLIB AND ZLIB_FOUND AND ZLIB_LIBRARIES)\n"
        "  SET(SYSTEM_LIBS ${SYSTEM_LIBS} ${ZLIB_LIBRARIES})\n"
        "ENDIF()"
    )
    if old_libs in updated:
        updated = updated.replace(old_libs, new_libs, 1)
    updated = updated.replace("${CMAKE_SOURCE_DIR}/external/zlib", "${CC_SOURCE_DIR}/external/zlib")
    if updated != text:
        cmake_file.write_text(updated, encoding="utf-8")


def main() -> int:
    if len(sys.argv) != 2:
        raise SystemExit("Usage: patch-mariadb-mingw.py <mariadb-connector-c-source-dir>")
    src_root = Path(sys.argv[1])
    patch_libmariadb_cmake(src_root)
    header = src_root / "libmariadb" / "secure" / "ma_schannel.h"
    if not header.is_file():
        return 0
    text = header.read_text(encoding="utf-8")
    if "QUESAIL_MINGW_SCHANNEL_COMPAT" in text or "SCH_CREDENTIALS_VERSION" in text:
        return 0
    anchor = "#include <sspi.h>"
    if anchor not in text:
        raise SystemExit(f"Expected '{anchor}' in {header}")
    patched = text.replace(
        anchor,
        f"{anchor}\n/* QUESAIL_MINGW_SCHANNEL_COMPAT */{MINGW_COMPAT_BLOCK}",
        1,
    )
    header.write_text(patched, encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
