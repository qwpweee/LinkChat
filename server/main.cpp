// LinkChat 服务器
//
// 用法：
//   LinkChatServer --cert 证书.pem --key 私钥.pem [--port 5050] [--web-port 5051] [--db linkchat.db]
//
//   --cert / --key   域名证书（fullchain.pem）和私钥（privkey.pem），启用 TLS 加密。
//                    用 systemd 的 LoadCredential 传入证书时可以不写，
//                    会自动读取 $CREDENTIALS_DIRECTORY/cert.pem 和 key.pem。
//   --port           电脑客户端端口，默认 5050
//   --web-port       网页版端口，默认 5051（浏览器打开 https://域名:5051）
//   --db             数据库文件，默认 linkchat.db
//   --files          文件存储目录（按哈希保存），默认在数据库旁边的 files 目录
//   --no-tls         不加密，只用于本机测试

#include "chatserver.h"
#include "database.h"
#include "filestore.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QSslCertificate>
#include <QSslKey>
#include <QSslSocket>

#include <cstdio>

// 读取证书和私钥，生成 TLS 配置。失败时返回 false 并写入 error。
static bool loadTls(const QString &certPath, const QString &keyPath,
                    QSslConfiguration &config, QString &error)
{
    if (!QSslSocket::supportsSsl()) {
        error = "当前系统的 Qt 不支持 TLS（缺少 OpenSSL）";
        return false;
    }

    // fullchain.pem 里有多张证书：域名证书 + 中间证书，全部发给客户端
    QList<QSslCertificate> chain = QSslCertificate::fromPath(certPath, QSsl::Pem);
    if (chain.isEmpty()) {
        error = "无法读取证书 " + certPath;
        return false;
    }

    QFile keyFile(keyPath);
    if (!keyFile.open(QIODevice::ReadOnly)) {
        error = "无法读取私钥 " + keyPath;
        return false;
    }
    QByteArray keyData = keyFile.readAll();
    // Let's Encrypt 新证书默认是 ECDSA 私钥，旧证书是 RSA，两种都试一下
    QSslKey key(keyData, QSsl::Ec, QSsl::Pem);
    if (key.isNull())
        key = QSslKey(keyData, QSsl::Rsa, QSsl::Pem);
    if (key.isNull()) {
        error = "私钥格式无法识别 " + keyPath;
        return false;
    }

    config = QSslConfiguration::defaultConfiguration();
    config.setLocalCertificateChain(chain);
    config.setPrivateKey(key);
    config.setProtocol(QSsl::TlsV1_2OrLater);          // 不允许老旧的不安全协议
    config.setPeerVerifyMode(QSslSocket::VerifyNone);  // 服务器不要求客户端出示证书

    QSslCertificate leaf = chain.first();
    std::printf("证书：%s，有效期至 %s\n",
                qPrintable(leaf.subjectInfo(QSslCertificate::CommonName).join(", ")),
                qPrintable(leaf.expiryDate().toLocalTime().toString("yyyy-MM-dd hh:mm")));
    return true;
}

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName("LinkChatServer");

    QCommandLineParser parser;
    parser.setApplicationDescription("LinkChat 聊天服务器");
    parser.addHelpOption();
    QCommandLineOption portOption("port", "电脑客户端端口（默认 5050）", "端口", "5050");
    QCommandLineOption webPortOption("web-port", "网页版端口（默认 5051）", "端口", "5051");
    QCommandLineOption dbOption("db", "数据库文件（默认 linkchat.db）", "文件", "linkchat.db");
    QCommandLineOption filesOption("files", "文件存储目录（默认在数据库旁边的 files 目录）", "目录");
    QCommandLineOption certOption("cert", "证书文件 fullchain.pem", "文件");
    QCommandLineOption keyOption("key", "私钥文件 privkey.pem", "文件");
    QCommandLineOption noTlsOption("no-tls", "不加密（只用于本机测试）");
    parser.addOption(portOption);
    parser.addOption(webPortOption);
    parser.addOption(dbOption);
    parser.addOption(filesOption);
    parser.addOption(certOption);
    parser.addOption(keyOption);
    parser.addOption(noTlsOption);
    parser.process(app);

    bool ok1 = false;
    bool ok2 = false;
    quint16 port = parser.value(portOption).toUShort(&ok1);
    quint16 webPort = parser.value(webPortOption).toUShort(&ok2);
    if (!ok1 || !ok2 || port == 0 || webPort == 0) {
        std::fprintf(stderr, "端口无效\n");
        return 2;
    }

    // 证书路径：命令行优先；否则看 systemd LoadCredential 传进来的目录
    QString certPath = parser.value(certOption);
    QString keyPath = parser.value(keyOption);
    QString credentials = qEnvironmentVariable("CREDENTIALS_DIRECTORY");
    if (certPath.isEmpty() && !credentials.isEmpty())
        certPath = credentials + "/cert.pem";
    if (keyPath.isEmpty() && !credentials.isEmpty())
        keyPath = credentials + "/key.pem";

    Database database;
    QString error;
    QString databasePath = parser.value(dbOption);
    if (!database.open(databasePath, &error)) {
        std::fprintf(stderr, "无法打开数据库 %s：%s\n", qPrintable(databasePath), qPrintable(error));
        return 1;
    }

    QString filesDir = parser.value(filesOption);
    if (filesDir.isEmpty())
        filesDir = QFileInfo(databasePath).absolutePath() + "/files";
    FileStore files;
    if (!files.open(filesDir, &error)) {
        std::fprintf(stderr, "%s\n", qPrintable(error));
        return 1;
    }
    qint64 stored = 0;
    qint64 sent = 0;
    database.fileStats(&stored, &sent);
    std::printf("文件目录：%s（已占用 %.1f MB，去重节省 %.1f MB）\n", qPrintable(filesDir),
                stored / 1048576.0, (sent > stored ? sent - stored : 0) / 1048576.0);

    ChatServer server(&database, &files);
    bool tls = !parser.isSet(noTlsOption);
    if (tls) {
        if (certPath.isEmpty() || keyPath.isEmpty()) {
            std::fprintf(stderr, "请用 --cert 和 --key 指定证书和私钥（本机测试可以加 --no-tls）\n");
            return 2;
        }
        QSslConfiguration config;
        if (!loadTls(certPath, keyPath, config, error)) {
            std::fprintf(stderr, "TLS 启用失败：%s\n", qPrintable(error));
            return 1;
        }
        server.setTls(config);
    }

    if (!server.listen(port, webPort)) {
        std::fprintf(stderr, "无法监听端口 %u / %u：%s\n", port, webPort, qPrintable(server.errorString()));
        return 1;
    }
    if (tls) {
        std::printf("LinkChat 服务器已启动（TLS 加密）：电脑客户端端口 %u，网页版 https://域名:%u ，数据库 %s\n",
                    port, webPort, qPrintable(databasePath));
    } else {
        std::printf("LinkChat 服务器已启动（未加密，仅限测试！）：电脑客户端端口 %u，网页版 http://本机IP:%u\n",
                    port, webPort);
    }
    std::fflush(stdout);
    return app.exec();
}
