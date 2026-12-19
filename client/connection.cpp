#include "connection.h"

Connection::Connection(QObject *parent)
    : QObject(parent), portNumber(0), active(false), filePort(0)
{
    timeout.setSingleShot(true);
    connect(&timeout, &QTimer::timeout, this, &Connection::onTimeout);
    // 注意：不用 connected 信号（那时只是 TCP 连上了），要等 encrypted（TLS 握手完成）
    connect(&socket, &QSslSocket::encrypted, this, &Connection::onConnected);
    connect(&socket, &QSslSocket::sslErrors, this, &Connection::onSslErrors);
    connect(&socket, &QTcpSocket::readyRead, this, &Connection::onReadyRead);
    connect(&socket, &QTcpSocket::disconnected, this, &Connection::onDisconnected);
    connect(&socket, &QTcpSocket::errorOccurred, this, &Connection::onError);
}

// 先主动关闭：否则成员 socket 析构时会发出 disconnected 信号，
// 而那时 Connection 已经析构了一半，再调用 onDisconnected 很危险
Connection::~Connection()
{
    close();
}

void Connection::connectToServer(const QString &host, quint16 port)
{
    close();
    fileToken.clear();
    filePort = 0;
    hostName = host;
    portNumber = port;
    active = true;
    serverError.clear();
    sslError.clear();
    if (!QSslSocket::supportsSsl()) {
        fail("本机缺少 TLS 加密支持，无法安全连接");
        return;
    }
    timeout.start(10000); // 10 秒连不上就算失败（包括 TLS 握手）
    // 连接并开始 TLS 握手；host 必须是证书上的域名，不能填 IP
    socket.connectToHostEncrypted(host, port);
}

void Connection::closeGracefully()
{
    active = false;   // 主动断开，不发 disconnected 信号
    timeout.stop();
    reader.clear();
    socket.flush();   // TLS：先把数据加密并交给系统发出去，否则可能还没发就断开了
    socket.disconnectFromHost();
}

void Connection::close()
{
    active = false; // 先置 false，abort() 触发的 disconnected 信号就不会再报错
    timeout.stop();
    reader.clear();
    socket.abort();
}

bool Connection::isConnected() const
{
    return socket.state() == QAbstractSocket::ConnectedState;
}

QString Connection::host() const
{
    return hostName;
}

quint16 Connection::port() const
{
    return portNumber;
}

void Connection::send(const QJsonObject &obj)
{
    if (isConnected())
        socket.write(Protocol::pack(obj));
}

bool Connection::sendMedia(Protocol::Type type, const QByteArray &data, qint64 maxBacklog)
{
    if (!isConnected() || socket.bytesToWrite() > maxBacklog)
        return false;
    socket.write(Protocol::pack(type, data));
    return true;
}

void Connection::onConnected()
{
    timeout.stop();
    socket.setSocketOption(QAbstractSocket::LowDelayOption, 1);
    emit connected();
}

QUrl Connection::fileUrl(const QString &path, const QUrlQuery &extra) const
{
    QUrlQuery query(extra);
    query.addQueryItem("t", fileToken);
    QUrl url;
    url.setScheme("https");
    url.setHost(hostName);
    url.setPort(filePort);
    url.setPath(path);
    url.setQuery(query);
    return url;
}

// 证书检查没通过。这里不调用 ignoreSslErrors()，所以握手会失败、连接会断开，
// 只是先把原因翻译成看得懂的中文，等 onError() 里显示。
void Connection::onSslErrors(const QList<QSslError> &errors)
{
    if (errors.isEmpty())
        return;
    QSslError::SslError code = errors.first().error();
    if (code == QSslError::HostNameMismatch)
        sslError = "证书与服务器地址不匹配：请填写证书上的域名，不要填 IP";
    else if (code == QSslError::CertificateExpired)
        sslError = "服务器证书已过期，请联系管理员续期";
    else if (code == QSslError::SelfSignedCertificate || code == QSslError::SelfSignedCertificateInChain
             || code == QSslError::UnableToGetLocalIssuerCertificate
             || code == QSslError::CertificateUntrusted)
        sslError = "服务器证书不受信任，可能不是真正的服务器";
    else
        sslError = "服务器证书有问题：" + errors.first().errorString();
}

void Connection::onReadyRead()
{
    reader.append(socket.readAll());
    while (active) {
        Protocol::Type type;
        QByteArray data;
        Protocol::Reader::Result result = reader.next(type, data);
        if (result == Protocol::Reader::NeedMore)
            return;
        if (result == Protocol::Reader::Bad) {
            fail("服务器数据异常");
            return;
        }

        if (type == Protocol::Json) {
            QJsonObject obj;
            if (!Protocol::parseJson(data, obj))
                continue;
            QString cmd = obj["cmd"].toString();
            if (cmd == "error") {
                serverError = obj["text"].toString(); // 服务器马上会断开，记下原因
                continue;
            }
            if (cmd == "login_result" && obj["ok"].toBool()) {
                fileToken = obj["token"].toString();   // 记下来，上传下载文件时用
                filePort = obj["filePort"].toInt();
            }
            emit message(obj);
        } else if (type == Protocol::Video) {
            emit videoReceived(data);
        } else if (type == Protocol::Audio) {
            emit audioReceived(data);
        }
    }
}

void Connection::onDisconnected()
{
    fail(serverError.isEmpty() ? QString("与服务器的连接已断开") : serverError);
}

void Connection::onError(QAbstractSocket::SocketError error)
{
    if (error == QAbstractSocket::RemoteHostClosedError)
        return; // 由 onDisconnected 处理
    if (!sslError.isEmpty())
        fail(sslError);
    else if (error == QAbstractSocket::SslHandshakeFailedError)
        fail("安全连接失败（服务器可能没有开启 TLS）：" + socket.errorString());
    else
        fail(socket.errorString());
}

void Connection::onTimeout()
{
    fail("连接服务器超时");
}

void Connection::fail(const QString &reason)
{
    if (!active)
        return; // 已经处理过了
    close();
    emit disconnected(reason);
}
