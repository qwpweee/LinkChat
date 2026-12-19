#include "sslserver.h"

#include <QSslSocket>

SslServer::SslServer(QObject *parent)
    : QTcpServer(parent), encrypted(false)
{
}

void SslServer::setTls(const QSslConfiguration &configuration)
{
    tls = configuration;
    encrypted = true;
}

bool SslServer::tlsEnabled() const
{
    return encrypted;
}

void SslServer::incomingConnection(qintptr socketDescriptor)
{
    QSslSocket *socket = new QSslSocket(this);
    if (!socket->setSocketDescriptor(socketDescriptor)) {
        delete socket;
        return;
    }
    if (encrypted) {
        socket->setSslConfiguration(tls);  // 证书和私钥
        socket->startServerEncryption();   // 开始 TLS 握手；握手失败会自动断开
    }
    addPendingConnection(socket);          // 之后 nextPendingConnection() 就能拿到它
}
