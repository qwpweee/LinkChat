#pragma once

#include <QSslConfiguration>
#include <QTcpServer>

// 支持 TLS 加密的 TCP 服务器。
//
// QTcpServer 收到新连接时会调用 incomingConnection()，默认创建普通的 QTcpSocket。
// 这里重写它：创建 QSslSocket，装上证书，开始 TLS 握手。
// 之后 readyRead 收到的、write() 发出的都是解密后的明文，聊天代码不用改。
//
// 没有调用 setTls() 时不加密（只用于本机测试）。
class SslServer : public QTcpServer
{
    Q_OBJECT

public:
    explicit SslServer(QObject *parent = nullptr);
    void setTls(const QSslConfiguration &configuration);
    bool tlsEnabled() const;

protected:
    void incomingConnection(qintptr socketDescriptor) override;

private:
    QSslConfiguration tls;
    bool encrypted;
};
