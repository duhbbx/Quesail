#include "quesail/mq_ssh_advanced.hpp"
#include "quesail/i18n.hpp"

#include <QRegularExpression>
#include <cstring>

namespace quesail {

namespace {

constexpr qsizetype kMaxProtobufBytes = 4 * 1024 * 1024;
constexpr int kMaxProtobufNodes = 4096;
constexpr int kMaxProtobufDepthClamp = 16;

bool readVarint(const unsigned char *buf,
                qsizetype len,
                qsizetype &offset,
                quint64 &valueOut,
                QString &errOut) {
    const qsizetype startOffset = offset;
    quint64 result = 0;
    for (int i = 0; i < 10; ++i) {
        if (offset >= len) {
            errOut = QStringLiteral("Truncated varint at offset %1").arg(startOffset);
            return false;
        }
        const unsigned char byte = buf[offset++];
        if (i == 9 && (byte & 0xFEU) != 0U) {
            errOut = QStringLiteral("Malformed varint overflow (>64-bit) at offset %1").arg(startOffset);
            return false;
        }
        result |= static_cast<quint64>(byte & 0x7FU) << (i * 7);
        if ((byte & 0x80U) == 0U) {
            valueOut = result;
            return true;
        }
    }
    errOut = QStringLiteral("Malformed varint at offset %1").arg(startOffset);
    return false;
}

// Strict UTF-8 + printability check so binary nested messages aren't misread as strings.
bool isValidPrintableUtf8(const unsigned char *buf, qsizetype len) {
    if (len <= 0)
        return false;
    qsizetype i = 0;
    while (i < len) {
        const unsigned char b0 = buf[i];
        quint32 cp = 0;
        int seqLen = 0;
        if (b0 < 0x80U) {
            cp = b0;
            seqLen = 1;
        } else if ((b0 & 0xE0U) == 0xC0U) {
            if (b0 < 0xC2U)
                return false; // Overlong 2-byte sequence
            seqLen = 2;
            cp = b0 & 0x1FU;
        } else if ((b0 & 0xF0U) == 0xE0U) {
            seqLen = 3;
            cp = b0 & 0x0FU;
        } else if ((b0 & 0xF8U) == 0xF0U) {
            if (b0 > 0xF4U)
                return false;
            seqLen = 4;
            cp = b0 & 0x07U;
        } else {
            return false;
        }

        if (i + seqLen > len)
            return false;
        for (int j = 1; j < seqLen; ++j) {
            const unsigned char bj = buf[i + j];
            if ((bj & 0xC0U) != 0x80U)
                return false;
            cp = (cp << 6) | (bj & 0x3FU);
        }

        if (seqLen == 3 && cp < 0x800U)
            return false;
        if (seqLen == 4 && (cp < 0x10000U || cp > 0x10FFFFU))
            return false;
        if (cp >= 0xD800U && cp <= 0xDFFFU)
            return false;

        if (cp < 0x20U && cp != '\t' && cp != '\n' && cp != '\r')
            return false;
        if (cp == 0x7FU || (cp >= 0x80U && cp <= 0x9FU))
            return false;

        i += seqLen;
    }
    return true;
}

QString formatHexPreview(const unsigned char *buf, qsizetype len) {
    const qsizetype previewLen = qMin<qsizetype>(len, 32);
    const QByteArray slice(reinterpret_cast<const char *>(buf), static_cast<int>(previewLen));
    QString hex = QString::fromLatin1(slice.toHex(' '));
    if (len > previewLen)
        hex += QStringLiteral(" ...");
    return QStringLiteral("bytes[%1]: %2").arg(len).arg(hex);
}

bool decodeSlice(const unsigned char *buf,
                 qsizetype len,
                 int depth,
                 int maxDepth,
                 QVector<ProtobufFieldNode> &outNodes,
                 QString &errOut,
                 int &totalNodes) {
    qsizetype offset = 0;
    while (offset < len) {
        if (totalNodes >= kMaxProtobufNodes) {
            errOut = QStringLiteral("Decoded node limit (%1) exceeded").arg(kMaxProtobufNodes);
            return false;
        }

        const qsizetype fieldStart = offset;
        quint64 tag = 0;
        if (!readVarint(buf, len, offset, tag, errOut))
            return false;

        const quint64 fieldNum64 = tag >> 3;
        if (fieldNum64 == 0 || fieldNum64 > 536870911ULL) {
            errOut = QStringLiteral("Invalid protobuf field number %1 at offset %2")
                         .arg(fieldNum64)
                         .arg(fieldStart);
            return false;
        }

        ProtobufFieldNode node;
        node.fieldNumber = static_cast<int>(fieldNum64);
        node.wireType = static_cast<int>(tag & 0x07ULL);

        switch (node.wireType) {
        case 0: { // Varint
            quint64 val = 0;
            if (!readVarint(buf, len, offset, val, errOut))
                return false;
            node.wireTypeName = QStringLiteral("varint");
            node.decodedPreview = QString::number(val);
            break;
        }
        case 1: { // 64-bit
            if (len - offset < 8) {
                errOut = QStringLiteral("Truncated 64-bit field #%1 at offset %2")
                             .arg(node.fieldNumber)
                             .arg(offset);
                return false;
            }
            quint64 u64 = 0;
            for (int b = 0; b < 8; ++b)
                u64 |= static_cast<quint64>(buf[offset + b]) << (b * 8);
            offset += 8;
            node.wireTypeName = QStringLiteral("fixed64");
            node.decodedPreview = QStringLiteral("%1 (0x%2)")
                                      .arg(u64)
                                      .arg(u64, 16, 16, QLatin1Char('0'));
            break;
        }
        case 2: { // Length-delimited
            quint64 byteLen = 0;
            if (!readVarint(buf, len, offset, byteLen, errOut))
                return false;
            if (byteLen > static_cast<quint64>(len - offset)) {
                errOut = QStringLiteral("Truncated length-delimited field #%1 (declared %2 bytes, %3 available)")
                             .arg(node.fieldNumber)
                             .arg(byteLen)
                             .arg(len - offset);
                return false;
            }

            const qsizetype subLen = static_cast<qsizetype>(byteLen);
            const unsigned char *subPtr = buf + offset;
            offset += subLen;
            node.wireTypeName = QStringLiteral("length-delimited");

            if (subLen == 0) {
                node.decodedPreview = QStringLiteral("\"\"");
            } else if (isValidPrintableUtf8(subPtr, subLen)) {
                const QString text = QString::fromUtf8(reinterpret_cast<const char *>(subPtr),
                                                       static_cast<int>(subLen));
                node.decodedPreview = text.size() <= 512 ? text : (text.left(512) + QStringLiteral("..."));
            } else if (depth < maxDepth) {
                QVector<ProtobufFieldNode> nested;
                QString nestedErr;
                int nestedBudget = totalNodes + 1;
                if (decodeSlice(subPtr, subLen, depth + 1, maxDepth, nested, nestedErr, nestedBudget) &&
                    !nested.isEmpty()) {
                    totalNodes = nestedBudget - 1;
                    node.children = std::move(nested);
                    node.decodedPreview = QStringLiteral("<message: %1 fields>").arg(node.children.size());
                } else {
                    node.decodedPreview = formatHexPreview(subPtr, subLen);
                }
            } else {
                node.decodedPreview = formatHexPreview(subPtr, subLen);
            }
            break;
        }
        case 5: { // 32-bit
            if (len - offset < 4) {
                errOut = QStringLiteral("Truncated 32-bit field #%1 at offset %2")
                             .arg(node.fieldNumber)
                             .arg(offset);
                return false;
            }
            quint32 u32 = 0;
            for (int b = 0; b < 4; ++b)
                u32 |= static_cast<quint32>(buf[offset + b]) << (b * 8);
            offset += 4;
            node.wireTypeName = QStringLiteral("fixed32");
            node.decodedPreview = QStringLiteral("%1 (0x%2)")
                                      .arg(u32)
                                      .arg(u32, 8, 16, QLatin1Char('0'));
            break;
        }
        default:
            errOut = QStringLiteral("Unsupported or invalid wire type %1 for field #%2 at offset %3")
                         .arg(node.wireType)
                         .arg(node.fieldNumber)
                         .arg(fieldStart);
            return false;
        }

        ++totalNodes;
        outNodes.append(std::move(node));
    }
    return true;
}

bool isSafeShellIdentifier(const QString &value) {
    if (value.isEmpty() || value.size() > 256)
        return false;
    if (value.startsWith(QLatin1Char('-')))
        return false;
    static const QRegularExpression safeRe(QStringLiteral("^[A-Za-z0-9._:/@+-]+$"));
    return safeRe.match(value).hasMatch();
}

bool isSafeRemoteHost(const QString &host) {
    if (host.isEmpty() || host.size() > 255)
        return false;
    if (host.startsWith(QLatin1Char('-')))
        return false;
    static const QRegularExpression safeHostRe(QStringLiteral("^[A-Za-z0-9._:@-]+$"));
    return safeHostRe.match(host).hasMatch();
}

bool isSafeRemotePath(const QString &path) {
    if (path.isEmpty() || path.size() > 1024)
        return false;
    if (path.startsWith(QLatin1Char('-')))
        return false;
    static const QRegularExpression unsafePathRe(
        QStringLiteral("[\\x00-\\x1f\\x7f;&|`$()<>'\"\\\\*?\\[\\]{}~\\s]"));
    return !unsafePathRe.match(path).hasMatch();
}

} // namespace

QVector<ProtobufFieldNode> decodeProtobufWire(const QByteArray &data,
                                              int maxDepth,
                                              QString *error) {
    if (error)
        error->clear();

    if (data.isEmpty())
        return {};

    if (data.size() > kMaxProtobufBytes) {
        if (error)
            *error = QStringLiteral("Protobuf payload exceeds %1 bytes limit").arg(kMaxProtobufBytes);
        return {};
    }

    const int clampedDepth = qBound(0, maxDepth, kMaxProtobufDepthClamp);
    QVector<ProtobufFieldNode> nodes;
    QString err;
    int totalNodes = 0;

    const auto *raw = reinterpret_cast<const unsigned char *>(data.constData());
    if (!decodeSlice(raw, data.size(), 0, clampedDepth, nodes, err, totalNodes)) {
        if (error)
            *error = err;
        return {};
    }
    return nodes;
}

QString formatProtobufTree(const QVector<ProtobufFieldNode> &nodes, int indent) {
    QString out;
    const QString pad(qMax(0, indent), QLatin1Char(' '));
    for (const ProtobufFieldNode &node : nodes) {
        out += QStringLiteral("%1#%2 [%3]: %4\n")
                   .arg(pad)
                   .arg(node.fieldNumber)
                   .arg(node.wireTypeName, node.decodedPreview);
        if (!node.children.isEmpty())
            out += formatProtobufTree(node.children, indent + 2);
    }
    return out;
}

QString buildMqSafeResetCommand(MqBrokerKind broker,
                                const QString &topicOrQueue,
                                const QString &consumerGroup,
                                const QString &timestampOrOffset,
                                QString *warningOut) {
    const QString topic = topicOrQueue.trimmed();
    const QString group = consumerGroup.trimmed();
    const QString target = timestampOrOffset.trimmed();

    auto reject = [&](const QString &reason) -> QString {
        if (warningOut)
            *warningOut = reason;
        return {};
    };

    if (topic.isEmpty() || target.isEmpty())
        return reject(QStringLiteral("参数校验失败：Topic/Queue 与目标位点或时间不能为空。"));
    if (broker != MqBrokerKind::RabbitMq && group.isEmpty())
        return reject(QStringLiteral("参数校验失败：消费组（Consumer Group / Subscription）不能为空。"));

    if (!isSafeShellIdentifier(topic) ||
        (!group.isEmpty() && !isSafeShellIdentifier(group)) ||
        !isSafeShellIdentifier(target)) {
        return reject(QStringLiteral("安全校验失败：输入包含空白或潜在 Shell 元字符，已拒绝生成命令。仅允许字母、数字及 . _ : / @ + - 。"));
    }

    if (warningOut) {
        *warningOut = QStringLiteral(
            "高危操作确认提示：消费位点重置或死信队列（DLQ）操作将直接改变消费进度，可能导致消息重复投递或跳过未消费数据。"
            "请先确认目标集群与环境，并优先使用 dry-run / 列表巡检确认影响范围后再执行。");
    }

    const QString targetLower = target.toLower();
    static const QRegularExpression digitsRe(QStringLiteral("^\\d+$"));

    switch (broker) {
    case MqBrokerKind::Kafka: {
        QString resetFlag;
        if (targetLower == QLatin1String("earliest"))
            resetFlag = QStringLiteral("--to-earliest");
        else if (targetLower == QLatin1String("latest"))
            resetFlag = QStringLiteral("--to-latest");
        else if (digitsRe.match(target).hasMatch())
            resetFlag = QStringLiteral("--to-offset %1").arg(target);
        else
            resetFlag = QStringLiteral("--to-datetime %1").arg(target);

        return quesail::trText(QStringLiteral(
                   "kafka-consumer-groups.sh --bootstrap-server <broker:9092> "
                   "--group %1 --topic %2 --reset-offsets %3 --dry-run\n"
                   "# 核对预览输出无误后，将 --dry-run 替换为 --execute 执行"))
            .arg(group, topic, resetFlag);
    }
    case MqBrokerKind::RocketMq:
        return QStringLiteral(
                   "mqadmin resetOffsetByTime -n <namesrv:9876> -g %1 -t %2 -s %3")
            .arg(group, topic, target);
    case MqBrokerKind::RabbitMq: {
        const QString vhost = group.isEmpty() ? QStringLiteral("/") : group;
        return quesail::trText(QStringLiteral(
                   "# 先检查队列与死信堆积状态:\n"
                   "rabbitmqctl -p %1 list_queues name messages messages_ready messages_unacknowledged\n"
                   "# 按需从队列/DLQ 导出或重投目标消息（%3）:\n"
                   "rabbitmqadmin -V %1 get queue=%2 count=10 ackmode=ack_requeue_true"))
            .arg(vhost, topic, target);
    }
    case MqBrokerKind::Pulsar: {
        if (target.contains(QLatin1Char(':')) && !target.contains(QLatin1Char('T'))) {
            return QStringLiteral(
                       "pulsar-admin topics reset-cursor --subscription %1 --messageId %2 %3")
                .arg(group, target, topic);
        }
        return QStringLiteral(
                   "pulsar-admin topics reset-cursor --subscription %1 --time %2 %3")
            .arg(group, target, topic);
    }
    }
    return {};
}

QVector<SshCommandPreset> builtinSshCommandPalette() {
    return {
        {QStringLiteral("磁盘与存储"), QStringLiteral("文件系统容量检查"),
         QStringLiteral("df -hT"),
         QStringLiteral("查看各挂载点文件系统类型、总容量与可用空间")},
        {QStringLiteral("磁盘与存储"), QStringLiteral("目录占用 Top 20"),
         QStringLiteral("du -sh ./* 2>/dev/null | sort -rh | head -n 20"),
         QStringLiteral("统计当前目录下体积最大的前 20 个子目录或文件")},
        {QStringLiteral("网络与端口"), QStringLiteral("监听端口与连接统计"),
         QStringLiteral("ss -tulnp"),
         QStringLiteral("列出正在监听的 TCP/UDP 端口及关联进程信息")},
        {QStringLiteral("网络与端口"), QStringLiteral("TCP 状态分布"),
         QStringLiteral("ss -tan | awk 'NR>1 {++s[$1]} END {for (k in s) print k, s[k]}'"),
         QStringLiteral("按连接状态汇总 TIME_WAIT / ESTABLISHED 等数量")},
        {QStringLiteral("CPU 与进程"), QStringLiteral("CPU 负载快照"),
         QStringLiteral("top -b -n 1 | head -n 25"),
         QStringLiteral("以批处理模式输出当前 CPU 使用率与前排高负载进程")},
        {QStringLiteral("CPU 与进程"), QStringLiteral("内存占用 Top 20 进程"),
         QStringLiteral("ps aux --sort=-%mem | head -n 20"),
         QStringLiteral("按常驻内存占用降序排列前 20 个系统进程")},
        {QStringLiteral("内存与 I/O"), QStringLiteral("内存与 Swap 概览"),
         QStringLiteral("free -h"),
         QStringLiteral("查看物理内存、缓存（buff/cache）与 Swap 使用情况")},
        {QStringLiteral("系统日志"), QStringLiteral("最近错误级别系统日志"),
         QStringLiteral("journalctl -n 100 --no-pager -p err..emerg"),
         QStringLiteral("查看 systemd 最近 100 条 err 及以上严重级别的日志")},
        {QStringLiteral("容器诊断"), QStringLiteral("运行中容器端口与状态"),
         QStringLiteral("docker ps --format \"table {{.Names}}\\t{{.Status}}\\t{{.Ports}}\""),
         QStringLiteral("以紧凑表格展示容器名称、运行时长及端口映射")},
        {QStringLiteral("容器诊断"), QStringLiteral("容器实时资源消耗"),
         QStringLiteral("docker stats --no-stream"),
         QStringLiteral("采集一次所有运行中容器的 CPU、内存与网络 I/O 快照")},
        {QStringLiteral("数据库巡检"), QStringLiteral("PostgreSQL 存活与活跃会话"),
         QStringLiteral("pg_isready && psql -c \"SELECT state, count(*) FROM pg_stat_activity GROUP BY 1;\""),
         QStringLiteral("检查 PostgreSQL 端口就绪状态并汇总连接会话状态")},
        {QStringLiteral("数据库巡检"), QStringLiteral("MySQL 状态与进程列表"),
         QStringLiteral("mysqladmin status && mysql -e \"SHOW FULL PROCESSLIST;\""),
         QStringLiteral("检查 MySQL 运行线程、QPS 概览与当前执行语句")},
        {QStringLiteral("文件传输"), QStringLiteral("ZMODEM sz/rz 可用性检测"),
         QStringLiteral("which sz rz && sz --version"),
         QStringLiteral("检测远端主机是否安装 lrzsz 以支持 ZMODEM 终端直传")},
    };
}

QStringList buildServerTransferPlan(const QString &srcHost,
                                    const QString &srcPath,
                                    const QString &dstHost,
                                    const QString &dstPath,
                                    int port) {
    const QString sHost = srcHost.trimmed();
    const QString sPath = srcPath.trimmed();
    const QString dHost = dstHost.trimmed();
    const QString dPath = dstPath.trimmed();

    if (port < 1 || port > 65535)
        return {};
    if (!isSafeRemoteHost(sHost) || !isSafeRemoteHost(dHost))
        return {};
    if (!isSafeRemotePath(sPath) || !isSafeRemotePath(dPath))
        return {};

    return QStringList{
        QStringLiteral("scp"),
        QStringLiteral("-3"),
        QStringLiteral("-P"),
        QString::number(port),
        QStringLiteral("%1:%2").arg(sHost, sPath),
        QStringLiteral("%1:%2").arg(dHost, dPath)
    };
}

} // namespace quesail
