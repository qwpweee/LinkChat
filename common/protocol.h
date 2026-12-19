#pragma once

// 客户端和服务端共用的通信协议。
//
// 每个包 = 5 字节包头 + 正文
//   包头第 1 字节：类型（Json / Video / Audio）
//   包头后 4 字节：正文长度（大端）
//
// Json  包：控制消息，正文是 UTF-8 JSON 对象，必有 "cmd" 字段（登录、聊天、呼叫等）
// Video 包：一帧 JPEG 画面，只在通话中由服务器转发给通话对方
// Audio 包：一段 PCM 声音（48kHz 16 位单声道），只在通话中转发

#include <QByteArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QtEndian>

namespace Protocol {

enum Type { Json = 1, Video = 2, Audio = 3 };

const quint16 DefaultPort = 5050;
const quint32 MaxJson = 64 * 1024;
const quint32 MaxMedia = 256 * 1024;

// 用户名：3-20 位字母、数字或下划线；密码 6-64 位；昵称 1-24 字
inline bool validUser(const QString &user)
{
    static const QRegularExpression pattern(QStringLiteral("^[A-Za-z0-9_]{3,20}$"));
    return pattern.match(user).hasMatch();
}

// 打包：类型 + 长度 + 正文
inline QByteArray pack(Type type, const QByteArray &data)
{
    QByteArray packet(5, char(type));
    qToBigEndian<quint32>(quint32(data.size()), packet.data() + 1);
    return packet + data;
}

inline QByteArray pack(const QJsonObject &object)
{
    return pack(Json, QJsonDocument(object).toJson(QJsonDocument::Compact));
}

inline bool parseJson(const QByteArray &data, QJsonObject &object)
{
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(data, &error);
    if (error.error != QJsonParseError::NoError || !document.isObject())
        return false;
    object = document.object();
    return true;
}

// 拆包：TCP 可能把一个包分几次送达，也可能一次送来多个包，
// 先 append() 收到的数据，再反复调用 next() 取出完整的包。
class Reader
{
public:
    enum Result { NeedMore, Ready, Bad };

    void append(const QByteArray &data) { buffer.append(data); }
    void clear() { buffer.clear(); }

    Result next(Type &type, QByteArray &data)
    {
        if (buffer.size() < 5)
            return NeedMore;
        const int code = quint8(buffer[0]);
        const quint32 size = qFromBigEndian<quint32>(buffer.constData() + 1);
        if (code < Json || code > Audio || size > (code == Json ? MaxJson : MaxMedia))
            return Bad;
        if (quint32(buffer.size()) < 5 + size)
            return NeedMore;
        type = Type(code);
        data = buffer.mid(5, size);
        buffer.remove(0, 5 + size);
        return Ready;
    }

private:
    QByteArray buffer;
};

} // namespace Protocol
