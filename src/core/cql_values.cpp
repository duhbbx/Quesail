#include "quesail/cql_values.hpp"

#include <QHostAddress>
#include <QRegularExpression>
#include <QSet>
#include <QUuid>
#include <stdexcept>

namespace quesail {
namespace {
[[noreturn]] void fail(const QString& reason) { throw std::runtime_error(reason.toStdString()); }

const QRegularExpression decimal(R"(\A[+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[eE][+-]?[0-9]+)?\z)");
const QRegularExpression uuid(R"(\A[0-9a-fA-F]{8}(?:-[0-9a-fA-F]{4}){3}-[0-9a-fA-F]{12}\z)");
const QRegularExpression blob(R"(\A0x(?:[0-9a-fA-F]{2})*\z)");
const QRegularExpression duration(R"(\A[+-]?[0-9]+mo[0-9]+d[0-9]+ns\z)");

bool atomicLiteral(const QString& text) {
    return decimal.match(text).hasMatch() || uuid.match(text).hasMatch() || blob.match(text).hasMatch() ||
        duration.match(text).hasMatch() ||
        QStringList{"true","false","null","nan","infinity","-infinity"}.contains(text.toLower());
}

class CollectionLiteral {
public:
    explicit CollectionLiteral(const QString& text) : text_(text) {}

    bool complete() {
        const auto parsed=term(0);
        whitespace();
        return parsed && position_==text_.size();
    }
private:
    void whitespace() {
        while (position_ < text_.size() && text_.at(position_).isSpace()) ++position_;
    }
    bool take(QChar character) {
        whitespace();
        if (position_>=text_.size() || text_.at(position_)!=character) return false;
        ++position_;
        return true;
    }
    bool quoted(QChar quote) {
        if (!take(quote)) return false;
        while (position_<text_.size()) {
            if (text_.at(position_++)!=quote) continue;
            if (position_>=text_.size() || text_.at(position_)!=quote) return true;
            ++position_;
        }
        return false;
    }
    bool term(int depth) {
        whitespace();
        if (depth>16 || position_>=text_.size()) return false;
        const auto head=text_.at(position_);
        if (head=='\'') return quoted(head);
        const auto close=head=='{' ? QChar('}') : head=='[' ? QChar(']') : head=='(' ? QChar(')') : QChar{};
        if (!close.isNull()) {
            ++position_;
            if (take(close)) return true;
            do {
                whitespace();
                if (head=='{' && position_<text_.size() && text_.at(position_)=='"') {
                    if (!quoted('"') || !take(':') || !term(depth+1)) return false;
                } else {
                    if (!term(depth+1)) return false;
                    if (head=='{' && take(':') && !term(depth+1)) return false;
                }
            } while (take(','));
            return take(close);
        }
        const auto start=position_;
        while (position_<text_.size() && !text_.at(position_).isSpace() &&
               !QStringLiteral(",}]:)").contains(text_.at(position_))) ++position_;
        return position_>start && atomicLiteral(text_.mid(start,position_-start));
    }
    const QString& text_;
    qsizetype position_=0;
};
}

QString cqlValueSql(const QVariant& value, const QString& type) {
    if (!value.isValid() || value.isNull()) return "null";
    auto base=type.trimmed().toLower();
    while (base.startsWith("frozen<")) base=base.mid(7);
    base=base.section('<',0,0).remove('>');
    const auto text=value.toString();
    if (value.userType()==QMetaType::QByteArray) {
        if (!base.isEmpty() && base!="blob") fail("此 CQL 二进制类型需要数据库原生导出。");
        return "0x"+QString::fromLatin1(value.toByteArray().toHex());
    }
    if (text.contains(QChar(0)) || text.toUtf8().size()>1024*1024) fail("CQL 值含空字符或超过 1 MiB。");
    if (base=="counter") fail("CQL 计数器不能使用 INSERT 恢复。");
    if (base=="blob") {
        if (!blob.match(text).hasMatch()) fail("CQL BLOB 缓存需要十六进制字节。");
        return text;
    }
    if (base=="uuid" || base=="timeuuid") {
        if (!uuid.match(text).hasMatch()) fail("CQL UUID 缓存格式无效。");
        return text;
    }
    if (base=="boolean" || value.userType()==QMetaType::Bool) {
        const auto spelling=text.toLower();
        if (spelling!="true" && spelling!="false") fail("CQL 布尔值格式无效。");
        return spelling;
    }
    if (base=="duration") {
        if (!duration.match(text).hasMatch()) fail("CQL duration 缓存格式无效。");
        return text;
    }
    static const QSet<QString> numbers{"tinyint","smallint","int","bigint","varint","decimal","double","float"};
    if (numbers.contains(base)) {
        if (!decimal.match(text).hasMatch()) {
            const auto special=text.toLower();
            if (base=="float" || base=="double") {
                if (special=="nan") return "NaN";
                if (special=="inf" || special=="infinity") return "Infinity";
                if (special=="-inf" || special=="-infinity") return "-Infinity";
            }
            fail("CQL 数值缓存格式无效。");
        }
        return text;
    }
    static const QSet<QString> collections{"list","set","map","tuple","udt","vector"};
    if (collections.contains(base)) {
        const auto begin=(base=="list" || base=="vector") ? '[' : base=="tuple" ? '(' : '{';
        if (!text.startsWith(begin) || !CollectionLiteral(text).complete())
            fail("CQL 集合或元组缓存不完整，请重新查询后导出。");
        return text;
    }
    if (base=="inet" && QHostAddress(text).isNull()) fail("CQL inet 地址无效。");
    if (!QStringList{"","ascii","text","varchar","inet","date","time","timestamp"}.contains(base))
        fail("此 CQL 类型需要使用原生数据导出。");
    return "'"+QString(text).replace("'","''")+"'";
}

std::optional<CqlConsistencyLevel> parseCqlConsistencyLevel(const QString& raw) {
    QString norm = raw.trimmed().toUpper();
    if (norm.isEmpty())
        return std::nullopt;
    norm.replace(QLatin1Char('-'), QLatin1Char('_'));
    static const QRegularExpression spacesRe(QStringLiteral("\\s+"));
    norm.replace(spacesRe, QStringLiteral("_"));

    if (norm == QLatin1String("ANY")) return CqlConsistencyLevel::Any;
    if (norm == QLatin1String("ONE")) return CqlConsistencyLevel::One;
    if (norm == QLatin1String("TWO")) return CqlConsistencyLevel::Two;
    if (norm == QLatin1String("THREE")) return CqlConsistencyLevel::Three;
    if (norm == QLatin1String("QUORUM")) return CqlConsistencyLevel::Quorum;
    if (norm == QLatin1String("ALL")) return CqlConsistencyLevel::All;
    if (norm == QLatin1String("LOCAL_QUORUM")) return CqlConsistencyLevel::LocalQuorum;
    if (norm == QLatin1String("EACH_QUORUM")) return CqlConsistencyLevel::EachQuorum;
    if (norm == QLatin1String("SERIAL")) return CqlConsistencyLevel::Serial;
    if (norm == QLatin1String("LOCAL_SERIAL")) return CqlConsistencyLevel::LocalSerial;
    if (norm == QLatin1String("LOCAL_ONE")) return CqlConsistencyLevel::LocalOne;
    return std::nullopt;
}

QString formatCqlConsistencyLevel(CqlConsistencyLevel level) {
    switch (level) {
    case CqlConsistencyLevel::Any: return QStringLiteral("ANY");
    case CqlConsistencyLevel::One: return QStringLiteral("ONE");
    case CqlConsistencyLevel::Two: return QStringLiteral("TWO");
    case CqlConsistencyLevel::Three: return QStringLiteral("THREE");
    case CqlConsistencyLevel::Quorum: return QStringLiteral("QUORUM");
    case CqlConsistencyLevel::All: return QStringLiteral("ALL");
    case CqlConsistencyLevel::LocalQuorum: return QStringLiteral("LOCAL_QUORUM");
    case CqlConsistencyLevel::EachQuorum: return QStringLiteral("EACH_QUORUM");
    case CqlConsistencyLevel::Serial: return QStringLiteral("SERIAL");
    case CqlConsistencyLevel::LocalSerial: return QStringLiteral("LOCAL_SERIAL");
    case CqlConsistencyLevel::LocalOne: return QStringLiteral("LOCAL_ONE");
    }
    return QStringLiteral("ONE");
}

bool isValidCqlWriteConsistency(CqlConsistencyLevel level, QString* reason) {
    if (level == CqlConsistencyLevel::Serial || level == CqlConsistencyLevel::LocalSerial) {
        if (reason) {
            *reason = QStringLiteral("SERIAL / LOCAL_SERIAL 仅用于轻量级事务（LWT）条件写入或串行读取，不能作为常规写一致性级别。");
        }
        return false;
    }
    if (reason)
        reason->clear();
    return true;
}

QString buildCqlConsistencyCommand(CqlConsistencyLevel level) {
    return QStringLiteral("CONSISTENCY %1;").arg(formatCqlConsistencyLevel(level));
}

QString formatCqlUuidCanonicalString(const QVariant& rawValue) {
    if (!rawValue.isValid() || rawValue.isNull())
        return {};
    if (rawValue.userType() == QMetaType::QUuid) {
        return rawValue.toUuid().toString(QUuid::WithoutBraces).toLower();
    }
    if (rawValue.userType() == QMetaType::QByteArray) {
        const QByteArray bytes = rawValue.toByteArray();
        if (bytes.size() == 16)
            return QUuid::fromRfc4122(bytes).toString(QUuid::WithoutBraces).toLower();
    }
    const QString text = rawValue.toString().trimmed();
    const QUuid parsed(text);
    if (!parsed.isNull())
        return parsed.toString(QUuid::WithoutBraces).toLower();
    QString hex = text;
    if (hex.startsWith(QLatin1String("0x"), Qt::CaseInsensitive))
        hex = hex.mid(2);
    hex.remove(QLatin1Char('-'));
    static const QRegularExpression hex32Re(QStringLiteral("^[0-9a-fA-F]{32}$"));
    if (hex32Re.match(hex).hasMatch()) {
        const QString formatted = QStringLiteral("%1-%2-%3-%4-%5")
            .arg(hex.mid(0, 8), hex.mid(8, 4), hex.mid(12, 4), hex.mid(16, 4), hex.mid(20, 12));
        return formatted.toLower();
    }
    return text;
}
}
