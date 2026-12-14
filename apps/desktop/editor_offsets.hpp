#pragma once

#include <string_view>

namespace quesail::ui {
// Count UTF-16 positions in a UTF-8 slice of the editor document, with
// both ends on character boundaries. QString::fromUtf8 would strip a
// leading U+FEFF from *each* slice, shifting a subsequent edit to the left.
inline int editorLength(std::string_view utf8) {
    int length = 0;
    for (unsigned char ch : utf8) {
        if ((ch & 0xc0) != 0x80)
            length += ch >= 0xf0 ? 2 : 1;
    }
    return length;
}
} // namespace quesail::ui
