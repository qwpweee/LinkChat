#include "chatserver.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRandomGenerator>
#include <QSslSocket>
#include <QTcpSocket>
#include <QUrl>
#include <QUrlQuery>

#include <cstdio>

static const qint64 MaxMediaBacklog = 256 * 1024; // 对方积压超过这个量就丢弃音视频，避免延迟越积越大
static const qint64 LoginTimeout = 120 * 1000;    // 连上后 2 分钟内必须登录
static const int MaxHttpHeader = 8 * 1024;
static const qint64 MaxFileSize = 1024LL * 1024 * 1024; // 单个文件最大 1GB
static const qint64 TransferTimeout = 60 * 1000;      // 文件传输 1 分钟没有动静就断开
static const qint64 DownloadChunk = 64 * 1024;        // 发文件时每次读 64KB
static const qint64 DownloadBacklog = 512 * 1024;     // 发送缓冲区超过 512KB 就先等一等

static void log(const QString &text)
{
    QString line = QDateTime::currentDateTime().toString("yyyy-MM-dd hh:mm:ss") + "  " + text;
    std::printf("%s\n", line.toLocal8Bit().constData());
    std::fflush(stdout);
}

// 文件名只保留最后一段（去掉路径），去掉控制字符，最长 200 个字
static QString cleanName(const QString &raw)
{
    QString name = raw;
    int slash = qMax(name.lastIndexOf('/'), name.lastIndexOf('\\'));
    if (slash >= 0)
        name = name.mid(slash + 1);
    QString result;
    for (int i = 0; i < name.size(); ++i) {
        if (name[i].unicode() >= 32)
            result.append(name[i]);
    }
    result = result.trimmed().left(200);
    return result.isEmpty() ? QString("未命名文件") : result;
}

// 根据扩展名告诉浏览器文件类型，浏览器才知道能不能直接播放
static QByteArray mimeOf(const QString &name)
{
    QString ext = QFileInfo(name).suffix().toLower();
    if (ext == "mp4" || ext == "m4v") return "video/mp4";
    if (ext == "webm") return "video/webm";
    if (ext == "mkv") return "video/x-matroska";
    if (ext == "mov") return "video/quicktime";
    if (ext == "avi") return "video/x-msvideo";
    if (ext == "mp3") return "audio/mpeg";
    if (ext == "m4a" || ext == "aac") return "audio/mp4";
    if (ext == "wav") return "audio/wav";
    if (ext == "ogg" || ext == "oga") return "audio/ogg";
    if (ext == "flac") return "audio/flac";
    if (ext == "jpg" || ext == "jpeg") return "image/jpeg";
    if (ext == "png") return "image/png";
    if (ext == "gif") return "image/gif";
    if (ext == "txt") return "text/plain; charset=utf-8";
    if (ext == "pdf") return "application/pdf";
    return "application/octet-stream";
}

// 例如 1536000 -> "1.5 MB"
static QString sizeText(qint64 bytes)
{
    if (bytes < 1024)
        return QString::number(bytes) + " B";
    if (bytes < 1024 * 1024)
        return QString::number(bytes / 1024.0, 'f', 1) + " KB";
    if (bytes < 1024LL * 1024 * 1024)
        return QString::number(bytes / 1024.0 / 1024.0, 'f', 1) + " MB";
    return QString::number(bytes / 1024.0 / 1024.0 / 1024.0, 'f', 2) + " GB";
}

ChatServer::ChatServer(Database *database, FileStore *files, QObject *parent)
    : QObject(parent), db(database), store(files)
{
    connect(&server, &QTcpServer::newConnection, this, &ChatServer::onNewConnection);
    connect(&webServer, &QTcpServer::newConnection, this, &ChatServer::onNewWebConnection);
    connect(&idleTimer, &QTimer::timeout, this, &ChatServer::checkIdle);
    idleTimer.start(10000);
}

void ChatServer::setTls(const QSslConfiguration &configuration)
{
    server.setTls(configuration);
    webServer.setTls(configuration);
}

bool ChatServer::listen(quint16 port, quint16 webPort)
{
    if (!server.listen(QHostAddress::Any, port))
        return false;
    if (!webServer.listen(QHostAddress::Any, webPort)) {
        server.close();
        return false;
    }
    return true;
}

QString ChatServer::errorString() const
{
    return server.isListening() ? webServer.errorString() : server.errorString();
}

// ---------------------------------------------------------------- 连接管理

ChatServer::Session *ChatServer::newSession(QTcpSocket *socket, bool web)
{
    socket->setSocketOption(QAbstractSocket::LowDelayOption, 1);

    Session *s = new Session;
    s->socket = socket;
    s->web = web;
    s->handshakeDone = false;
    s->address = socket->peerAddress().toString() + ":" + QString::number(socket->peerPort());
    s->connectedAt = QDateTime::currentMSecsSinceEpoch();
    s->ready = false;
    s->failedLogins = 0;
    s->call = Idle;
    s->peer = nullptr;
    s->transfer = NoTransfer;
    s->file = nullptr;
    s->sha = nullptr;
    s->remaining = 0;
    s->total = 0;
    s->lastActivity = s->connectedAt;
    clients.insert(socket, s);

    connect(socket, &QTcpSocket::readyRead, this, &ChatServer::onReadyRead);
    connect(socket, &QTcpSocket::disconnected, this, &ChatServer::onDisconnected);
    if (web) {
        // 下载文件时，发出去一块再读下一块，大文件也不会占满内存。
        // TLS 连接有两层缓冲（加密前 / 加密后），两个信号都要接
        connect(socket, &QTcpSocket::bytesWritten, this, &ChatServer::onBytesWritten);
        QSslSocket *ssl = qobject_cast<QSslSocket *>(socket);
        if (ssl)
            connect(ssl, &QSslSocket::encryptedBytesWritten, this, &ChatServer::onBytesWritten);
    }
    return s;
}

void ChatServer::onNewConnection()
{
    while (server.hasPendingConnections()) {
        Session *s = newSession(server.nextPendingConnection(), false);
        log("连接  " + s->address + "  电脑客户端");
    }
}

void ChatServer::onNewWebConnection()
{
    while (webServer.hasPendingConnections())
        newSession(webServer.nextPendingConnection(), true);
}

void ChatServer::onDisconnected()
{
    QTcpSocket *socket = qobject_cast<QTcpSocket *>(sender());
    Session *s = clients.value(socket);
    if (s)
        drop(s, "断开", false);
}

void ChatServer::checkIdle()
{
    qint64 now = QDateTime::currentMSecsSinceEpoch();
    QList<Session *> all = clients.values();
    for (int i = 0; i < all.size(); ++i) {
        Session *s = all[i];
        if (s->transfer != NoTransfer) {
            // 文件传输不需要登录（用令牌），但长时间没动静要断开
            if (now - s->lastActivity > TransferTimeout)
                drop(s, "文件传输超时", false);
        } else if (s->user.isEmpty() && now - s->connectedAt > LoginTimeout) {
            fail(s, "长时间未登录，连接已关闭");
        }
    }
}

void ChatServer::onBytesWritten()
{
    QTcpSocket *socket = qobject_cast<QTcpSocket *>(sender());
    Session *s = clients.value(socket);
    if (s && s->transfer == Downloading)
        pumpDownload(s);
}

void ChatServer::onReadyRead()
{
    QTcpSocket *socket = qobject_cast<QTcpSocket *>(sender());
    Session *s = clients.value(socket);
    if (!s)
        return;
    if (s->web)
        readWeb(s);
    else
        readDesktop(s);
}

// 电脑客户端：按 protocol.h 的格式拆包
void ChatServer::readDesktop(Session *s)
{
    s->reader.append(s->socket->readAll());
    while (true) {
        Protocol::Type type;
        QByteArray data;
        Protocol::Reader::Result result = s->reader.next(type, data);
        if (result == Protocol::Reader::NeedMore)
            return;
        if (result == Protocol::Reader::Bad) {
            fail(s, "数据格式错误");
            return;
        }

        if (type == Protocol::Json) {
            QJsonObject obj;
            if (!Protocol::parseJson(data, obj)) {
                fail(s, "数据格式错误");
                return;
            }
            if (!handle(s, obj))
                return; // 连接已被关闭，s 已删除
        } else {
            if (s->user.isEmpty()) {
                fail(s, "请先登录");
                return;
            }
            forwardMedia(s, type, data);
        }
    }
}

// 网页端：先收 HTTP 请求头；是 WebSocket 就握手，否则当作普通网页请求
void ChatServer::readWeb(Session *s)
{
    QByteArray data = s->socket->readAll();

    if (s->transfer == Uploading) {
        receiveUpload(s, data);   // 上传的文件内容
        return;
    }
    if (s->transfer == Downloading)
        return;                   // 下载时客户端不该再发数据，忽略

    if (!s->handshakeDone) {
        s->httpBuffer.append(data);
        int end = s->httpBuffer.indexOf("\r\n\r\n");
        if (end < 0) {
            if (s->httpBuffer.size() > MaxHttpHeader)
                drop(s, "HTTP 请求头过大", false);
            return;
        }
        QByteArray header = s->httpBuffer.left(end + 4);
        data = s->httpBuffer.mid(end + 4); // 握手后面可能紧跟着 WebSocket 数据
        s->httpBuffer.clear();

        WebSocket::Request request;
        if (!WebSocket::parseRequest(header, request)) {
            drop(s, "HTTP 请求格式错误", false);
            return;
        }
        if (!request.upgrade) {
            serveHttp(s, request, data);  // data：请求头后面已经收到的请求体（上传的文件开头）
            return;
        }
        s->socket->write(WebSocket::handshakeResponse(request.key));
        s->handshakeDone = true;
        log("连接  " + s->address + "  网页端");
    }

    s->wsDecoder.append(data);
    while (true) {
        QByteArray payload;
        WebSocket::Decoder::Result result = s->wsDecoder.next(payload);
        if (result == WebSocket::Decoder::NeedMore)
            return;
        if (result == WebSocket::Decoder::Bad) {
            drop(s, "WebSocket 数据错误", false);
            return;
        }
        if (result == WebSocket::Decoder::Close) {
            s->socket->write(WebSocket::closeFrame());
            drop(s, "网页关闭", true);
            return;
        }
        if (result == WebSocket::Decoder::Ping) {
            s->socket->write(WebSocket::pongFrame(payload));
            continue;
        }
        if (result == WebSocket::Decoder::Binary) {
            // 网页发来的音视频：第 1 字节是类型，后面是数据，和电脑客户端一样转发给通话对方
            if (s->user.isEmpty()) {
                fail(s, "请先登录");
                return;
            }
            int type = payload.isEmpty() ? 0 : quint8(payload[0]);
            if (type == Protocol::Video || type == Protocol::Audio)
                forwardMedia(s, Protocol::Type(type), payload.mid(1));
            continue;
        }

        QJsonObject obj;
        if (!Protocol::parseJson(payload, obj)) {
            fail(s, "数据格式错误");
            return;
        }
        if (!handle(s, obj))
            return;
    }
}

// 网页端口上的普通 HTTP 请求：聊天网页，以及文件的上传、秒传、下载
void ChatServer::serveHttp(Session *s, const WebSocket::Request &request, const QByteArray &body)
{
    QUrlQuery query(request.query);
    QString token = query.queryItemValue("t", QUrl::FullyDecoded);

    if (request.path == "/" || request.path == "/index.html") {
        if (request.method != "GET") {
            httpReply(s, "405 Method Not Allowed", "Method Not Allowed");
            return;
        }
        QFile file(":/web/index.html");
        QByteArray page;
        if (file.open(QIODevice::ReadOnly))
            page = file.readAll();
        httpReply(s, "200 OK", page, "text/html; charset=utf-8");
        return;
    }

    bool upload = request.path == "/upload";
    bool claim = request.path == "/claim";
    bool download = request.path.startsWith("/file/");
    if (!upload && !claim && !download) {
        httpReply(s, "404 Not Found", "Not Found");
        return;
    }
    if ((upload && request.method != "PUT") || (claim && request.method != "POST")
        || (download && request.method != "GET")) {
        httpReply(s, "405 Method Not Allowed", "Method Not Allowed");
        return;
    }
    QString user = tokenUser(token);
    if (user.isEmpty()) {
        httpReply(s, "401 Unauthorized", "请先登录");
        return;
    }

    if (upload) {
        startUpload(s, request, user, body);
    } else if (claim) {
        claimFile(s, user, query.queryItemValue("hash"), query.queryItemValue("size").toLongLong());
    } else {
        startDownload(s, request, user, request.path.mid(6));
    }
}

// 回复一个简单的 HTTP 响应，然后关闭连接
void ChatServer::httpReply(Session *s, const QByteArray &status, const QByteArray &body,
                           const QByteArray &type)
{
    QByteArray response = "HTTP/1.1 " + status + "\r\n"
                          "Content-Type: " + type + "\r\n"
                          "Content-Length: " + QByteArray::number(body.size()) + "\r\n"
                          "Cache-Control: no-cache\r\n"
                          "Connection: close\r\n\r\n" + body;
    s->socket->write(response);
    drop(s, "网页请求", true);
}

QString ChatServer::tokenUser(const QString &token)
{
    Session *owner = tokens.value(token);
    return owner ? owner->user : QString();
}

// ---------------------------------------------------------------- 文件上传
//
// 客户端：PUT /upload?t=令牌&name=文件名，请求体就是文件内容（Content-Length 必须有）
// 服务器：边收边写临时文件、边算 SHA-256；收完后按哈希保存（已有相同文件就不再保存），
//         回复 {"hash": "...", "size": 字节数}。之后客户端用 send_msg 发出文件消息。

void ChatServer::startUpload(Session *s, const WebSocket::Request &request, const QString &user,
                             const QByteArray &body)
{
    if (request.contentLength <= 0) {
        httpReply(s, "411 Length Required", "需要 Content-Length，且文件不能为空");
        return;
    }
    if (request.contentLength > MaxFileSize) {
        httpReply(s, "413 Payload Too Large", "文件太大，最大 1GB");
        return;
    }
    QFile *temp = store->beginUpload();
    if (!temp) {
        httpReply(s, "500 Internal Server Error", "服务器无法保存文件");
        return;
    }
    QUrlQuery query(request.query);
    s->transfer = Uploading;
    s->file = temp;
    s->sha = new QCryptographicHash(QCryptographicHash::Sha256);
    s->remaining = request.contentLength;
    s->total = request.contentLength;
    s->fileUser = user;
    s->fileName = cleanName(query.queryItemValue("name", QUrl::FullyDecoded));
    s->lastActivity = QDateTime::currentMSecsSinceEpoch();

    if (request.expectContinue)
        s->socket->write("HTTP/1.1 100 Continue\r\n\r\n");  // 告诉客户端：可以开始发文件了
    if (!body.isEmpty())
        receiveUpload(s, body);
}

void ChatServer::receiveUpload(Session *s, const QByteArray &data)
{
    s->lastActivity = QDateTime::currentMSecsSinceEpoch();
    QByteArray part = data.size() > s->remaining ? data.left(int(s->remaining)) : data;
    if (s->file->write(part) != part.size()) {
        closeTransfer(s);
        httpReply(s, "500 Internal Server Error", "服务器磁盘写入失败");
        return;
    }
    s->sha->addData(part);
    s->remaining -= part.size();
    if (s->remaining == 0)
        finishUpload(s);
}

void ChatServer::finishUpload(Session *s)
{
    QString hash = QString::fromLatin1(s->sha->result().toHex());
    QFile *temp = s->file;
    s->file = nullptr;
    closeTransfer(s);

    bool duplicate = false;
    bool ok = store->finishUpload(temp, hash, &duplicate);
    delete temp;
    if (!ok) {
        httpReply(s, "500 Internal Server Error", "服务器无法保存文件");
        return;
    }
    db->addFile(hash, s->total);
    db->grantFile(hash, s->fileUser);

    qint64 stored = 0;
    qint64 sent = 0;
    db->fileStats(&stored, &sent);
    log("上传  " + s->fileUser + "  " + s->fileName + "  " + sizeText(s->total)
        + (duplicate ? "  已有相同文件，没有重复保存" : "  新文件")
        + "  （文件共占用 " + sizeText(stored) + "）");

    QJsonObject reply;
    reply["hash"] = hash;
    reply["size"] = s->total;
    reply["duplicate"] = duplicate;
    httpReply(s, "200 OK", QJsonDocument(reply).toJson(QJsonDocument::Compact), "application/json");
}

// 秒传：客户端先在本地算出哈希，服务器已经有这个文件（大小也一样）就不用再上传
void ChatServer::claimFile(Session *s, const QString &user, const QString &hash, qint64 size)
{
    if (!FileStore::validHash(hash) || size <= 0 || db->fileSize(hash) != size || !store->exists(hash)) {
        httpReply(s, "404 Not Found", "{\"found\":false}", "application/json");
        return;
    }
    db->grantFile(hash, user);
    log("秒传  " + user + "  " + hash.left(12) + "…  " + sizeText(size) + "  服务器已有，不用上传");

    QJsonObject reply;
    reply["found"] = true;
    reply["hash"] = hash;
    reply["size"] = size;
    httpReply(s, "200 OK", QJsonDocument(reply).toJson(QJsonDocument::Compact), "application/json");
}

// ---------------------------------------------------------------- 文件下载
//
// GET /file/哈希?t=令牌&name=文件名[&dl=1]
// 支持 Range（只要一部分），浏览器播放视频拖动进度条时就是这样请求的。
// 文件分块发送：发送缓冲区有空间了（bytesWritten 信号）才读下一块。

void ChatServer::startDownload(Session *s, const WebSocket::Request &request, const QString &user,
                               const QString &hash)
{
    if (!FileStore::validHash(hash) || !db->canAccess(hash, user) || !store->exists(hash)) {
        httpReply(s, "404 Not Found", "文件不存在");
        return;
    }
    QFile *file = new QFile(store->pathOf(hash));
    if (!file->open(QIODevice::ReadOnly)) {
        delete file;
        httpReply(s, "404 Not Found", "文件不存在");
        return;
    }
    qint64 size = file->size();
    qint64 start = 0;
    qint64 end = size - 1;
    bool partial = false;

    // Range: bytes=开始-结束 / bytes=开始- / bytes=-最后多少字节（只支持一段）
    if (!request.range.isEmpty()) {
        QByteArray spec = request.range.trimmed();
        bool valid = spec.startsWith("bytes=") && !spec.contains(',');
        spec = spec.mid(6);
        int dash = spec.indexOf('-');
        valid = valid && dash >= 0;
        if (valid) {
            QByteArray a = spec.left(dash).trimmed();
            QByteArray b = spec.mid(dash + 1).trimmed();
            bool okA = true;
            bool okB = true;
            if (a.isEmpty()) {
                qint64 last = b.toLongLong(&okB);
                start = qMax(qint64(0), size - last);
                valid = okB && !b.isEmpty() && last > 0;
            } else {
                start = a.toLongLong(&okA);
                if (!b.isEmpty())
                    end = qMin(b.toLongLong(&okB), size - 1);
                valid = okA && okB;
            }
        }
        if (!valid || start < 0 || start >= size || start > end) {
            delete file;
            QByteArray response = "HTTP/1.1 416 Range Not Satisfiable\r\n"
                                  "Content-Range: bytes */" + QByteArray::number(size) + "\r\n"
                                  "Content-Length: 0\r\nConnection: close\r\n\r\n";
            s->socket->write(response);
            drop(s, "网页请求", true);
            return;
        }
        partial = true;
    }

    QUrlQuery query(request.query);
    QString name = cleanName(query.queryItemValue("name", QUrl::FullyDecoded));
    bool attachment = query.queryItemValue("dl") == "1";   // 1：浏览器弹出保存；否则直接播放
    qint64 length = size == 0 ? 0 : end - start + 1;

    QByteArray header = "HTTP/1.1 " + QByteArray(partial ? "206 Partial Content" : "200 OK") + "\r\n"
                        "Content-Type: " + mimeOf(name) + "\r\n"
                        "Content-Length: " + QByteArray::number(length) + "\r\n"
                        "Accept-Ranges: bytes\r\n";
    if (partial)
        header += "Content-Range: bytes " + QByteArray::number(start) + "-" + QByteArray::number(end)
                  + "/" + QByteArray::number(size) + "\r\n";
    header += "Content-Disposition: " + QByteArray(attachment ? "attachment" : "inline")
              + "; filename*=UTF-8''" + QUrl::toPercentEncoding(name) + "\r\n"
              "Cache-Control: private, max-age=86400\r\n"   // 按哈希存的文件内容不会变，可以缓存
              "Connection: close\r\n\r\n";

    file->seek(start);
    s->transfer = Downloading;
    s->file = file;
    s->remaining = length;
    s->total = length;
    s->fileUser = user;
    s->fileName = name;
    s->lastActivity = QDateTime::currentMSecsSinceEpoch();
    s->socket->write(header);
    pumpDownload(s);
}

void ChatServer::pumpDownload(Session *s)
{
    QSslSocket *ssl = qobject_cast<QSslSocket *>(s->socket);
    while (s->remaining > 0) {
        qint64 waiting = s->socket->bytesToWrite() + (ssl ? ssl->encryptedBytesToWrite() : 0);
        if (waiting >= DownloadBacklog)
            return;   // 等 bytesWritten 信号再继续
        QByteArray chunk = s->file->read(qMin(DownloadChunk, s->remaining));
        if (chunk.isEmpty()) {
            drop(s, "读取文件失败", false);
            return;
        }
        s->socket->write(chunk);
        s->remaining -= chunk.size();
        s->lastActivity = QDateTime::currentMSecsSinceEpoch();
    }
    closeTransfer(s);
    drop(s, "下载完成", true);   // 剩下的数据发完后关闭连接
}

void ChatServer::closeTransfer(Session *s)
{
    if (s->file) {
        if (s->transfer == Uploading)
            store->abortUpload(s->file);   // 没传完的上传，删掉临时文件
        else
            s->file->close();
        delete s->file;
        s->file = nullptr;
    }
    delete s->sha;
    s->sha = nullptr;
    s->transfer = NoTransfer;
}

void ChatServer::send(Session *s, const QJsonObject &obj)
{
    if (s->web)
        s->socket->write(WebSocket::textFrame(QJsonDocument(obj).toJson(QJsonDocument::Compact)));
    else
        s->socket->write(Protocol::pack(obj));
}

void ChatServer::fail(Session *s, const QString &reason)
{
    if (!s->web || s->handshakeDone) {
        QJsonObject obj;
        obj["cmd"] = "error";
        obj["text"] = reason;
        send(s, obj);
    }
    drop(s, reason, true);
}

// 清理一个连接：结束通话、必要时通知联系人下线、删除 Session
void ChatServer::drop(Session *s, const QString &reason, bool graceful)
{
    QTcpSocket *socket = s->socket;
    clients.remove(socket);
    closeTransfer(s);
    if (!s->token.isEmpty())
        tokens.remove(s->token);   // 令牌随连接失效
    endCall(s, "对方已断开");
    if (!s->user.isEmpty()) {
        users[s->user].removeOne(s);
        if (users[s->user].isEmpty())
            users.remove(s->user);
        // 这是该用户最后一个在线的设备，才算下线
        if (s->ready && !isOnline(s->user))
            notifyPresence(s->user, false);
    }
    if (!s->web || s->handshakeDone) // 普通网页请求不记日志
        log("离开  " + s->address + "  " + s->user + "  " + reason);
    delete s;

    socket->disconnect(this); // 不再接收这个 socket 的信号
    if (graceful) {
        // 先把剩下的数据发完再关闭
        connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
        socket->disconnectFromHost();
    } else {
        socket->abort();
        socket->deleteLater();
    }
}

QList<ChatServer::Session *> ChatServer::onlineSessions(const QString &user)
{
    QList<Session *> result;
    QList<Session *> all = users.value(user);
    for (int i = 0; i < all.size(); ++i) {
        if (all[i]->ready)
            result.append(all[i]);
    }
    return result;
}

bool ChatServer::isOnline(const QString &user)
{
    return !onlineSessions(user).isEmpty();
}

void ChatServer::sendToUser(const QString &user, const QJsonObject &obj)
{
    QList<Session *> list = onlineSessions(user);
    for (int i = 0; i < list.size(); ++i)
        send(list[i], obj);
}

void ChatServer::notifyPresence(const QString &user, bool online)
{
    QJsonObject obj;
    obj["cmd"] = "presence";
    obj["user"] = user;
    obj["online"] = online;

    QList<QPair<QString, QString> > list = db->contacts(user);
    for (int i = 0; i < list.size(); ++i)
        sendToUser(list[i].first, obj);
}

// ---------------------------------------------------------------- 命令分发

bool ChatServer::handle(Session *s, const QJsonObject &obj)
{
    QString cmd = obj["cmd"].toString();

    // 没登录时只能注册或登录
    if (s->user.isEmpty()) {
        if (cmd == "register") {
            doRegister(s, obj);
            return true;
        }
        if (cmd == "login")
            return doLogin(s, obj);
        fail(s, "请先登录");
        return false;
    }

    if (cmd == "logout") {
        // 退出登录：作废自动登录令牌，然后断开（断线不会作废，所以客户端能自动重连）
        if (!s->loginToken.isEmpty())
            db->deleteLoginToken(s->loginToken);
        drop(s, "退出登录", true);
        return false;
    }
    if (cmd == "sync")
        doSync(s);
    else if (!s->ready)
        ; // 还没 sync，忽略其他命令
    else if (cmd == "add_contact")
        doAddContact(s, obj);
    else if (cmd == "send_msg")
        doSendMessage(s, obj);
    else if (cmd == "history")
        doHistory(s, obj);
    else if (cmd == "call")
        doCall(s, obj);
    else if (cmd == "call_accept")
        doCallAccept(s);
    else if (cmd == "call_reject")
        doCallReject(s);
    else if (cmd == "call_end")
        endCall(s, s->call == Calling ? "对方已取消呼叫" : "对方已挂断");
    else if (cmd == "media_state")
        doMediaState(s, obj);
    else {
        fail(s, "未知命令：" + cmd);
        return false;
    }
    return true;
}

// ---------------------------------------------------------------- 注册和登录

void ChatServer::doRegister(Session *s, const QJsonObject &obj)
{
    QString user = obj["user"].toString();
    QString nick = obj["nick"].toString().simplified();
    QString password = obj["password"].toString();

    QString error;
    if (!Protocol::validUser(user))
        error = "用户名需为 3-20 位字母、数字或下划线";
    else if (nick.isEmpty() || nick.size() > 24)
        error = "昵称需为 1-24 个字";
    else if (password.size() < 6 || password.size() > 64)
        error = "密码需为 6-64 位";
    else
        error = db->registerUser(user, nick, password);

    QJsonObject reply;
    reply["cmd"] = "register_result";
    reply["ok"] = error.isEmpty();
    reply["error"] = error;
    send(s, reply);
    if (error.isEmpty())
        log("注册  " + user + "  " + nick);
}

// 两种登录方式：
//   密码：    {cmd:login, user, password, remember:true}  remember 为 true 时回复里带 loginToken
//   自动登录：{cmd:login, user, loginToken}              客户端保存的令牌，不用密码
bool ChatServer::doLogin(Session *s, const QJsonObject &obj)
{
    QString user = obj["user"].toString();
    QString password = obj["password"].toString();
    QString loginToken = obj["loginToken"].toString();
    bool byToken = !loginToken.isEmpty() && password.isEmpty();
    QString nick;

    bool ok = byToken ? db->checkLoginToken(user, loginToken, &nick)
                      : db->checkPassword(user, password, &nick);
    if (!ok) {
        s->failedLogins++;
        if (s->failedLogins >= 5) {
            fail(s, "密码错误次数过多，请稍后再试");
            return false;
        }
        QJsonObject reply;
        reply["cmd"] = "login_result";
        reply["ok"] = false;
        reply["expired"] = byToken;   // 令牌失效：客户端要回到登录窗口重新输密码
        reply["error"] = byToken ? "登录已过期，请重新输入密码" : "用户名或密码错误";
        send(s, reply);
        return true;
    }
    if (!byToken && obj["remember"].toBool())
        loginToken = db->createLoginToken(user);
    s->loginToken = loginToken;

    // 允许同一个账号在电脑和网页上同时登录
    s->user = user;
    s->nick = nick;
    users[user].append(s);

    // 文件令牌：上传下载文件时放在网址里证明身份（24 字节随机数，猜不到）
    QByteArray random;
    for (int i = 0; i < 24; ++i)
        random.append(char(QRandomGenerator::system()->bounded(256)));
    s->token = QString::fromLatin1(random.toHex());
    tokens.insert(s->token, s);

    QJsonObject reply;
    reply["cmd"] = "login_result";
    reply["ok"] = true;
    reply["user"] = user;
    reply["nick"] = nick;
    reply["token"] = s->token;
    reply["filePort"] = int(webServer.serverPort());  // 文件走网页端口（HTTPS）
    if (!loginToken.isEmpty())
        reply["loginToken"] = loginToken;             // 客户端保存起来，下次自动登录
    send(s, reply);
    log(QString("登录  ") + s->address + "  " + user + (s->web ? "  （网页）" : "  （电脑）")
        + (byToken ? "  自动登录" : ""));
    return true;
}

// 客户端界面准备好后发 sync：服务器发联系人列表和离线消息，然后才算上线
void ChatServer::doSync(Session *s)
{
    if (s->ready)
        return;
    bool wasOnline = isOnline(s->user);  // 是否已经在别的设备上在线
    s->ready = true;

    QJsonArray list;
    QList<QPair<QString, QString> > contacts = db->contacts(s->user);
    for (int i = 0; i < contacts.size(); ++i) {
        QJsonObject contact;
        contact["user"] = contacts[i].first;
        contact["nick"] = contacts[i].second;
        contact["online"] = isOnline(contacts[i].first);
        list.append(contact);
    }
    QJsonObject reply;
    reply["cmd"] = "contacts";
    reply["list"] = list;
    send(s, reply);

    QJsonArray pending = db->takePending(s->user);
    for (int i = 0; i < pending.size(); ++i) {
        QJsonObject msg;
        msg["cmd"] = "msg";
        msg["msg"] = pending[i];
        send(s, msg);
    }
    if (!wasOnline)
        notifyPresence(s->user, true);
}

// ---------------------------------------------------------------- 联系人和消息

void ChatServer::doAddContact(Session *s, const QJsonObject &obj)
{
    QString other = obj["user"].toString().trimmed();
    QString nick = db->nickOf(other);

    QString error;
    if (other == s->user)
        error = "不能添加自己";
    else if (nick.isEmpty())
        error = "用户 " + other + " 不存在";
    else if (db->isContact(s->user, other))
        error = "已经是联系人了";
    else if (!db->addContact(s->user, other))
        error = "添加失败";

    QJsonObject reply;
    reply["cmd"] = "add_contact_result";
    reply["ok"] = error.isEmpty();
    reply["error"] = error;
    if (!error.isEmpty()) {
        send(s, reply);
        return;
    }

    QJsonObject contact;
    contact["user"] = other;
    contact["nick"] = nick;
    contact["online"] = isOnline(other);
    reply["contact"] = contact;
    send(s, reply);

    // 我的其他设备也加上这个联系人
    QJsonObject mine;
    mine["cmd"] = "contact_added";
    mine["contact"] = contact;
    mine["by"] = s->user;
    QList<Session *> myDevices = onlineSessions(s->user);
    for (int i = 0; i < myDevices.size(); ++i) {
        if (myDevices[i] != s)
            send(myDevices[i], mine);
    }

    // 对方也自动加上我
    QJsonObject me;
    me["user"] = s->user;
    me["nick"] = s->nick;
    me["online"] = true;
    QJsonObject notice;
    notice["cmd"] = "contact_added";
    notice["contact"] = me;
    notice["by"] = s->user;
    sendToUser(other, notice);
}

// 文字消息：{cmd:send_msg, to, text}
// 文件消息：{cmd:send_msg, to, kind:"file", file:哈希, name:文件名}（文件要先上传或秒传）
void ChatServer::doSendMessage(Session *s, const QJsonObject &obj)
{
    QString to = obj["to"].toString();
    if (!db->isContact(s->user, to))
        return;

    QJsonObject message;
    if (obj["kind"].toString() == "file") {
        QString hash = obj["file"].toString();
        if (!FileStore::validHash(hash) || !db->canAccess(hash, s->user) || !store->exists(hash)) {
            QJsonObject reply;
            reply["cmd"] = "send_failed";
            reply["reason"] = "文件还没有上传成功，请重新发送";
            send(s, reply);
            return;
        }
        message = db->addFileMessage(s->user, to, hash, cleanName(obj["name"].toString()),
                                     db->fileSize(hash), isOnline(to));
    } else {
        QString text = obj["text"].toString().trimmed();
        if (text.isEmpty() || text.size() > 4000)
            return;
        message = db->addMessage(s->user, to, text, isOnline(to));
    }
    if (message.isEmpty())
        return;

    // 消息发给对方的所有设备，也发给我自己的所有设备（包括发送的这个），这样各端都同步
    QJsonObject packet;
    packet["cmd"] = "msg";
    packet["msg"] = message;
    sendToUser(s->user, packet);
    sendToUser(to, packet);
}

void ChatServer::doHistory(Session *s, const QJsonObject &obj)
{
    QString with = obj["with"].toString();
    if (!db->isContact(s->user, with))
        return;
    QJsonObject reply;
    reply["cmd"] = "history";
    reply["with"] = with;
    reply["messages"] = db->history(s->user, with, 200);
    send(s, reply);
}

// ---------------------------------------------------------------- 视频通话（电脑客户端和网页都支持，可以互相打）
//
// A 呼叫 B：  A -> call          服务器 -> B 的电脑客户端：incoming_call
// B 接听：    B -> call_accept   服务器 -> A：call_accepted，之后双方的 Video/Audio 包互相转发
// B 拒绝：    B -> call_reject   服务器 -> A：call_failed
// 任一方挂断：  -> call_end       服务器 -> 另一方：call_ended

ChatServer::Session *ChatServer::callPeer(Session *s)
{
    if (s->call == Idle || !s->peer)
        return nullptr;
    if (s->peer->peer == s && s->peer->call != Idle)
        return s->peer;
    return nullptr;
}

void ChatServer::doCall(Session *s, const QJsonObject &obj)
{
    QString to = obj["to"].toString();

    // 找对方最近登录的、空闲的设备（电脑或网页）
    Session *target = nullptr;
    bool busy = false;
    QList<Session *> devices = onlineSessions(to);
    for (int i = devices.size() - 1; i >= 0; --i) {
        if (devices[i]->call == Idle) {
            target = devices[i];
            break;
        }
        busy = true;
    }

    QString reason;
    if (s->call != Idle)
        reason = "你已经在通话中";
    else if (!db->isContact(s->user, to))
        reason = "对方不是你的联系人";
    else if (devices.isEmpty())
        reason = "对方不在线";
    else if (!target)
        reason = "对方正在通话中";

    if (!reason.isEmpty()) {
        QJsonObject reply;
        reply["cmd"] = "call_failed";
        reply["from"] = to;
        reply["reason"] = reason;
        send(s, reply);
        return;
    }

    s->call = Calling;
    s->peer = target;
    target->call = Ringing;
    target->peer = s;

    QJsonObject ring;
    ring["cmd"] = "incoming_call";
    ring["from"] = s->user;
    ring["nick"] = s->nick;
    send(target, ring);
    log("呼叫  " + s->user + " -> " + to);
}

void ChatServer::doCallAccept(Session *s)
{
    Session *caller = callPeer(s);
    if (s->call != Ringing || !caller)
        return;
    s->call = InCall;
    caller->call = InCall;

    QJsonObject reply;
    reply["cmd"] = "call_accepted";
    reply["from"] = s->user;
    send(caller, reply);
    log("通话  " + caller->user + " <-> " + s->user);
}

void ChatServer::doCallReject(Session *s)
{
    Session *caller = callPeer(s);
    if (s->call != Ringing || !caller)
        return;
    s->call = Idle;
    s->peer = nullptr;
    caller->call = Idle;
    caller->peer = nullptr;

    QJsonObject reply;
    reply["cmd"] = "call_failed";
    reply["from"] = s->user;
    reply["reason"] = "对方拒绝了通话";
    send(caller, reply);
}

void ChatServer::endCall(Session *s, const QString &reason)
{
    if (s->call == Idle)
        return;
    Session *other = callPeer(s);
    if (other) {
        other->call = Idle;
        other->peer = nullptr;
        QJsonObject notice;
        notice["cmd"] = "call_ended";
        notice["from"] = s->user;
        notice["reason"] = reason;
        send(other, notice);
    }
    s->call = Idle;
    s->peer = nullptr;
}

// 一方开关摄像头/麦克风时，告诉另一方
void ChatServer::doMediaState(Session *s, const QJsonObject &obj)
{
    Session *other = callPeer(s);
    if (s->call != InCall || !other)
        return;
    QJsonObject notice;
    notice["cmd"] = "peer_state";
    notice["video"] = obj["video"].toBool();
    notice["audio"] = obj["audio"].toBool();
    send(other, notice);
}

void ChatServer::forwardMedia(Session *s, Protocol::Type type, const QByteArray &data)
{
    Session *other = callPeer(s);
    if (s->call != InCall || !other)
        return;
    // 对方网络慢、数据积压时丢掉这一帧，宁可卡一下也不要延迟越来越大
    if (other->socket->bytesToWrite() > MaxMediaBacklog)
        return;
    if (other->web) {
        // 网页：一条二进制消息 = 1 字节类型 + 数据
        QByteArray message;
        message.append(char(type));
        message.append(data);
        other->socket->write(WebSocket::binaryFrame(message));
    } else {
        other->socket->write(Protocol::pack(type, data));
    }
}
