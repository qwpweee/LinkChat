#pragma once

#include "database.h"
#include "filestore.h"
#include "protocol.h"
#include "sslserver.h"
#include "websocket.h"

#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QSslConfiguration>
#include <QTimer>

class QCryptographicHash;
class QFile;
class QTcpSocket;

// 聊天服务器：负责登录注册、联系人、文字和文件消息、视频通话的呼叫和音视频转发。
//
// 同时监听两个端口：
//   port     电脑客户端（TCP，protocol.h 的格式）
//   webPort  网页端：浏览器打开 https://域名:webPort 拿到聊天网页，
//            网页再通过 WebSocket 连回同一个端口。
//            文件的上传下载也走这个端口（HTTPS），电脑客户端和网页都用：
//              PUT  /upload?t=令牌&name=文件名     上传，返回 {"hash":..., "size":...}
//              POST /claim?t=令牌&hash=..&size=..  秒传：服务器已有这个文件就不用再传
//              GET  /file/哈希?t=令牌[&name=..&dl=1]  下载 / 在线播放（支持 Range）
//            令牌 t 是登录成功时服务器发给客户端的，连接断开就失效。
// 同一个账号可以电脑和网页同时在线，消息会发到每一个在线的设备。
// 调用 setTls() 后两个端口都使用 TLS 加密（网页要用 https:// 打开）。
class ChatServer : public QObject
{
    Q_OBJECT

public:
    ChatServer(Database *database, FileStore *files, QObject *parent = nullptr);
    void setTls(const QSslConfiguration &configuration);  // 启用 TLS 加密
    bool listen(quint16 port, quint16 webPort);
    QString errorString() const;

private slots:
    void onNewConnection();      // 电脑客户端连上来
    void onNewWebConnection();   // 浏览器连上来
    void onReadyRead();          // 某个连接发来了数据
    void onDisconnected();       // 某个连接断开了
    void onBytesWritten();       // 网页端口：上一块数据发出去了，继续发文件的下一块
    void checkIdle();            // 定时检查：连上后 2 分钟还没登录的断开

private:
    // 通话状态
    enum CallState {
        Idle,     // 没在通话
        Calling,  // 我呼叫了别人，等对方接听
        Ringing,  // 别人呼叫我，等我接听
        InCall    // 通话中
    };

    // 网页端口上的 HTTP 文件传输
    enum Transfer {
        NoTransfer,
        Uploading,    // 正在接收上传的文件
        Downloading   // 正在发送文件
    };

    // 每个连接对应一个 Session（同一个用户在电脑和网页上登录就是两个 Session）
    struct Session {
        QTcpSocket *socket;
        bool web;                   // true：网页端（WebSocket）；false：电脑客户端
        bool handshakeDone;         // 网页端：WebSocket 握手是否完成
        QByteArray httpBuffer;      // 网页端：握手前收到的 HTTP 请求头
        WebSocket::Decoder wsDecoder;   // 网页端：拆 WebSocket 帧
        Protocol::Reader reader;        // 电脑客户端：拆包
        QString address;            // 客户端 IP:端口，用于日志
        qint64 connectedAt;         // 连接时间（毫秒）
        QString user;               // 登录后的用户名，没登录时为空
        QString nick;
        bool ready;                 // 登录后发过 sync，才算在线
        int failedLogins;
        CallState call;
        Session *peer;              // 通话对方的连接
        QString token;              // 登录后的文件令牌
        QString loginToken;         // 自动登录令牌（退出登录时作废）

        // 文件传输（只在网页端口的 HTTP 请求上使用）
        Transfer transfer;
        QFile *file;                // 上传时是临时文件，下载时是要发送的文件
        QCryptographicHash *sha;    // 上传时边收边算 SHA-256
        qint64 remaining;           // 还剩多少字节没收 / 没发
        qint64 total;
        QString fileUser;           // 谁在上传 / 下载
        QString fileName;
        qint64 lastActivity;        // 最后一次收发数据的时间，太久没动静就断开
    };

    Session *newSession(QTcpSocket *socket, bool web);
    void readDesktop(Session *s);
    void readWeb(Session *s);
    void serveHttp(Session *s, const WebSocket::Request &request, const QByteArray &body);
    void httpReply(Session *s, const QByteArray &status, const QByteArray &body,
                   const QByteArray &type = "text/plain; charset=utf-8");
    QString tokenUser(const QString &token);         // 令牌 -> 用户名，无效返回空
    void startUpload(Session *s, const WebSocket::Request &request, const QString &user,
                     const QByteArray &body);
    void receiveUpload(Session *s, const QByteArray &data);
    void finishUpload(Session *s);
    void claimFile(Session *s, const QString &user, const QString &hash, qint64 size);
    void startDownload(Session *s, const WebSocket::Request &request, const QString &user,
                       const QString &hash);
    void pumpDownload(Session *s);                   // 发文件的下一块
    void closeTransfer(Session *s);                  // 关闭文件，没传完的上传删掉

    // 处理一个 JSON 命令；如果在处理中断开了这个连接，返回 false
    bool handle(Session *s, const QJsonObject &obj);
    void doRegister(Session *s, const QJsonObject &obj);
    bool doLogin(Session *s, const QJsonObject &obj);
    void doSync(Session *s);
    void doAddContact(Session *s, const QJsonObject &obj);
    void doSendMessage(Session *s, const QJsonObject &obj);
    void doHistory(Session *s, const QJsonObject &obj);
    void doCall(Session *s, const QJsonObject &obj);
    void doCallAccept(Session *s);
    void doCallReject(Session *s);
    void doMediaState(Session *s, const QJsonObject &obj);
    void forwardMedia(Session *s, Protocol::Type type, const QByteArray &data);

    void endCall(Session *s, const QString &reason);
    Session *callPeer(Session *s);                // 找到通话对方的连接
    QList<Session *> onlineSessions(const QString &user); // 这个用户所有在线的连接
    bool isOnline(const QString &user);
    void sendToUser(const QString &user, const QJsonObject &obj); // 发到这个用户的每个设备
    void notifyPresence(const QString &user, bool online);        // 告诉联系人：上线/下线

    void send(Session *s, const QJsonObject &obj);
    void fail(Session *s, const QString &reason);  // 发送错误原因后断开
    void drop(Session *s, const QString &reason, bool graceful);

    Database *db;
    FileStore *store;
    SslServer server;        // 电脑客户端
    SslServer webServer;     // 网页端
    QTimer idleTimer;
    QHash<QTcpSocket *, Session *> clients;         // 所有连接
    QHash<QString, QList<Session *> > users;        // 已登录的用户 -> 他的所有连接
    QHash<QString, Session *> tokens;               // 文件令牌 -> 登录的连接
};
