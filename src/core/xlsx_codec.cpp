#include "quesail/xlsx_codec.hpp"
#include "quesail/i18n.hpp"

#include <QBuffer>
#include <QDataStream>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QHash>
#include <QSaveFile>
#include <QSet>
#include <QXmlStreamReader>
#include <QXmlStreamWriter>

#ifdef QUESAIL_XLSX_ZLIB
#include <zlib.h>
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace quesail {
namespace {

constexpr quint32 kMaxZipPart = 0xffffff00u;
constexpr qint64 kMaxMetadataEntryBytes = 64 * 1024 * 1024;
constexpr qint64 kMaxSharedStringsCount = 2000000;
constexpr int kMaxXlsxCols = 16384;

[[noreturn]] void fail(const QString &message) {
    throw std::runtime_error(message.toStdString());
}

void writeAll(QIODevice &device, const QByteArray &bytes) {
    if (bytes.isEmpty())
        return;
    if (device.write(bytes) != bytes.size())
        fail(device.errorString().isEmpty() ? QStringLiteral("写入 XLSX 数据失败") : device.errorString());
}

quint32 updateCrc32(quint32 state, const char *data, qsizetype len) {
    static const auto table = [] {
        std::array<quint32, 256> values{};
        for (quint32 i = 0; i < values.size(); ++i) {
            quint32 crc = i;
            for (int j = 0; j < 8; ++j)
                crc = (crc >> 1) ^ ((crc & 1u) ? 0xedb88320u : 0u);
            values[i] = crc;
        }
        return values;
    }();
    for (qsizetype i = 0; i < len; ++i) {
        const auto byte = static_cast<unsigned char>(data[i]);
        state = table[(state ^ byte) & 255u] ^ (state >> 8);
    }
    return state;
}

quint32 computeCrc32(const QByteArray &bytes) {
    return updateCrc32(0xffffffffu, bytes.constData(), bytes.size()) ^ 0xffffffffu;
}

#ifdef QUESAIL_XLSX_ZLIB
QByteArray rawDeflate(const QByteArray &input) {
    if (quint64(input.size()) > quint64(std::numeric_limits<uInt>::max()))
        fail(QStringLiteral("XLSX 条目过大，超出压缩上限"));
    z_stream zs{};
    if (deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK)
        fail(QStringLiteral("无法初始化 DEFLATE 压缩"));

    QByteArray output;
    output.reserve(qMax<qsizetype>(64, input.size() / 2));
    zs.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(input.constData()));
    zs.avail_in = static_cast<uInt>(input.size());

    std::array<char, 32768> chunk{};
    int status = Z_OK;
    do {
        zs.next_out = reinterpret_cast<Bytef *>(chunk.data());
        zs.avail_out = static_cast<uInt>(chunk.size());
        status = deflate(&zs, Z_FINISH);
        if (status == Z_STREAM_ERROR) {
            deflateEnd(&zs);
            fail(QStringLiteral("DEFLATE 压缩失败"));
        }
        const auto produced = static_cast<qsizetype>(chunk.size() - zs.avail_out);
        if (produced > 0)
            output.append(chunk.data(), produced);
    } while (zs.avail_out == 0);

    deflateEnd(&zs);
    if (status != Z_STREAM_END)
        fail(QStringLiteral("DEFLATE 压缩未能完成"));
    return output;
}
#endif

class ZipWriter {
public:
    explicit ZipWriter(QIODevice &device) : device_(device), stream_(&device_) {
        stream_.setByteOrder(QDataStream::LittleEndian);
    }

    void addEntry(const QByteArray &name, const QByteArray &data) {
        if (quint64(data.size()) >= kMaxZipPart)
            fail(QStringLiteral("XLSX 条目超出 ZIP32 大小上限"));
        const quint32 crc = computeCrc32(data);
        quint16 method = 0;
        QByteArray payload = data;
#ifdef QUESAIL_XLSX_ZLIB
        if (!data.isEmpty()) {
            payload = rawDeflate(data);
            method = 8;
        }
#endif
        const auto pos = currentOffset();
        if (entries_.size() >= 65000 || quint64(pos) + quint64(payload.size()) + quint64(name.size()) + 64 >= kMaxZipPart)
            fail(QStringLiteral("XLSX 文件超出 ZIP32 大小或条目数量上限"));

        Entry entry{name, method, crc, static_cast<quint32>(payload.size()), static_cast<quint32>(data.size()), pos};
        entries_.push_back(entry);

        stream_ << quint32(0x04034b50u)
                << quint16(20)
                << quint16(0)
                << entry.method
                << quint16(0)
                << quint16(33)
                << entry.crc
                << entry.compressedSize
                << entry.uncompressedSize
                << static_cast<quint16>(name.size())
                << quint16(0);
        if (stream_.status() != QDataStream::Ok)
            fail(QStringLiteral("写入 ZIP 本地文件头失败"));
        writeAll(device_, name);
        writeAll(device_, payload);
    }

    void finish() {
        const quint32 cdStart = currentOffset();
        for (const auto &entry : entries_) {
            stream_ << quint32(0x02014b50u)
                    << quint16(20)
                    << quint16(20)
                    << quint16(0)
                    << entry.method
                    << quint16(0)
                    << quint16(33)
                    << entry.crc
                    << entry.compressedSize
                    << entry.uncompressedSize
                    << static_cast<quint16>(entry.name.size())
                    << quint16(0)
                    << quint16(0)
                    << quint16(0)
                    << quint16(0)
                    << quint32(0)
                    << entry.offset;
            if (stream_.status() != QDataStream::Ok)
                fail(QStringLiteral("写入 ZIP 中央目录失败"));
            writeAll(device_, entry.name);
        }
        const quint32 cdEnd = currentOffset();
        const quint32 cdSize = cdEnd - cdStart;
        const auto count = static_cast<quint16>(entries_.size());
        stream_ << quint32(0x06054b50u)
                << quint16(0)
                << quint16(0)
                << count
                << count
                << cdSize
                << cdStart
                << quint16(0);
        if (stream_.status() != QDataStream::Ok)
            fail(QStringLiteral("写入 ZIP 中央目录结束记录失败"));
    }

private:
    struct Entry {
        QByteArray name;
        quint16 method = 0;
        quint32 crc = 0;
        quint32 compressedSize = 0;
        quint32 uncompressedSize = 0;
        quint32 offset = 0;
    };

    quint32 currentOffset() const {
        const qint64 pos = device_.pos();
        if (pos < 0 || quint64(pos) >= kMaxZipPart)
            fail(QStringLiteral("XLSX 文件超出 4 GB ZIP32 上限"));
        return static_cast<quint32>(pos);
    }

    QIODevice &device_;
    QDataStream stream_;
    QVector<Entry> entries_;
};

struct ZipReadEntry {
    QString name;
    quint16 method = 0;
    quint32 crc = 0;
    quint32 compressedSize = 0;
    quint32 uncompressedSize = 0;
    quint32 localHeaderOffset = 0;
};

quint16 readU16Le(const char *p) {
    return static_cast<quint16>(static_cast<unsigned char>(p[0])) |
           (static_cast<quint16>(static_cast<unsigned char>(p[1])) << 8);
}

quint32 readU32Le(const char *p) {
    return static_cast<quint32>(static_cast<unsigned char>(p[0])) |
           (static_cast<quint32>(static_cast<unsigned char>(p[1])) << 8) |
           (static_cast<quint32>(static_cast<unsigned char>(p[2])) << 16) |
           (static_cast<quint32>(static_cast<unsigned char>(p[3])) << 24);
}

class ZipArchive {
public:
    explicit ZipArchive(const QString &path) : file_(path) {
        if (!file_.open(QIODevice::ReadOnly))
            fail(quesail::trText(QStringLiteral("无法打开 XLSX 文件：%1")).arg(file_.errorString()));
        parseCentralDirectory();
    }

    bool contains(const QString &name) const { return entries_.contains(name); }

    QByteArray readBytes(const QString &name, qint64 maxBytes = kMaxMetadataEntryBytes) {
        const auto it = entries_.constFind(name);
        if (it == entries_.cend())
            fail(quesail::trText(QStringLiteral("XLSX 缺少必要条目：%1")).arg(name));
        const ZipReadEntry &entry = it.value();
        if (qint64(entry.uncompressedSize) > maxBytes)
            fail(quesail::trText(QStringLiteral("XLSX 条目 %1 超过大小限制")).arg(name));

        const qint64 dataOffset = seekEntryData(entry);
        if (!file_.seek(dataOffset))
            fail(quesail::trText(QStringLiteral("无法定位 XLSX 条目：%1")).arg(name));

        QByteArray out;
        if (entry.method == 0) {
            if (qint64(entry.compressedSize) > maxBytes)
                fail(quesail::trText(QStringLiteral("XLSX 条目 %1 超过大小限制")).arg(name));
            out = file_.read(entry.compressedSize);
            if (out.size() != qsizetype(entry.compressedSize))
                fail(quesail::trText(QStringLiteral("读取 XLSX 条目 %1 失败")).arg(name));
        } else if (entry.method == 8) {
#ifdef QUESAIL_XLSX_ZLIB
            out = inflateEntry(entry, maxBytes);
#else
            fail(QStringLiteral("当前构建未启用 ZLIB，无法读取压缩的 XLSX 条目"));
#endif
        } else {
            fail(quesail::trText(QStringLiteral("不支持的 ZIP 压缩方式：%1")).arg(entry.method));
        }
        return out;
    }

    qint64 seekEntryData(const ZipReadEntry &entry) {
        if (!file_.seek(entry.localHeaderOffset))
            fail(QStringLiteral("无法定位 XLSX 本地文件头"));
        const QByteArray header = file_.read(30);
        if (header.size() != 30 || readU32Le(header.constData()) != 0x04034b50u)
            fail(QStringLiteral("XLSX 本地文件头无效"));
        const quint16 nameLen = readU16Le(header.constData() + 26);
        const quint16 extraLen = readU16Le(header.constData() + 28);
        return qint64(entry.localHeaderOffset) + 30 + qint64(nameLen) + qint64(extraLen);
    }

    const ZipReadEntry *findEntry(const QString &name) const {
        const auto it = entries_.constFind(name);
        return it == entries_.cend() ? nullptr : &it.value();
    }

    QFile &file() { return file_; }

private:
#ifdef QUESAIL_XLSX_ZLIB
    QByteArray inflateEntry(const ZipReadEntry &entry, qint64 maxBytes) {
        z_stream zs{};
        if (inflateInit2(&zs, -MAX_WBITS) != Z_OK)
            fail(QStringLiteral("无法初始化 DEFLATE 解压"));

        QByteArray output;
        if (entry.uncompressedSize > 0 && entry.uncompressedSize <= quint32(maxBytes))
            output.reserve(static_cast<qsizetype>(entry.uncompressedSize));

        qint64 remaining = entry.compressedSize;
        std::array<char, 32768> inBuf{};
        std::array<char, 32768> outBuf{};
        int status = Z_OK;

        while (status != Z_STREAM_END) {
            if (zs.avail_in == 0 && remaining > 0) {
                const qint64 toRead = qMin<qint64>(inBuf.size(), remaining);
                const qint64 got = file_.read(inBuf.data(), toRead);
                if (got <= 0) {
                    inflateEnd(&zs);
                    fail(QStringLiteral("读取压缩 XLSX 条目数据时发生意外结束"));
                }
                remaining -= got;
                zs.next_in = reinterpret_cast<Bytef *>(inBuf.data());
                zs.avail_in = static_cast<uInt>(got);
            }
            zs.next_out = reinterpret_cast<Bytef *>(outBuf.data());
            zs.avail_out = static_cast<uInt>(outBuf.size());
            status = inflate(&zs, Z_NO_FLUSH);
            if (status != Z_OK && status != Z_STREAM_END) {
                inflateEnd(&zs);
                fail(QStringLiteral("DEFLATE 解压 XLSX 数据失败"));
            }
            const auto produced = static_cast<qsizetype>(outBuf.size() - zs.avail_out);
            if (produced > 0) {
                if (qint64(output.size()) + produced > maxBytes) {
                    inflateEnd(&zs);
                    fail(QStringLiteral("XLSX 解压条目超过大小限制"));
                }
                output.append(outBuf.data(), produced);
            }
            if (zs.avail_in == 0 && remaining == 0 && status != Z_STREAM_END && produced == 0) {
                inflateEnd(&zs);
                fail(QStringLiteral("XLSX 压缩流不完整"));
            }
        }
        inflateEnd(&zs);
        return output;
    }
#endif

    void parseCentralDirectory() {
        const qint64 fileSize = file_.size();
        if (fileSize < 22)
            fail(QStringLiteral("不是有效的 XLSX/ZIP 文件"));

        const qint64 tailSize = qMin<qint64>(fileSize, 65536 + 22);
        const qint64 tailStart = fileSize - tailSize;
        if (!file_.seek(tailStart))
            fail(QStringLiteral("无法读取 XLSX 文件尾"));
        const QByteArray tail = file_.read(tailSize);
        if (tail.size() != tailSize)
            fail(QStringLiteral("读取 XLSX 文件尾失败"));

        qsizetype eocdPos = -1;
        for (qsizetype i = tail.size() - 22; i >= 0; --i) {
            if (readU32Le(tail.constData() + i) == 0x06054b50u) {
                const quint16 commentLen = readU16Le(tail.constData() + i + 20);
                if (i + 22 + qsizetype(commentLen) == tail.size()) {
                    eocdPos = i;
                    break;
                }
            }
        }
        if (eocdPos < 0)
            fail(QStringLiteral("未找到有效的 ZIP 中央目录结束标记"));

        const char *eocd = tail.constData() + eocdPos;
        const quint16 totalEntries = readU16Le(eocd + 10);
        const quint32 cdSize = readU32Le(eocd + 12);
        const quint32 cdOffset = readU32Le(eocd + 16);

        if (qint64(cdOffset) + qint64(cdSize) > fileSize || cdSize > 64 * 1024 * 1024)
            fail(QStringLiteral("XLSX ZIP 中央目录范围无效"));
        if (!file_.seek(cdOffset))
            fail(QStringLiteral("无法定位 XLSX ZIP 中央目录"));
        const QByteArray cd = file_.read(cdSize);
        if (cd.size() != qsizetype(cdSize))
            fail(QStringLiteral("读取 XLSX ZIP 中央目录失败"));

        qsizetype pos = 0;
        for (quint16 idx = 0; idx < totalEntries && pos + 46 <= cd.size(); ++idx) {
            const char *hdr = cd.constData() + pos;
            if (readU32Le(hdr) != 0x02014b50u)
                fail(QStringLiteral("XLSX ZIP 中央目录条目签名无效"));
            const quint16 method = readU16Le(hdr + 10);
            const quint32 crc = readU32Le(hdr + 16);
            const quint32 compSize = readU32Le(hdr + 20);
            const quint32 uncompSize = readU32Le(hdr + 24);
            const quint16 nameLen = readU16Le(hdr + 28);
            const quint16 extraLen = readU16Le(hdr + 30);
            const quint16 commentLen = readU16Le(hdr + 32);
            const quint32 localOffset = readU32Le(hdr + 42);
            const qsizetype nextPos = pos + 46 + qsizetype(nameLen) + qsizetype(extraLen) + qsizetype(commentLen);
            if (nextPos > cd.size())
                fail(QStringLiteral("XLSX ZIP 中央目录条目截断"));

            const QString name = QString::fromUtf8(hdr + 46, nameLen);
            entries_.insert(name, ZipReadEntry{name, method, crc, compSize, uncompSize, localOffset});
            pos = nextPos;
        }
    }

    QFile file_;
    QHash<QString, ZipReadEntry> entries_;
};

class ZipEntryIODevice final : public QIODevice {
public:
    ZipEntryIODevice(ZipArchive &archive, const ZipReadEntry &entry)
        : file_(archive.file()), method_(entry.method), remaining_(entry.compressedSize) {
        const qint64 dataOffset = archive.seekEntryData(entry);
        if (!file_.seek(dataOffset))
            fail(QStringLiteral("无法定位 XLSX 工作表数据"));
        if (method_ != 0 && method_ != 8)
            fail(quesail::trText(QStringLiteral("不支持的 ZIP 压缩方式：%1")).arg(method_));
#ifdef QUESAIL_XLSX_ZLIB
        if (method_ == 8) {
            if (inflateInit2(&zs_, -MAX_WBITS) != Z_OK)
                fail(QStringLiteral("无法初始化 DEFLATE 流式解压"));
            zlibReady_ = true;
        }
#else
        if (method_ == 8)
            fail(QStringLiteral("当前构建未启用 ZLIB，无法读取压缩的 XLSX 工作表"));
#endif
        open(QIODevice::ReadOnly);
    }

    ~ZipEntryIODevice() override {
#ifdef QUESAIL_XLSX_ZLIB
        if (zlibReady_)
            inflateEnd(&zs_);
#endif
    }

    bool isSequential() const override { return true; }

protected:
    qint64 readData(char *data, qint64 maxlen) override {
        if (maxlen <= 0 || eof_)
            return 0;
        if (method_ == 0) {
            const qint64 toRead = qMin<qint64>(maxlen, remaining_);
            if (toRead <= 0) {
                eof_ = true;
                return 0;
            }
            const qint64 got = file_.read(data, toRead);
            if (got <= 0) {
                eof_ = true;
                return got;
            }
            remaining_ -= got;
            if (remaining_ == 0)
                eof_ = true;
            return got;
        }
#ifdef QUESAIL_XLSX_ZLIB
        zs_.next_out = reinterpret_cast<Bytef *>(data);
        zs_.avail_out = static_cast<uInt>(qMin<qint64>(maxlen, std::numeric_limits<uInt>::max()));
        while (zs_.avail_out > 0 && !eof_) {
            if (zs_.avail_in == 0) {
                if (remaining_ == 0) {
                    eof_ = true;
                    break;
                }
                const qint64 toRead = qMin<qint64>(inBuf_.size(), remaining_);
                const qint64 got = file_.read(inBuf_.data(), toRead);
                if (got <= 0)
                    return -1;
                remaining_ -= got;
                zs_.next_in = reinterpret_cast<Bytef *>(inBuf_.data());
                zs_.avail_in = static_cast<uInt>(got);
            }
            const int status = inflate(&zs_, Z_NO_FLUSH);
            if (status == Z_STREAM_END) {
                eof_ = true;
                break;
            }
            if (status != Z_OK)
                return -1;
        }
        return static_cast<qint64>(qMin<qint64>(maxlen, std::numeric_limits<uInt>::max()) - zs_.avail_out);
#else
        return -1;
#endif
    }

    qint64 writeData(const char *, qint64) override { return -1; }

private:
    QFile &file_;
    quint16 method_ = 0;
    qint64 remaining_ = 0;
    bool eof_ = false;
#ifdef QUESAIL_XLSX_ZLIB
    z_stream zs_{};
    bool zlibReady_ = false;
    std::array<char, 32768> inBuf_{};
#endif
};

QString sanitizeXmlText(QString text) {
    for (int i = 0; i < text.size(); ++i) {
        const ushort code = text.at(i).unicode();
        if (code < 0x20 && code != 0x09 && code != 0x0A && code != 0x0D) {
            text[i] = QChar(0xFFFD);
        } else if (code == 0xFFFE || code == 0xFFFF) {
            text[i] = QChar(0xFFFD);
        } else if (QChar::isHighSurrogate(code)) {
            if (i + 1 >= text.size() || !QChar::isLowSurrogate(text.at(i + 1).unicode()))
                text[i] = QChar(0xFFFD);
            else
                ++i;
        } else if (QChar::isLowSurrogate(code)) {
            text[i] = QChar(0xFFFD);
        }
    }
    return text;
}

QString columnLetters(int colIndex) {
    QString letters;
    int n = colIndex + 1;
    while (n > 0) {
        --n;
        letters.prepend(QLatin1Char('A' + (n % 26)));
        n /= 26;
    }
    return letters;
}

int parseColumnIndex(const QString &ref) {
    int col = 0;
    bool hasLetters = false;
    for (const QChar ch : ref) {
        const ushort u = ch.unicode();
        if (u >= 'A' && u <= 'Z') {
            hasLetters = true;
            col = col * 26 + (u - 'A' + 1);
            if (col > kMaxXlsxCols + 1)
                return -1;
        } else if (u >= 'a' && u <= 'z') {
            hasLetters = true;
            col = col * 26 + (u - 'a' + 1);
            if (col > kMaxXlsxCols + 1)
                return -1;
        } else {
            break;
        }
    }
    return hasLetters ? (col - 1) : -1;
}

int parseRowNumber(const QString &ref) {
    int i = 0;
    while (i < ref.size() && ref.at(i).isLetter())
        ++i;
    if (i >= ref.size())
        return -1;
    bool ok = false;
    const int row = ref.mid(i).toInt(&ok);
    return ok && row >= 1 ? row : -1;
}

QStringList sanitizeSheetNames(const QVector<XlsxSheetData> &sheets) {
    QStringList names;
    names.reserve(sheets.size());
    QSet<QString> usedLower;
    for (int i = 0; i < sheets.size(); ++i) {
        QString base = sheets.at(i).name.trimmed();
        for (QChar &ch : base) {
            const ushort u = ch.unicode();
            if (u == '\\' || u == '/' || u == '?' || u == '*' || u == '[' || u == ']' || u == ':' || u < 0x20)
                ch = QLatin1Char('_');
        }
        while (base.startsWith(QLatin1Char('\'')))
            base.remove(0, 1);
        while (base.endsWith(QLatin1Char('\'')))
            base.chop(1);
        if (base.isEmpty())
            base = QStringLiteral("Sheet%1").arg(i + 1);
        base.truncate(31);
        while (base.endsWith(QLatin1Char('\'')))
            base.chop(1);
        if (base.isEmpty())
            base = QStringLiteral("Sheet%1").arg(i + 1);

        QString candidate = base;
        int suffix = 2;
        while (usedLower.contains(candidate.toLower())) {
            const QString tag = QStringLiteral("_%1").arg(suffix++);
            candidate = base.left(31 - tag.size()) + tag;
        }
        usedLower.insert(candidate.toLower());
        names << candidate;
    }
    return names;
}

QByteArray buildContentTypesXml(int sheetCount) {
    QByteArray xml;
    QXmlStreamWriter w(&xml);
    w.setAutoFormatting(false);
    w.writeStartDocument(QStringLiteral("1.0"), true);
    w.writeStartElement(QStringLiteral("Types"));
    w.writeDefaultNamespace(QStringLiteral("http://schemas.openxmlformats.org/package/2006/content-types"));

    w.writeEmptyElement(QStringLiteral("Default"));
    w.writeAttribute(QStringLiteral("Extension"), QStringLiteral("rels"));
    w.writeAttribute(QStringLiteral("ContentType"),
                     QStringLiteral("application/vnd.openxmlformats-package.relationships+xml"));

    w.writeEmptyElement(QStringLiteral("Default"));
    w.writeAttribute(QStringLiteral("Extension"), QStringLiteral("xml"));
    w.writeAttribute(QStringLiteral("ContentType"), QStringLiteral("application/xml"));

    w.writeEmptyElement(QStringLiteral("Override"));
    w.writeAttribute(QStringLiteral("PartName"), QStringLiteral("/xl/workbook.xml"));
    w.writeAttribute(QStringLiteral("ContentType"),
                     QStringLiteral("application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml"));

    w.writeEmptyElement(QStringLiteral("Override"));
    w.writeAttribute(QStringLiteral("PartName"), QStringLiteral("/xl/styles.xml"));
    w.writeAttribute(QStringLiteral("ContentType"),
                     QStringLiteral("application/vnd.openxmlformats-officedocument.spreadsheetml.styles+xml"));

    w.writeEmptyElement(QStringLiteral("Override"));
    w.writeAttribute(QStringLiteral("PartName"), QStringLiteral("/xl/sharedStrings.xml"));
    w.writeAttribute(QStringLiteral("ContentType"),
                     QStringLiteral("application/vnd.openxmlformats-officedocument.spreadsheetml.sharedStrings+xml"));

    for (int i = 0; i < sheetCount; ++i) {
        w.writeEmptyElement(QStringLiteral("Override"));
        w.writeAttribute(QStringLiteral("PartName"), QStringLiteral("/xl/worksheets/sheet%1.xml").arg(i + 1));
        w.writeAttribute(QStringLiteral("ContentType"),
                         QStringLiteral("application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml"));
    }

    w.writeEndElement();
    w.writeEndDocument();
    return xml;
}

QByteArray buildRootRelsXml() {
    QByteArray xml;
    QXmlStreamWriter w(&xml);
    w.writeStartDocument(QStringLiteral("1.0"), true);
    w.writeStartElement(QStringLiteral("Relationships"));
    w.writeDefaultNamespace(QStringLiteral("http://schemas.openxmlformats.org/package/2006/relationships"));
    w.writeEmptyElement(QStringLiteral("Relationship"));
    w.writeAttribute(QStringLiteral("Id"), QStringLiteral("rId1"));
    w.writeAttribute(QStringLiteral("Type"),
                     QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument"));
    w.writeAttribute(QStringLiteral("Target"), QStringLiteral("xl/workbook.xml"));
    w.writeEndElement();
    w.writeEndDocument();
    return xml;
}

QByteArray buildWorkbookXml(const QStringList &sheetNames) {
    QByteArray xml;
    QXmlStreamWriter w(&xml);
    w.writeStartDocument(QStringLiteral("1.0"), true);
    w.writeStartElement(QStringLiteral("workbook"));
    w.writeDefaultNamespace(QStringLiteral("http://schemas.openxmlformats.org/spreadsheetml/2006/main"));
    w.writeNamespace(QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships"),
                     QStringLiteral("r"));
    w.writeStartElement(QStringLiteral("bookViews"));
    w.writeEmptyElement(QStringLiteral("workbookView"));
    w.writeAttribute(QStringLiteral("xWindow"), QStringLiteral("0"));
    w.writeAttribute(QStringLiteral("yWindow"), QStringLiteral("0"));
    w.writeAttribute(QStringLiteral("windowWidth"), QStringLiteral("24000"));
    w.writeAttribute(QStringLiteral("windowHeight"), QStringLiteral("15000"));
    w.writeEndElement();
    w.writeStartElement(QStringLiteral("sheets"));
    for (int i = 0; i < sheetNames.size(); ++i) {
        w.writeEmptyElement(QStringLiteral("sheet"));
        w.writeAttribute(QStringLiteral("name"), sanitizeXmlText(sheetNames.at(i)));
        w.writeAttribute(QStringLiteral("sheetId"), QString::number(i + 1));
        w.writeAttribute(QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships"),
                         QStringLiteral("id"), QStringLiteral("rId%1").arg(i + 1));
    }
    w.writeEndElement();
    w.writeEndElement();
    w.writeEndDocument();
    return xml;
}

QByteArray buildWorkbookRelsXml(int sheetCount) {
    QByteArray xml;
    QXmlStreamWriter w(&xml);
    w.writeStartDocument(QStringLiteral("1.0"), true);
    w.writeStartElement(QStringLiteral("Relationships"));
    w.writeDefaultNamespace(QStringLiteral("http://schemas.openxmlformats.org/package/2006/relationships"));
    for (int i = 0; i < sheetCount; ++i) {
        w.writeEmptyElement(QStringLiteral("Relationship"));
        w.writeAttribute(QStringLiteral("Id"), QStringLiteral("rId%1").arg(i + 1));
        w.writeAttribute(QStringLiteral("Type"),
                         QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships/worksheet"));
        w.writeAttribute(QStringLiteral("Target"), QStringLiteral("worksheets/sheet%1.xml").arg(i + 1));
    }
    w.writeEmptyElement(QStringLiteral("Relationship"));
    w.writeAttribute(QStringLiteral("Id"), QStringLiteral("rId%1").arg(sheetCount + 1));
    w.writeAttribute(QStringLiteral("Type"),
                     QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles"));
    w.writeAttribute(QStringLiteral("Target"), QStringLiteral("styles.xml"));
    w.writeEmptyElement(QStringLiteral("Relationship"));
    w.writeAttribute(QStringLiteral("Id"), QStringLiteral("rId%1").arg(sheetCount + 2));
    w.writeAttribute(QStringLiteral("Type"),
                     QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships/sharedStrings"));
    w.writeAttribute(QStringLiteral("Target"), QStringLiteral("sharedStrings.xml"));
    w.writeEndElement();
    w.writeEndDocument();
    return xml;
}

QByteArray buildStylesXml() {
    QByteArray xml;
    QXmlStreamWriter w(&xml);
    w.writeStartDocument(QStringLiteral("1.0"), true);
    w.writeStartElement(QStringLiteral("styleSheet"));
    w.writeDefaultNamespace(QStringLiteral("http://schemas.openxmlformats.org/spreadsheetml/2006/main"));

    w.writeStartElement(QStringLiteral("fonts"));
    w.writeAttribute(QStringLiteral("count"), QStringLiteral("2"));
    w.writeStartElement(QStringLiteral("font"));
    w.writeEmptyElement(QStringLiteral("sz"));
    w.writeAttribute(QStringLiteral("val"), QStringLiteral("11"));
    w.writeEmptyElement(QStringLiteral("name"));
    w.writeAttribute(QStringLiteral("val"), QStringLiteral("Calibri"));
    w.writeEndElement();
    w.writeStartElement(QStringLiteral("font"));
    w.writeEmptyElement(QStringLiteral("b"));
    w.writeEmptyElement(QStringLiteral("sz"));
    w.writeAttribute(QStringLiteral("val"), QStringLiteral("11"));
    w.writeEmptyElement(QStringLiteral("name"));
    w.writeAttribute(QStringLiteral("val"), QStringLiteral("Calibri"));
    w.writeEndElement();
    w.writeEndElement();

    w.writeStartElement(QStringLiteral("fills"));
    w.writeAttribute(QStringLiteral("count"), QStringLiteral("2"));
    w.writeStartElement(QStringLiteral("fill"));
    w.writeEmptyElement(QStringLiteral("patternFill"));
    w.writeAttribute(QStringLiteral("patternType"), QStringLiteral("none"));
    w.writeEndElement();
    w.writeStartElement(QStringLiteral("fill"));
    w.writeEmptyElement(QStringLiteral("patternFill"));
    w.writeAttribute(QStringLiteral("patternType"), QStringLiteral("gray125"));
    w.writeEndElement();
    w.writeEndElement();

    w.writeStartElement(QStringLiteral("borders"));
    w.writeAttribute(QStringLiteral("count"), QStringLiteral("1"));
    w.writeStartElement(QStringLiteral("border"));
    w.writeEmptyElement(QStringLiteral("left"));
    w.writeEmptyElement(QStringLiteral("right"));
    w.writeEmptyElement(QStringLiteral("top"));
    w.writeEmptyElement(QStringLiteral("bottom"));
    w.writeEmptyElement(QStringLiteral("diagonal"));
    w.writeEndElement();
    w.writeEndElement();

    w.writeStartElement(QStringLiteral("cellStyleXfs"));
    w.writeAttribute(QStringLiteral("count"), QStringLiteral("1"));
    w.writeEmptyElement(QStringLiteral("xf"));
    w.writeAttribute(QStringLiteral("numFmtId"), QStringLiteral("0"));
    w.writeAttribute(QStringLiteral("fontId"), QStringLiteral("0"));
    w.writeAttribute(QStringLiteral("fillId"), QStringLiteral("0"));
    w.writeAttribute(QStringLiteral("borderId"), QStringLiteral("0"));
    w.writeEndElement();

    w.writeStartElement(QStringLiteral("cellXfs"));
    w.writeAttribute(QStringLiteral("count"), QStringLiteral("2"));
    w.writeEmptyElement(QStringLiteral("xf"));
    w.writeAttribute(QStringLiteral("numFmtId"), QStringLiteral("0"));
    w.writeAttribute(QStringLiteral("fontId"), QStringLiteral("0"));
    w.writeAttribute(QStringLiteral("fillId"), QStringLiteral("0"));
    w.writeAttribute(QStringLiteral("borderId"), QStringLiteral("0"));
    w.writeAttribute(QStringLiteral("xfId"), QStringLiteral("0"));
    w.writeEmptyElement(QStringLiteral("xf"));
    w.writeAttribute(QStringLiteral("numFmtId"), QStringLiteral("0"));
    w.writeAttribute(QStringLiteral("fontId"), QStringLiteral("1"));
    w.writeAttribute(QStringLiteral("fillId"), QStringLiteral("0"));
    w.writeAttribute(QStringLiteral("borderId"), QStringLiteral("0"));
    w.writeAttribute(QStringLiteral("xfId"), QStringLiteral("0"));
    w.writeAttribute(QStringLiteral("applyFont"), QStringLiteral("1"));
    w.writeEndElement();

    w.writeEndElement();
    w.writeEndDocument();
    return xml;
}

void appendEscapedXmlText(QByteArray &out, QStringView text) {
    const QString clean = sanitizeXmlText(text.toString());
    const QByteArray utf8 = clean.toUtf8();
    const char *data = utf8.constData();
    const qsizetype len = utf8.size();
    qsizetype chunkStart = 0;
    for (qsizetype i = 0; i < len; ++i) {
        const char ch = data[i];
        const char *esc = nullptr;
        switch (ch) {
        case '&': esc = "&amp;"; break;
        case '<': esc = "&lt;"; break;
        case '>': esc = "&gt;"; break;
        default: break;
        }
        if (esc) {
            if (i > chunkStart)
                out.append(data + chunkStart, i - chunkStart);
            out.append(esc);
            chunkStart = i + 1;
        }
    }
    if (len > chunkStart)
        out.append(data + chunkStart, len - chunkStart);
}

struct SharedStringTable {
    QHash<QString, int> indexByText;
    QVector<QString> strings;
    qint64 totalRefs = 0;
    int intern(const QString &raw) {
        ++totalRefs;
        if (const auto it = indexByText.constFind(raw); it != indexByText.cend()) return *it;
        const int idx = int(strings.size());
        indexByText.insert(raw, idx); strings.push_back(raw);
        return idx;
    }
};
QByteArray buildSharedStringsXml(const SharedStringTable &sst) {
    QByteArray xml;
    xml.reserve(qMax<qsizetype>(256, qsizetype(sst.strings.size()) * 24 + 128));
    xml.append("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
               "<sst xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\" count=\"" +
               QByteArray::number(sst.totalRefs) + "\" uniqueCount=\"" + QByteArray::number(sst.strings.size()) + "\">");
    for (const QString &s : sst.strings) {
        xml.append(!s.isEmpty() && (s.front().isSpace() || s.back().isSpace()) ? "<si><t xml:space=\"preserve\">" : "<si><t>");
        appendEscapedXmlText(xml, s);
        xml.append("</t></si>");
    }
    return xml.append("</sst>");
}
void appendSharedStringCellXml(QByteArray &xml, const QByteArray &colLetters, const QByteArray &rowStr,
                               const QString &text, SharedStringTable &sst, bool bold = false) {
    xml.append("<c r=\"" + colLetters + rowStr + (bold ? "\" t=\"s\" s=\"1\"><v>" : "\" t=\"s\"><v>") +
               QByteArray::number(sst.intern(text)) + "</v></c>");
}

void appendCellXml(QByteArray &xml, const QByteArray &colLetters, const QByteArray &rowStr,
                   const QVariant &value, SharedStringTable &sst) {
    if (!value.isValid() || value.isNull())
        return;

    const int type = value.userType();
    if (type == QMetaType::Bool) {
        xml.append("<c r=\"");
        xml.append(colLetters);
        xml.append(rowStr);
        xml.append("\" t=\"b\"><v>");
        xml.append(value.toBool() ? '1' : '0');
        xml.append("</v></c>");
        return;
    }

    if (type == QMetaType::Int || type == QMetaType::UInt ||
        type == QMetaType::LongLong || type == QMetaType::ULongLong ||
        type == QMetaType::Short || type == QMetaType::UShort ||
        type == QMetaType::SChar || type == QMetaType::UChar) {
        xml.append("<c r=\"");
        xml.append(colLetters);
        xml.append(rowStr);
        xml.append("\" t=\"n\"><v>");
        xml.append(QByteArray::number(value.toLongLong()));
        xml.append("</v></c>");
        return;
    }

    if (type == QMetaType::Double || type == QMetaType::Float) {
        const double d = value.toDouble();
        if (std::isfinite(d)) {
            xml.append("<c r=\"");
            xml.append(colLetters);
            xml.append(rowStr);
            xml.append("\" t=\"n\"><v>");
            xml.append(QByteArray::number(d, 'g', 17));
            xml.append("</v></c>");
            return;
        }
    }

    if (type == QMetaType::QByteArray) {
        appendSharedStringCellXml(xml, colLetters, rowStr, QString::fromLatin1(value.toByteArray().toHex()), sst);
        return;
    }

    appendSharedStringCellXml(xml, colLetters, rowStr, value.toString(), sst);
}

QByteArray buildSheetXml(const XlsxSheetData &sheet,
                         const Cancellation &cancel,
                         const TaskProgressCallback &progress,
                         qint64 &doneRows,
                         qint64 totalRows,
                         int sheetIndex,
                         SharedStringTable &sst) {
    int maxCols = sheet.columns.size();
    for (const auto &row : sheet.rows)
        maxCols = qMax(maxCols, int(row.size()));
    QVector<QByteArray> colNames;
    colNames.reserve(maxCols);
    for (int c = 0; c < maxCols; ++c)
        colNames.append(columnLetters(c).toLatin1());

    QByteArray xml;
    const qsizetype estBytes = qBound<qsizetype>(
        qsizetype(4096),
        qsizetype((sheet.rows.size() + 1) * qMax(1, maxCols) * 32 + 512),
        qsizetype(64 * 1024 * 1024));
    xml.reserve(estBytes);
    xml.append("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
               "<worksheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\">");
    const int totalSheetRows = (sheet.columns.isEmpty() ? 0 : 1) + int(sheet.rows.size());
    if (maxCols > 0 && totalSheetRows > 0)
        xml.append("<dimension ref=\"A1:" + colNames.last() + QByteArray::number(totalSheetRows) + "\"/>");
    xml.append(sheetIndex == 0 ? "<sheetViews><sheetView tabSelected=\"1\" workbookViewId=\"0\"/></sheetViews>"
                               : "<sheetViews><sheetView workbookViewId=\"0\"/></sheetViews>");
    xml.append("<sheetFormatPr defaultRowHeight=\"15\"/><sheetData>");

    int rowNum = 1;
    if (!sheet.columns.isEmpty()) {
        const QByteArray rowStr = QByteArray::number(rowNum);
        xml.append("<row r=\"");
        xml.append(rowStr);
        xml.append("\">");
        for (int col = 0; col < sheet.columns.size(); ++col)
            appendSharedStringCellXml(xml, colNames.at(col), rowStr, sheet.columns.at(col), sst, true);
        xml.append("</row>");
        ++rowNum;
    }

    QElapsedTimer progressTimer;
    progressTimer.start();
    for (const auto &row : sheet.rows) {
        if (cancel && cancel->load())
            fail(QStringLiteral("导出已停止"));
        const QByteArray rowStr = QByteArray::number(rowNum);
        xml.append("<row r=\"");
        xml.append(rowStr);
        xml.append("\">");
        for (int col = 0; col < row.size(); ++col)
            appendCellXml(xml, colNames.at(col), rowStr, row.at(col), sst);
        xml.append("</row>");
        ++rowNum;
        ++doneRows;
        if (progress && (doneRows == totalRows || (doneRows % 256 == 0 && progressTimer.elapsed() >= 50))) {
            progressTimer.restart();
            progress({doneRows, totalRows, TaskUnit::Rows, QStringLiteral("正在生成 XLSX")});
        }
    }

    xml.append("</sheetData></worksheet>");
    return xml;
}

void writeWorkbookToDevice(QIODevice &device,
                           const QVector<XlsxSheetData> &inputSheets,
                           const Cancellation &cancel,
                           const TaskProgressCallback &progress) {
    QVector<XlsxSheetData> sheets = inputSheets;
    if (sheets.isEmpty())
        sheets.push_back(XlsxSheetData{});

    qint64 totalRows = 0;
    for (const auto &sheet : sheets)
        totalRows += sheet.rows.size();
    qint64 doneRows = 0;
    if (progress)
        progress({0, totalRows, TaskUnit::Rows, QStringLiteral("正在生成 XLSX")});

    const QStringList sheetNames = sanitizeSheetNames(sheets);

    ZipWriter zip(device);
    zip.addEntry(QByteArrayLiteral("[Content_Types].xml"), buildContentTypesXml(sheets.size()));
    zip.addEntry(QByteArrayLiteral("_rels/.rels"), buildRootRelsXml());
    zip.addEntry(QByteArrayLiteral("xl/workbook.xml"), buildWorkbookXml(sheetNames));
    zip.addEntry(QByteArrayLiteral("xl/_rels/workbook.xml.rels"), buildWorkbookRelsXml(sheets.size()));
    zip.addEntry(QByteArrayLiteral("xl/styles.xml"), buildStylesXml());

    SharedStringTable sst;
    for (int i = 0; i < sheets.size(); ++i) {
        if (cancel && cancel->load())
            fail(QStringLiteral("导出已停止"));
        const QByteArray sheetPath = QStringLiteral("xl/worksheets/sheet%1.xml").arg(i + 1).toUtf8();
        const QByteArray sheetXml = buildSheetXml(sheets.at(i), cancel, progress, doneRows, totalRows, i, sst);
        zip.addEntry(sheetPath, sheetXml);
    }
    zip.addEntry(QByteArrayLiteral("xl/sharedStrings.xml"), buildSharedStringsXml(sst));
    zip.finish();
}

struct WorkbookSheetRef {
    QString name;
    QString rId;
    QString targetPath;
};

QString normalizeWorkbookTarget(QString target) {
    target.replace(QLatin1Char('\\'), QLatin1Char('/'));
    if (target.startsWith(QLatin1Char('/')))
        target.remove(0, 1);
    else if (!target.startsWith(QStringLiteral("xl/")))
        target = QStringLiteral("xl/") + target;
    return QDir::cleanPath(target);
}

QVector<WorkbookSheetRef> parseWorkbookSheets(ZipArchive &archive, QString *sharedStringsPath = nullptr) {
    QHash<QString, QString> relTargets;
    if (archive.contains(QStringLiteral("xl/_rels/workbook.xml.rels"))) {
        const QByteArray relBytes = archive.readBytes(QStringLiteral("xl/_rels/workbook.xml.rels"), 4 * 1024 * 1024);
        QXmlStreamReader relXml(relBytes);
        while (!relXml.atEnd()) {
            relXml.readNext();
            if (relXml.isStartElement() && relXml.name() == QLatin1String("Relationship")) {
                const auto attrs = relXml.attributes();
                const QString id = attrs.value(QStringLiteral("Id")).toString();
                const QString type = attrs.value(QStringLiteral("Type")).toString();
                const QString target = attrs.value(QStringLiteral("Target")).toString();
                if (!id.isEmpty() && !target.isEmpty())
                    relTargets.insert(id, normalizeWorkbookTarget(target));
                if (sharedStringsPath && type.endsWith(QLatin1String("/sharedStrings")) && !target.isEmpty())
                    *sharedStringsPath = normalizeWorkbookTarget(target);
            }
        }
    }
    if (sharedStringsPath && sharedStringsPath->isEmpty() && archive.contains(QStringLiteral("xl/sharedStrings.xml")))
        *sharedStringsPath = QStringLiteral("xl/sharedStrings.xml");

    QVector<WorkbookSheetRef> sheets;
    const QByteArray wbBytes = archive.readBytes(QStringLiteral("xl/workbook.xml"), 8 * 1024 * 1024);
    QXmlStreamReader wbXml(wbBytes);
    while (!wbXml.atEnd()) {
        wbXml.readNext();
        if (wbXml.isStartElement() && wbXml.name() == QLatin1String("sheet")) {
            const auto attrs = wbXml.attributes();
            WorkbookSheetRef ref;
            ref.name = attrs.value(QStringLiteral("name")).toString();
            ref.rId = attrs.value(QStringLiteral("http://schemas.openxmlformats.org/officeDocument/2006/relationships"),
                                  QStringLiteral("id")).toString();
            if (ref.rId.isEmpty())
                ref.rId = attrs.value(QStringLiteral("r:id")).toString();
            ref.targetPath = relTargets.value(ref.rId);
            if (ref.targetPath.isEmpty())
                ref.targetPath = QStringLiteral("xl/worksheets/sheet%1.xml").arg(sheets.size() + 1);
            sheets.push_back(std::move(ref));
        }
    }
    if (wbXml.hasError())
        fail(quesail::trText(QStringLiteral("解析 workbook.xml 失败：%1")).arg(wbXml.errorString()));
    return sheets;
}

QStringList loadSharedStrings(ZipArchive &archive, const QString &path) {
    QStringList strings;
    if (path.isEmpty() || !archive.contains(path))
        return strings;
    const QByteArray ssBytes = archive.readBytes(path, kMaxMetadataEntryBytes);
    QXmlStreamReader xml(ssBytes);
    bool inSi = false;
    int phoneticDepth = 0;
    QString current;
    while (!xml.atEnd()) {
        const auto token = xml.readNext();
        if (token == QXmlStreamReader::StartElement) {
            if (xml.name() == QLatin1String("si")) {
                inSi = true;
                current.clear();
            } else if (inSi && xml.name() == QLatin1String("rPh")) {
                ++phoneticDepth;
            } else if (inSi && phoneticDepth == 0 && xml.name() == QLatin1String("t")) {
                current += xml.readElementText(QXmlStreamReader::IncludeChildElements);
            }
        } else if (token == QXmlStreamReader::EndElement) {
            if (inSi && xml.name() == QLatin1String("rPh")) {
                if (phoneticDepth > 0)
                    --phoneticDepth;
            } else if (inSi && xml.name() == QLatin1String("si")) {
                inSi = false;
                phoneticDepth = 0;
                if (strings.size() >= kMaxSharedStringsCount)
                    fail(QStringLiteral("XLSX sharedStrings 数量超过上限"));
                strings << current;
            }
        }
    }
    if (xml.hasError())
        fail(quesail::trText(QStringLiteral("解析 sharedStrings.xml 失败：%1")).arg(xml.errorString()));
    return strings;
}

QVariant decodeCellValue(const QString &cellType,
                         const QString &vText,
                         const QString &inlineText,
                         bool hasInline,
                         bool hasV,
                         const QStringList &sharedStrings) {
    if (cellType == QLatin1String("inlineStr"))
        return hasInline ? QVariant(inlineText) : QVariant();

    if (cellType == QLatin1String("s")) {
        if (!hasV)
            return QVariant();
        bool ok = false;
        const int idx = vText.trimmed().toInt(&ok);
        if (!ok || idx < 0 || idx >= sharedStrings.size())
            return QVariant();
        return sharedStrings.at(idx);
    }

    if (cellType == QLatin1String("b")) {
        if (!hasV)
            return QVariant();
        const QString trimmed = vText.trimmed();
        if (trimmed == QLatin1String("1") || trimmed.compare(QLatin1String("true"), Qt::CaseInsensitive) == 0)
            return true;
        if (trimmed == QLatin1String("0") || trimmed.compare(QLatin1String("false"), Qt::CaseInsensitive) == 0)
            return false;
        return QVariant();
    }

    if (cellType == QLatin1String("str") || cellType == QLatin1String("e"))
        return hasV ? QVariant(vText) : QVariant();

    if (!hasV || vText.isEmpty())
        return QVariant();

    const QString trimmed = vText.trimmed();
    if (!trimmed.contains(QLatin1Char('.')) &&
        !trimmed.contains(QLatin1Char('e')) &&
        !trimmed.contains(QLatin1Char('E'))) {
        bool okInt = false;
        const qlonglong intVal = trimmed.toLongLong(&okInt);
        if (okInt)
            return intVal;
    }
    bool okDouble = false;
    const double dblVal = trimmed.toDouble(&okDouble);
    if (okDouble && std::isfinite(dblVal))
        return dblVal;
    return vText;
}

bool iterateSheetRows(ZipArchive &archive,
                      const QString &sheetPath,
                      const QStringList &sharedStrings,
                      int maxCols,
                      const std::function<bool(const QVector<QVariant> &, bool colTruncated)> &onRow,
                      const Cancellation &cancel,
                      int *dimensionRowsEstimate = nullptr) {
    const ZipReadEntry *entry = archive.findEntry(sheetPath);
    if (!entry)
        fail(quesail::trText(QStringLiteral("找不到工作表条目：%1")).arg(sheetPath));

    ZipEntryIODevice stream(archive, *entry);
    QXmlStreamReader xml(&stream);

    bool inRow = false;
    int nextSequentialCol = 0;
    QVector<QVariant> currentRow;
    bool rowColTruncated = false;

    while (!xml.atEnd()) {
        if (cancel && cancel->load())
            return false;

        const auto token = xml.readNext();
        if (token == QXmlStreamReader::StartElement) {
            if (dimensionRowsEstimate && xml.name() == QLatin1String("dimension")) {
                const QString ref = xml.attributes().value(QStringLiteral("ref")).toString();
                const int colon = ref.indexOf(QLatin1Char(':'));
                if (colon >= 0) {
                    const int startRow = parseRowNumber(ref.left(colon));
                    const int endRow = parseRowNumber(ref.mid(colon + 1));
                    if (startRow >= 1 && endRow >= startRow)
                        *dimensionRowsEstimate = endRow - startRow;
                }
            } else if (xml.name() == QLatin1String("row")) {
                inRow = true;
                nextSequentialCol = 0;
                currentRow.clear();
                rowColTruncated = false;
            } else if (inRow && xml.name() == QLatin1String("c")) {
                const auto attrs = xml.attributes();
                const QString ref = attrs.value(QStringLiteral("r")).toString();
                const QString cellType = attrs.value(QStringLiteral("t")).toString();

                int colIdx = ref.isEmpty() ? nextSequentialCol : parseColumnIndex(ref);
                if (colIdx < 0)
                    colIdx = nextSequentialCol;
                nextSequentialCol = colIdx + 1;

                QString vText;
                QString inlineText;
                bool hasV = false;
                bool hasInline = false;
                bool inIs = false;
                int phoneticDepth = 0;

                while (!xml.atEnd()) {
                    const auto inner = xml.readNext();
                    if (inner == QXmlStreamReader::StartElement) {
                        if (xml.name() == QLatin1String("v")) {
                            hasV = true;
                            vText = xml.readElementText(QXmlStreamReader::IncludeChildElements);
                        } else if (xml.name() == QLatin1String("is")) {
                            inIs = true;
                        } else if (inIs && xml.name() == QLatin1String("rPh")) {
                            ++phoneticDepth;
                        } else if (inIs && phoneticDepth == 0 && xml.name() == QLatin1String("t")) {
                            hasInline = true;
                            inlineText += xml.readElementText(QXmlStreamReader::IncludeChildElements);
                        }
                    } else if (inner == QXmlStreamReader::EndElement) {
                        if (inIs && xml.name() == QLatin1String("rPh")) {
                            if (phoneticDepth > 0)
                                --phoneticDepth;
                        } else if (inIs && xml.name() == QLatin1String("is")) {
                            inIs = false;
                            phoneticDepth = 0;
                        } else if (xml.name() == QLatin1String("c")) {
                            break;
                        }
                    }
                }

                const QVariant val = decodeCellValue(cellType, vText, inlineText, hasInline, hasV, sharedStrings);
                if (maxCols > 0 && colIdx >= maxCols) {
                    rowColTruncated = true;
                } else if (colIdx < kMaxXlsxCols) {
                    if (colIdx >= currentRow.size())
                        currentRow.resize(colIdx + 1);
                    currentRow[colIdx] = val;
                }
            }
        } else if (token == QXmlStreamReader::EndElement) {
            if (inRow && xml.name() == QLatin1String("row")) {
                inRow = false;
                if (!onRow(currentRow, rowColTruncated))
                    return true;
            }
        }
    }

    if (xml.hasError())
        fail(quesail::trText(QStringLiteral("解析 XLSX 工作表 XML 失败：%1")).arg(xml.errorString()));
    return true;
}

} // namespace

QByteArray writeXlsxBytes(const QVector<XlsxSheetData> &sheets,
                          const Cancellation &cancel,
                          const TaskProgressCallback &progress) {
    QByteArray bytes;
    QBuffer buffer(&bytes);
    if (!buffer.open(QIODevice::WriteOnly))
        fail(QStringLiteral("无法打开内存缓冲区写入 XLSX"));
    writeWorkbookToDevice(buffer, sheets, cancel, progress);
    return bytes;
}

TaskResult writeXlsxFile(const QString &path,
                         const QVector<XlsxSheetData> &sheets,
                         const Cancellation &cancel,
                         const TaskProgressCallback &progress) {
    TaskResult outcome;
    try {
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly))
            fail(file.errorString().isEmpty() ? QStringLiteral("无法创建 XLSX 文件") : file.errorString());
        writeWorkbookToDevice(file, sheets, cancel, progress);
        if (cancel && cancel->load())
            fail(QStringLiteral("导出已停止"));
        if (!file.commit())
            fail(file.errorString().isEmpty() ? QStringLiteral("提交 XLSX 文件失败") : file.errorString());

        qint64 totalRows = 0;
        for (const auto &sheet : sheets)
            totalRows += sheet.rows.size();
        outcome.detail = quesail::trText(QStringLiteral("已导出 %1 行")).arg(totalRows);
        outcome.artifacts << path;
        return outcome;
    } catch (const std::exception &e) {
        outcome.cancelled = cancel && cancel->load();
        outcome.error = QString::fromUtf8(e.what());
        return outcome;
    }
}

QStringList readXlsxSheetNames(const QString &path) {
    ZipArchive archive(path);
    const auto sheets = parseWorkbookSheets(archive);
    QStringList names;
    names.reserve(sheets.size());
    for (const auto &sheet : sheets)
        names << sheet.name;
    return names;
}

XlsxPreview readXlsxPreview(const QString &path, int sheetIndex, int maxRows, int maxCols) {
    XlsxPreview preview;
    if (maxRows < 0)
        maxRows = 0;
    if (maxCols <= 0)
        maxCols = 1;

    ZipArchive archive(path);
    QString sharedStringsPath;
    const auto sheets = parseWorkbookSheets(archive, &sharedStringsPath);
    for (const auto &sheet : sheets)
        preview.sheets << sheet.name;
    if (sheets.isEmpty())
        return preview;

    if (sheetIndex < 0 || sheetIndex >= sheets.size())
        fail(quesail::trText(QStringLiteral("工作表索引超出范围：%1")).arg(sheetIndex));
    preview.selectedSheet = sheetIndex;

    const QStringList sharedStrings = loadSharedStrings(archive, sharedStringsPath);

    bool hasHeader = false;
    int dimEstimate = -1;
    int maxSeenCols = 0;
    int seenDataRows = 0;

    iterateSheetRows(
        archive,
        sheets.at(sheetIndex).targetPath,
        sharedStrings,
        maxCols,
        [&](const QVector<QVariant> &row, bool colTruncated) {
            if (colTruncated)
                preview.truncated = true;
            if (!hasHeader) {
                hasHeader = true;
                preview.columns.reserve(row.size());
                for (const auto &cell : row)
                    preview.columns << cell.toString();
                maxSeenCols = preview.columns.size();
                return true;
            }
            if (seenDataRows >= maxRows) {
                preview.truncated = true;
                return false;
            }
            ++seenDataRows;
            maxSeenCols = qMax(maxSeenCols, int(row.size()));
            preview.rows.push_back(row);
            return true;
        },
        cancellation(),
        &dimEstimate);

    if (maxSeenCols > preview.columns.size()) {
        for (int c = preview.columns.size(); c < maxSeenCols; ++c)
            preview.columns << quesail::trText(QStringLiteral("列 %1")).arg(c + 1);
    }
    for (auto &row : preview.rows) {
        if (row.size() < maxSeenCols)
            row.resize(maxSeenCols);
    }
    preview.totalRowsEstimate = dimEstimate >= 0 ? qMax(dimEstimate, int(preview.rows.size())) : int(preview.rows.size());
    return preview;
}

bool streamXlsxRows(const QString &path,
                    int sheetIndex,
                    const std::function<bool(const QVector<QVariant> &)> &onRow,
                    const Cancellation &cancel) {
    ZipArchive archive(path);
    QString sharedStringsPath;
    const auto sheets = parseWorkbookSheets(archive, &sharedStringsPath);
    if (sheetIndex < 0 || sheetIndex >= sheets.size())
        fail(quesail::trText(QStringLiteral("工作表索引超出范围：%1")).arg(sheetIndex));

    const QStringList sharedStrings = loadSharedStrings(archive, sharedStringsPath);
    return iterateSheetRows(
        archive,
        sheets.at(sheetIndex).targetPath,
        sharedStrings,
        kMaxXlsxCols,
        [&](const QVector<QVariant> &row, bool) {
            return onRow ? onRow(row) : true;
        },
        cancel);
}

XlsxRowChunkPlan planXlsxRowChunking(int totalRows, int maxRowsPerSheet) {
    XlsxRowChunkPlan plan;
    plan.totalRows = qMax(0, totalRows);
    plan.maxRowsPerSheet = qBound(100, maxRowsPerSheet, 1000000);
    if (plan.totalRows == 0) {
        plan.sheetCount = 1;
        plan.splitRequired = false;
        return plan;
    }
    plan.sheetCount = (plan.totalRows + plan.maxRowsPerSheet - 1) / plan.maxRowsPerSheet;
    plan.splitRequired = plan.sheetCount > 1;
    return plan;
}

QString formatOpenOfficeCompatibleXlsxCellRef(int rowZeroBased, int colZeroBased) {
    if (rowZeroBased < 0 || rowZeroBased >= 1048576 ||
        colZeroBased < 0 || colZeroBased >= 16384) {
        return {};
    }
    QString colLetters;
    int col = colZeroBased;
    while (col >= 0) {
        colLetters.prepend(QLatin1Char('A' + (col % 26)));
        col = (col / 26) - 1;
    }
    return colLetters + QString::number(rowZeroBased + 1);
}

QString formatBinaryCellForXlsxExport(const QByteArray &bytes, int maxBytes) {
    if (bytes.isEmpty())
        return QStringLiteral("0x");
    const int cap = qBound(16, maxBytes, 65536);
    if (bytes.size() <= cap)
        return QStringLiteral("0x") + QString::fromLatin1(bytes.toHex().toUpper());
    return QStringLiteral("0x") + QString::fromLatin1(bytes.left(cap).toHex().toUpper()) + QStringLiteral("...");
}

namespace {
bool isValidStrictUtf8Bytes(const QByteArray &bytes) {
    const auto *data = reinterpret_cast<const unsigned char *>(bytes.constData());
    const int n = bytes.size();
    int i = 0;
    while (i < n) {
        const unsigned char b = data[i];
        if (b <= 0x7F) {
            ++i;
            continue;
        }
        int expectedLen = 0;
        quint32 cp = 0;
        if ((b & 0xE0) == 0xC0) {
            expectedLen = 2;
            cp = b & 0x1F;
            if (cp < 2) return false; // overlong
        } else if ((b & 0xF0) == 0xE0) {
            expectedLen = 3;
            cp = b & 0x0F;
        } else if ((b & 0xF8) == 0xF0) {
            expectedLen = 4;
            cp = b & 0x07;
        } else {
            return false;
        }
        if (i + expectedLen > n)
            return false;
        for (int k = 1; k < expectedLen; ++k) {
            const unsigned char cont = data[i + k];
            if ((cont & 0xC0) != 0x80)
                return false;
            cp = (cp << 6) | (cont & 0x3F);
        }
        if ((expectedLen == 3 && cp < 0x800) ||
            (expectedLen == 4 && (cp < 0x10000 || cp > 0x10FFFF)) ||
            (cp >= 0xD800 && cp <= 0xDFFF)) {
            return false;
        }
        i += expectedLen;
    }
    return true;
}
} // namespace

QString decodeSpreadsheetImportTextSafely(const QByteArray &rawBytes,
                                          bool *usedFallbackEncoding) {
    if (usedFallbackEncoding)
        *usedFallbackEncoding = false;
    QByteArray payload = rawBytes;
    if (payload.startsWith("\xEF\xBB\xBF")) {
        payload.remove(0, 3);
        return QString::fromUtf8(payload);
    }
    if (isValidStrictUtf8Bytes(payload))
        return QString::fromUtf8(payload);
    if (usedFallbackEncoding)
        *usedFallbackEncoding = true;
    return QString::fromLatin1(payload);
}

} // namespace quesail
