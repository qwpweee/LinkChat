#pragma once

#include "protocol.h"

#include <QJsonObject>
#include <QObject>
#include <QList>
#include <QSslError>
#include <QSslSocket>
#include <QUrl>
#include <QUrlQuery>
#include <QTimer>

// 客户端和服务器之间的 TLS 加密连接。登录窗口、主窗口、视频窗口共用这一个连接。
// 负责打包发送、拆包接收，收到的数据通过信号交给界面处理。
//
// 使用 QSslSocket：连接时先做 TLS 握手并检查服务器证书（是否由受信任的机构签发、
// 是否过期、域名是否匹配），检查通过才发出 connected 信号。之后收发的数据都是加密的。
class Connection : public QObject
{
    Q_OBJECT

public:
    explicit Connection(QObject *parent = nullptr);
    ~Connection();

    void connectToServer(const QString &host, quint16 port);
    void close();
    void closeGracefully();   // 先把还没发出去的数据发完再断开（退出登录时用）
    bool isConnected() const;
    QString host() const;
    quint16 port() const;

    // 发送 JSON 控制消息
    void send(const QJsonObject &obj);
    // 发送音视频；发送缓冲积压超过 maxBacklog 字节时丢弃这一包，返回 false
    bool sendMedia(Protocol::Type type, const QByteArray &data, qint64 maxBacklog);

    // 文件的上传下载走服务器的网页端口（HTTPS）。登录成功时服务器会发来令牌和端口。
    // 例如 fileUrl("/file/哈希") -> https://域名:5051/file/哈希?t=令牌
    QUrl fileUrl(const QString &path, const QUrlQuery &extra = QUrlQuery()) const;

signals:
    void connected();
    void disconnected(const QString &reason);
    void message(const QJsonObject &obj);   // 收到 JSON 消息
    void videoReceived(const QByteArray &jpeg);
    void audioReceived(const QByteArray &pcm);

private slots:
    void onConnected();     // TLS 握手完成
    void onSslErrors(const QList<QSslError> &errors);
    void onReadyRead();
    void onDisconnected();
    void onError(QAbstractSocket::SocketError error);
    void onTimeout();

private:
    void fail(const QString &reason);

    QSslSocket socket;
    Protocol::Reader reader;
    QTimer timeout;
    QString hostName;
    quint16 portNumber;
    bool active;          // 正在连接或已连接
    QString serverError;  // 服务器断开前发来的错误原因
    QString sslError;     // 证书检查失败的原因
    QString fileToken;    // 文件令牌（登录成功时服务器发来）
    int filePort;         // 文件端口
};
