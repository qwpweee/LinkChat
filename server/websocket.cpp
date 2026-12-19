#include "websocket.h"

#include <QCryptographicHash>
#include <QList>
#include <QtEndian>

namespace WebSocket {

static const int MaxMessage = 64 * 1024;          // 文本消息最大 64KB
static const int MaxBinary = 256 * 1024 + 1;      // 音视频：1 字节类型 + 最大 256KB 数据

bool parseRequest(const QByteArray &header, Request &request)
{
    QList<QByteArray> lines = header.split('\n');
    if (lines.isEmpty())
        return false;

    // 第一行：GET /path HTTP/1.1
    QList<QByteArray> first = lines[0].trimmed().split(' ');
    if (first.size() != 3 || !first[2].startsWith("HTTP/1."))
        return false;
    request.method = QString::fromLatin1(first[0]);
    QByteArray target = first[1];
    int question = target.indexOf('?');
    request.path = QString::fromUtf8(question < 0 ? target : target.left(question));
    request.query = question < 0 ? QString() : QString::fromUtf8(target.mid(question + 1));
    request.key.clear();
    request.upgrade = false;
    request.contentLength = -1;
    request.range.clear();
    request.expectContinue = false;

    // 其余每行：名字: 值（名字不区分大小写）
    for (int i = 1; i < lines.size(); ++i) {
        QByteArray line = lines[i].trimmed();
        int colon = line.indexOf(':');
        if (colon <= 0)
            continue;
        QByteArray name = line.left(colon).trimmed().toLower();
        QByteArray value = line.mid(colon + 1).trimmed();
        if (name == "upgrade" && value.toLower() == "websocket")
            request.upgrade = true;
        else if (name == "sec-websocket-key")
            request.key = value;
        else if (name == "content-length") {
            bool ok = false;
            request.contentLength = value.toLongLong(&ok);
            if (!ok || request.contentLength < 0)
                return false;
        } else if (name == "range")
            request.range = value;
        else if (name == "expect" && value.toLower() == "100-continue")
            request.expectContinue = true;
    }
    if (request.upgrade && request.key.isEmpty())
        return false;
    return true;
}

QByteArray handshakeResponse(const QByteArray &key)
{
    // 规范规定：Accept = base64(sha1(key + 固定字符串))
    QByteArray accept = QCryptographicHash::hash(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11",
                                                 QCryptographicHash::Sha1).toBase64();
    return "HTTP/1.1 101 Switching Protocols\r\n"
           "Upgrade: websocket\r\n"
           "Connection: Upgrade\r\n"
           "Sec-WebSocket-Accept: " + accept + "\r\n\r\n";
}

// 组一帧：第 1 字节 = 0x80（最后一帧）| 类型；第 2 字节起是长度
static QByteArray frame(int opcode, const QByteArray &payload)
{
    QByteArray result;
    result.append(char(0x80 | opcode));
    int size = payload.size();
    if (size < 126) {
        result.append(char(size));
    } else if (size < 65536) {
        result.append(char(126));
        result.append(char((size >> 8) & 0xFF));
        result.append(char(size & 0xFF));
    } else {
        result.append(char(127));
        for (int i = 7; i >= 0; --i)
            result.append(char((quint64(size) >> (i * 8)) & 0xFF));
    }
    result.append(payload);
    return result;
}

QByteArray textFrame(const QByteArray &utf8)
{
    return frame(0x1, utf8);
}

QByteArray binaryFrame(const QByteArray &data)
{
    return frame(0x2, data);
}

QByteArray pongFrame(const QByteArray &payload)
{
    return frame(0xA, payload);
}

QByteArray closeFrame()
{
    return frame(0x8, QByteArray());
}

Decoder::Decoder() : inFragment(false), fragmentBinary(false)
{
}

void Decoder::append(const QByteArray &data)
{
    buffer.append(data);
}

Decoder::Result Decoder::next(QByteArray &payload)
{
    while (true) {
        if (buffer.size() < 2)
            return NeedMore;

        quint8 byte0 = quint8(buffer[0]);
        quint8 byte1 = quint8(buffer[1]);
        bool fin = (byte0 & 0x80) != 0;     // 是否是这条消息的最后一帧
        int opcode = byte0 & 0x0F;          // 1 文本，2 二进制，0 后续分片，8 关闭，9 ping，10 pong
        bool masked = (byte1 & 0x80) != 0;  // 浏览器发来的帧必须有掩码
        quint64 length = byte1 & 0x7F;
        int pos = 2;

        if (!masked)
            return Bad;
        if (length == 126) {
            if (buffer.size() < 4)
                return NeedMore;
            length = qFromBigEndian<quint16>(buffer.constData() + 2);
            pos = 4;
        } else if (length == 127) {
            if (buffer.size() < 10)
                return NeedMore;
            length = qFromBigEndian<quint64>(buffer.constData() + 2);
            pos = 10;
        }
        if (length > quint64(MaxBinary))
            return Bad;
        if (quint64(buffer.size()) < pos + 4 + length)
            return NeedMore;

        // 用 4 字节掩码还原数据
        QByteArray mask = buffer.mid(pos, 4);
        QByteArray data = buffer.mid(pos + 4, int(length));
        for (int i = 0; i < data.size(); ++i)
            data[i] = char(data[i] ^ mask[i % 4]);
        buffer.remove(0, pos + 4 + int(length));

        if (opcode == 0x8)
            return Close;
        if (opcode == 0x9) {
            payload = data;
            return Ping;
        }
        if (opcode == 0xA)
            continue; // pong，忽略

        if (opcode == 0x1 || opcode == 0x2) {   // 文本 / 二进制消息的第一帧
            bool binary = opcode == 0x2;
            if (inFragment || data.size() > (binary ? MaxBinary : MaxMessage))
                return Bad;
            if (fin) {
                payload = data;
                return binary ? Binary : Text;
            }
            fragments = data;
            inFragment = true;
            fragmentBinary = binary;
            continue;
        }
        if (opcode == 0x0) {          // 后续分片
            if (!inFragment)
                return Bad;
            fragments.append(data);
            if (fragments.size() > (fragmentBinary ? MaxBinary : MaxMessage))
                return Bad;
            if (fin) {
                payload = fragments;
                fragments.clear();
                inFragment = false;
                return fragmentBinary ? Binary : Text;
            }
            continue;
        }
        return Bad; // 不认识的类型
    }
}

} // namespace WebSocket
