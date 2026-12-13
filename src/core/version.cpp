#include "quesail/version.hpp"

#ifndef QUESAIL_VERSION
#define QUESAIL_VERSION "0.0.0"
#endif

namespace quesail {
const char* versionCString() {
    return QUESAIL_VERSION;
}

QString versionString() {
    return QStringLiteral(QUESAIL_VERSION);
}
}
