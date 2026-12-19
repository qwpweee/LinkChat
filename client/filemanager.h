#pragma once

#include <QHash>
#include <QList>
#include <QObject>
#include <QString>
#include <QThread>

class Connection;
class QCryptographicHash;
class QFile;
class QNetworkAccessManager;
class QNetworkReply;

// 在后台线程里计算文件的 SHA-256（大文件要算好几秒，放在界面线程会卡住）
class HashThread : public QThread
{
    Q_OBJECT

public:
    HashThread(const QString &path, QObject *parent = nullptr);
    QString path;
    QString hash;     // 结果：64 位小写十六进制
    qint64 size;
    bool ok;

protected:
    void run() override;
};

// 文件的发送和下载。
//
// 发送：算哈希 -> 问服务器有没有（秒传）-> 没有就上传 -> 发文件消息（send_msg）
// 下载：下载到“文件保存位置”（可以在主界面左上角“文件位置”里更改），保留原文件名，
//       重名时加 (1)、(2)；下载完校验哈希，并记下 哈希 -> 路径，以后再点就不用下载了
// 发送一次只传一个文件，其余的排队；下载可以同时进行多个。
class FileManager : public QObject
{
    Q_OBJECT

public:
    explicit FileManager(Connection *connection, QObject *parent = nullptr);

    static const qint64 MaxFileSize = 1024LL * 1024 * 1024;  // 和服务器一样，最大 1GB

    void sendFile(const QString &to, const QString &path);   // 加入发送队列
    void fetch(const QString &hash, const QString &name);    // 下载到保存位置（已有则直接 fileReady）
    // 本地已有的文件路径（自己发过的原文件，或下载过的缓存），没有返回空
    QString cachedPath(const QString &hash, const QString &name) const;

    // 文件保存位置：用户选过就用选的，否则是默认目录
    static QString storageDir();
    static QString defaultStorageDir();
    static void setStorageDir(const QString &dir);   // 传空字符串 = 恢复默认
    // dir 里一个不重名的文件路径：a.jpg 已存在就用 a (1).jpg …（也会去掉文件名里不允许的字符）
    static QString freeName(const QString &dir, const QString &name);

    static bool isVideo(const QString &name);
    static bool isAudio(const QString &name);
    static QString sizeText(qint64 bytes);   // 1536000 -> "1.5 MB"

signals:
    void status(const QString &text);        // 进度提示，显示在输入框下面
    void sendFailed(const QString &reason);
    void fileReady(const QString &hash, const QString &path);   // 下载完成（或本来就在缓存里）
    void downloadFailed(const QString &hash, const QString &reason);

private slots:
    void onHashed();
    void onClaimFinished();
    void onUploadProgress(qint64 sent, qint64 total);
    void onUploadFinished();
    void onDownloadReadyRead();
    void onDownloadProgress(qint64 received, qint64 total);
    void onDownloadFinished();

private:
    // 排队等待发送的文件
    struct Outgoing {
        QString to;
        QString path;
        QString name;
        QString hash;
        qint64 size;
    };
    // 正在下载的文件
    struct Download {
        QString hash;
        QString name;
        QFile *file;                // 先写到 哈希.part，完成后改成原文件名
        QString dir;                // 保存到哪个目录（开始下载时的保存位置）
        QCryptographicHash *sha;    // 边下载边算哈希，最后核对
    };

    void startNext();                       // 发送队列里的下一个文件
    void upload();
    void sendMessage();
    void finishSend(const QString &error);  // 当前文件发送结束（error 为空表示成功）
    QString oldCacheFile(const QString &hash, const QString &name) const;  // 旧版本的缓存文件名

    Connection *connection;
    QNetworkAccessManager *network;
    QList<Outgoing> queue;       // 第一个是正在发送的
    bool sending;
    QHash<QNetworkReply *, Download> downloads;
    QHash<QString, QString> sentFiles;   // 这次登录发过的文件：哈希 -> 本地原文件路径
};
