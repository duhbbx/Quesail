#include "quesail/rabbitmq_commands.hpp"
#include "quesail/i18n.hpp"

#include "../drivers/collector.hpp"

#include <QRegularExpression>
#include <QUrl>

namespace quesail {
namespace {

using native::fail;

QString text(const QJsonObject& request,const QString& field,int limit,bool required=true) {
    const auto value=request.value(field);
    if (value.isUndefined() && !required) return {};
    if (!value.isString() || value.toString().toUtf8().size()>limit || value.toString().contains(QChar(0)))
        fail(quesail::trText(QStringLiteral("%1 格式无效。")).arg(field));
    return value.toString();
}

QByteArray pathPart(const QString& value) {
    if (value.isEmpty() || value=="." || value=="..") fail("RabbitMQ 资源名称无效。");
    return QUrl::toPercentEncoding(value);
}

}

RabbitMqMessageCommand parseRabbitMqMessageCommand(bool readOnly,const QJsonObject& request,QueryLimits limits) {
    const auto operation=request.value("resource").toString();
    const bool publish=operation=="publish";
    const bool subscribe=operation=="subscribe";
    if (!publish && !subscribe && operation!="messages") fail("未知的 RabbitMQ 消息操作。");
    if (readOnly && !subscribe) fail("此 RabbitMQ 连接处于只读模式。");
    RabbitMqMessageCommand out;
    if (publish) out.operation=RabbitMqMessageCommand::Operation::Publish;
    if (subscribe) out.operation=RabbitMqMessageCommand::Operation::Subscribe;
    out.vhost=text(request,"vhost",1024);
    out.name=text(request,"name",1024);
    const auto scope=pathPart(out.vhost);
    QStringList allowed{"resource","vhost","name","key"};
    if (!subscribe) allowed<<"confirm";
    if (subscribe) {
        allowed<<"offset"<<"count"<<"seconds";
        const auto value=request.value("offset");
        const auto offset=value.isUndefined()?QString("next"):text(request,"offset",32);
        static const QRegularExpression streamOffset(R"(\A(first|last|next|offset=(0|[1-9][0-9]{0,18}))\z)");
        bool valid=false;
        if (offset.startsWith("offset=")) offset.mid(7).toLongLong(&valid);
        if (!streamOffset.match(offset).hasMatch() || (offset.startsWith("offset=") && !valid))
            fail("请输入 first、last、next 或 offset=序号。");
        out.streamOffset=offset.toLatin1();
        const auto count=request.value("count"), seconds=request.value("seconds");
        out.count=count.isUndefined()?10:count.toInt(-1);
        out.seconds=seconds.isUndefined()?5:seconds.toInt(-1);
        if (out.count<1 || out.count>25 || out.seconds<1 || out.seconds>60 ||
            (!count.isUndefined() && count.toDouble()!=out.count) ||
            (!seconds.isUndefined() && seconds.toDouble()!=out.seconds))
            fail("count 须为 1–25，seconds 须为 1–60，均使用整数。");
        out.key=text(request,"key",255,false);
        out.path="/api/queues/"+scope+"/"+pathPart(out.name);
    } else if (publish) {
        const auto confirm=text(request,"confirm",1024);
        allowed<<"payload"<<"payload_b64"<<"persistent";
        out.key=text(request,"key",255);
        if (confirm!=(out.name.isEmpty()?QString("amq.default"):out.name))
            fail("请在 confirm 中输入交换机名称，默认交换机使用 amq.default。");
        const auto plain=request.value("payload"), encoded=request.value("payload_b64");
        if (plain.isUndefined()==encoded.isUndefined() || (!plain.isUndefined() && !plain.isString()) ||
            (!encoded.isUndefined() && !encoded.isString())) fail("请输入 payload 或 payload_b64 字符串。");
        QByteArray payload;
        if (encoded.isString()) {
            const auto decoded=QByteArray::fromBase64Encoding(encoded.toString().toLatin1(),QByteArray::AbortOnBase64DecodingErrors);
            if (!decoded || QString::fromLatin1(decoded.decoded.toBase64())!=encoded.toString()) fail("payload_b64 必须是标准 Base64。");
            payload=decoded.decoded;
        } else payload=plain.toString().toUtf8();
        if (payload.size()>1024*1024) fail("RabbitMQ 消息不能超过 1 MiB。");
        if (request.contains("persistent") && !request.value("persistent").isBool()) fail("persistent 须为布尔值。");
        const auto mode=request.value("persistent").toBool(true)?2:1;
        out.path="/api/exchanges/"+scope+"/"+(out.name.isEmpty()?QByteArray("amq.default"):pathPart(out.name))+"/publish";
        out.body={{"routing_key",out.key},{"payload",QString::fromLatin1(payload.toBase64())},
            {"payload_encoding","base64"},{"properties",QJsonObject{{"delivery_mode",mode}}}};
    } else {
        allowed<<"count";
        if (text(request,"confirm",1024)!=out.name) fail("请在 confirm 中输入完整队列名称。");
        out.key=text(request,"key",255,false);
        const auto count=request.value("count");
        const auto maximum=count.isUndefined()?10:count.toInt(-1);
        if (maximum<1 || maximum>25 || (!count.isUndefined() && count.toDouble()!=maximum))
            fail("count 须为 1–25 的整数。");
        // Local row/cell bounds also constrain bytes requested from Management.
        const auto payloadLimit=qMax(1,qMin(limits.maxCellBytes,128*1024));
        out.path="/api/queues/"+scope+"/"+pathPart(out.name)+"/get";
        out.body={{"count",qMin(maximum,limits.maxRows)},{"encoding","base64"},{"ackmode","ack_requeue_true"},
            {"truncate",payloadLimit}};
    }
    for (auto it=request.constBegin();it!=request.constEnd();++it)
        if (!allowed.contains(it.key())) fail(quesail::trText(QStringLiteral("RabbitMQ 消息操作不支持参数 %1。")).arg(it.key()));
    return out;
}

QJsonObject serializeRabbitMqAmqpProperties(const RabbitMqAmqpProperties& props) {
    QJsonObject obj;
    if (!props.contentType.trimmed().isEmpty())
        obj.insert(QStringLiteral("content_type"), props.contentType.trimmed());
    if (!props.contentEncoding.trimmed().isEmpty())
        obj.insert(QStringLiteral("content_encoding"), props.contentEncoding.trimmed());
    obj.insert(QStringLiteral("delivery_mode"), qBound(1, props.deliveryMode, 2));
    if (!props.expirationMs.trimmed().isEmpty())
        obj.insert(QStringLiteral("expiration"), props.expirationMs.trimmed());
    if (props.priority > 0)
        obj.insert(QStringLiteral("priority"), qBound(0, props.priority, 9));
    if (!props.correlationId.trimmed().isEmpty())
        obj.insert(QStringLiteral("correlation_id"), props.correlationId.trimmed());
    if (!props.replyTo.trimmed().isEmpty())
        obj.insert(QStringLiteral("reply_to"), props.replyTo.trimmed());
    if (!props.messageId.trimmed().isEmpty())
        obj.insert(QStringLiteral("message_id"), props.messageId.trimmed());
    if (!props.headers.isEmpty())
        obj.insert(QStringLiteral("headers"), props.headers);
    return obj;
}

RabbitMqAmqpProperties parseRabbitMqAmqpProperties(const QJsonObject& obj) {
    RabbitMqAmqpProperties props;
    props.contentType = obj.value(QStringLiteral("content_type")).toString().trimmed();
    props.contentEncoding = obj.value(QStringLiteral("content_encoding")).toString().trimmed();
    props.deliveryMode = qBound(1, obj.value(QStringLiteral("delivery_mode")).toInt(1), 2);
    props.expirationMs = obj.value(QStringLiteral("expiration")).toString().trimmed();
    props.priority = qBound(0, obj.value(QStringLiteral("priority")).toInt(0), 9);
    props.correlationId = obj.value(QStringLiteral("correlation_id")).toString().trimmed();
    props.replyTo = obj.value(QStringLiteral("reply_to")).toString().trimmed();
    props.messageId = obj.value(QStringLiteral("message_id")).toString().trimmed();
    props.headers = obj.value(QStringLiteral("headers")).toObject();
    return props;
}

}
