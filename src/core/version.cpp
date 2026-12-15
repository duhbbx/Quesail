#include "quesail/version.hpp"

#ifndef QUESAIL_VERSION
#define QUESAIL_VERSION "0.0.0"
#endif

#ifndef QUESAIL_CORE_VERSION
#define QUESAIL_CORE_VERSION QUESAIL_VERSION
#endif

namespace quesail {
const char* versionCString() {
    return QUESAIL_VERSION;
}

QString versionString() {
    return QStringLiteral(QUESAIL_VERSION);
}

const char* coreVersionCString() {
    return QUESAIL_CORE_VERSION;
}

QString coreVersionString() {
    return QStringLiteral(QUESAIL_CORE_VERSION);
}
}
