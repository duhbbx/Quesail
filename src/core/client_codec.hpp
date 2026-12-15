#pragma once
#include "quesail/i18n.hpp"
#include <QTextCodec>
#include <QString>
#include <stdexcept>
namespace quesail {
class ClientCodec {
    QTextCodec* codec_;
    bool utf8_ = false;
public:
    explicit ClientCodec(QString name="UTF8") {
        const auto lower = name.trimmed().toLower();
        QByteArray fallback;
        if (lower.isEmpty() || lower == "utf8mb4" || lower == "utf8mb3" || lower == "utf8" ||
            lower == "utf-8" || lower == "unicode" || lower == "sql_ascii") {
            name = "UTF-8";
            utf8_ = true;
        } else if (lower == "gb18030") {
            name = "GB18030";
        } else if (lower == "gbk" || lower == "cp936" || lower == "ms936") {
            name = "GBK";
            fallback = "GB18030";
        } else if (lower == "gb2312" || lower == "euc_cn" || lower == "euc-cn") {
            name = "GB2312";
            fallback = "GB18030";
        } else if (lower == "latin1" || lower == "iso-8859-1") {
            name = "Windows-1252";
        } else if (lower == "sjis") {
            name = "Shift_JIS";
        } else if (lower == "win1251") {
            name = "Windows-1251";
        } else if (lower == "win1252") {
            name = "Windows-1252";
        }
        codec_ = QTextCodec::codecForName(name.toLatin1());
        if (!codec_ && !fallback.isEmpty())
            codec_ = QTextCodec::codecForName(fallback);
        if (!codec_)
            throw std::runtime_error(quesail::trText(QStringLiteral("不支持的客户端字符集：%1")).arg(name).toStdString());
    }
    bool isUtf8() const { return utf8_; }
    QString decode(const char* data,int size=-1)const{return size<0?codec_->toUnicode(data):codec_->toUnicode(data,size);}
    QString decodeStrict(const char* data, int size) const {
        if (!size) return QStringLiteral("");
        QTextCodec::ConverterState state(QTextCodec::IgnoreHeader);
        auto text = codec_->toUnicode(data, size, &state);
        if (state.invalidChars || state.remainingChars)
            throw std::runtime_error("result contains text with invalid client encoding");
        return text;
    }
    QByteArray encode(const QString& text)const {
        QTextCodec::ConverterState state;auto bytes=codec_->fromUnicode(text.constData(),text.size(),&state);
        if(state.invalidChars)
            throw std::runtime_error("SQL 中的字符无法用所选客户端字符集表示");
        return bytes;
    }
};

inline size_t snapUtf8TruncateLength(const char *data, size_t totalSize, size_t maxBytes) {
    if (!data || totalSize <= maxBytes)
        return totalSize;
    size_t len = maxBytes;
    if (len == 0 || (static_cast<unsigned char>(data[len]) & 0xC0) != 0x80)
        return len;
    size_t seqStart = len;
    int back = 0;
    while (seqStart > 0 && back < 3 && (static_cast<unsigned char>(data[seqStart]) & 0xC0) == 0x80) {
        --seqStart;
        ++back;
    }
    const auto lead = static_cast<unsigned char>(data[seqStart]);
    size_t expected = 0;
    if ((lead & 0xE0) == 0xC0 && lead >= 0xC2)
        expected = 2;
    else if ((lead & 0xF0) == 0xE0)
        expected = 3;
    else if ((lead & 0xF8) == 0xF0 && lead <= 0xF4)
        expected = 4;
    if (expected >= 2 && seqStart + expected <= totalSize && seqStart + expected > len) {
        const QByteArray seq = QByteArray::fromRawData(data + seqStart, int(expected));
        const QString decoded = QString::fromUtf8(seq);
        if (!decoded.isEmpty() && !decoded.contains(QChar(0xFFFD)) && decoded.toUtf8() == seq)
            return seqStart;
    }
    return len;
}
}
