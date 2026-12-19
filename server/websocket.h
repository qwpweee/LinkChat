#pragma once

// 最简单的 WebSocket（RFC 6455）实现，给网页端用。
// 文本消息：JSON 命令（和电脑客户端一样）
// 二进制消息：视频通话的音视频，第 1 个字节是类型（2 视频 JPEG，3 音频 PCM），后面是数据
//
// 浏览器不能直接用 TCP，只能用 WebSocket：
// 1. 浏览器先发一个 HTTP 请求，带 "Upgrade: websocket" 和 Sec-WebSocket-Key
// 2. 服务器回 "101 Switching Protocols"（握手），之后这条 TCP 连接就按 WebSocket 帧收发
// 3. 每一帧：2 字节头（结束标志、类型、长度）+ 扩展长度 + 4 字节掩码（浏览器发来的才有）+ 数据

#include <QByteArray>
#include <QString>

namespace WebSocket {

// 解析出来的 HTTP 请求
struct Request {
    QString method;   // GET、PUT、POST
    QString path;     // /、/index.html、/ws、/upload、/file/哈希（不含 ? 后面的部分）
    QString query;    // ? 后面的参数，例如 t=令牌&name=文件名
    QByteArray key;   // Sec-WebSocket-Key
    bool upgrade;     // 是否请求升级为 WebSocket
    qint64 contentLength;  // 请求体长度（上传文件用），没有时为 -1
    QByteArray range;      // Range 头（断点 / 拖动进度条），例如 bytes=1000-
    bool expectContinue;   // 客户端要求先回 100 Continue 再发请求体
};

// header 是完整的 HTTP 请求头（到 "\r\n\r\n" 为止）
bool parseRequest(const QByteArray &header, Request &request);
// 握手回复
QByteArray handshakeResponse(const QByteArray &key);

// 服务器发给浏览器的帧（不加掩码）
QByteArray textFrame(const QByteArray &utf8);
QByteArray binaryFrame(const QByteArray &data);
QByteArray pongFrame(const QByteArray &payload);
QByteArray closeFrame();

// 拆帧：先 append() 收到的数据，再反复 next() 取出完整的消息
class Decoder
{
public:
    enum Result {
        NeedMore,  // 数据还不够一帧
        Text,      // 收到一条文本消息
        Binary,    // 收到一条二进制消息（音视频）
        Ping,      // 浏览器发来 ping，要回 pong
        Close,     // 浏览器要关闭连接
        Bad        // 格式错误，或者消息太大
    };

    Decoder();
    void append(const QByteArray &data);
    Result next(QByteArray &payload);

private:
    QByteArray buffer;
    QByteArray fragments;   // 一条消息分成多帧发送时，先拼在这里
    bool inFragment;
    bool fragmentBinary;    // 正在拼的是二进制消息
};

} // namespace WebSocket
