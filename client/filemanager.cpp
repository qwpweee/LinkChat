#include "filemanager.h"

#include "connection.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSettings>
#include <QStandardPaths>
#include <QUrlQuery>

// ---------------------------------------------------------------- 计算哈希

HashThread::HashThread(const QString &filePath, QObject *parent)
    : QThread(parent), path(filePath), size(0), ok(false)
{
}

void HashThread::run()
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return;
    QCryptographicHash sha(QCryptographicHash::Sha256);
    if (!sha.addData(&file))   // 分块读完整个文件
        return;
    hash = QString::fromLatin1(sha.result().toHex());
    size = file.size();
    ok = true;
}

// ---------------------------------------------------------------- FileManager

FileManager::FileManager(Connection *conn, QObject *parent)
    : QObject(parent), connection(conn), network(new QNetworkAccessManager(this)), sending(false)
{
}

// ---------------------------------------------------------------- 文件保存位置
// 保存在 QSettings 里：fileDir = 用户选的目录；files/哈希 = 下载好的文件路径

QString FileManager::defaultStorageDir()
{
    // Windows 上是 C:/Users/用户名/AppData/Local/LinkChat/LinkChat/cache
    return QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/cache";
}

QString FileManager::storageDir()
{
    QSettings settings;
    QString dir = settings.value("fileDir").toString();
    return dir.isEmpty() ? defaultStorageDir() : dir;
}

void FileManager::setStorageDir(const QString &dir)
{
    QSettings settings;
    if (dir.isEmpty())
        settings.remove("fileDir");
    else
        settings.setValue("fileDir", QDir::cleanPath(dir));
}

// 本地已有的文件：自己发过的原文件 > 下载记录 > 旧版本缓存
QString FileManager::cachedPath(const QString &hash, const QString &name) const
{
    QString original = sentFiles.value(hash);
    if (!original.isEmpty() && QFileInfo(original).size() > 0)
        return original;
    QSettings settings;
    QString saved = settings.value("files/" + hash).toString();
    if (!saved.isEmpty() && QFile::exists(saved))
        return saved;
    QString old = oldCacheFile(hash, name);
    return QFile::exists(old) ? old : QString();
}

// 在 dir 里找一个不重名的文件名：a.mp4 已存在就用 a (1).mp4、a (2).mp4…
QString FileManager::freeName(const QString &dir, const QString &name)
{
    // 去掉 Windows 文件名里不允许的字符
    QString clean;
    for (int i = 0; i < name.size(); ++i) {
        QChar c = name[i];
        if (c.unicode() < 32 || QString("\\/:*?\"<>|").contains(c))
            clean += '_';
        else
            clean += c;
    }
    clean = clean.trimmed();
    while (clean.startsWith('.'))
        clean.remove(0, 1);
    if (clean.isEmpty())
        clean = "file";

    QFileInfo info(clean);
    QString base = info.completeBaseName();
    QString ext = info.suffix().isEmpty() ? QString() : "." + info.suffix();
    QString path = dir + "/" + clean;
    for (int n = 1; QFile::exists(path); ++n)
        path = dir + "/" + base + QString(" (%1)").arg(n) + ext;
    return path;
}

// 旧版本的缓存：默认目录里的 哈希.扩展名（升级前下载过的文件还能直接用）
QString FileManager::oldCacheFile(const QString &hash, const QString &name) const
{
    QString ext = QFileInfo(name).suffix().toLower();
    bool simple = ext.size() <= 10;
    for (int i = 0; i < ext.size(); ++i) {
        if (!ext[i].isLetterOrNumber() || ext[i].unicode() > 127)
            simple = false;
    }
    return defaultStorageDir() + "/" + hash + (simple && !ext.isEmpty() ? "." + ext : QString());
}

bool FileManager::isVideo(const QString &name)
{
    QString ext = QFileInfo(name).suffix().toLower();
    return ext == "mp4" || ext == "mkv" || ext == "avi" || ext == "mov" || ext == "webm"
           || ext == "flv" || ext == "wmv" || ext == "m4v" || ext == "ts" || ext == "3gp";
}

bool FileManager::isAudio(const QString &name)
{
    QString ext = QFileInfo(name).suffix().toLower();
    return ext == "mp3" || ext == "wav" || ext == "flac" || ext == "aac" || ext == "m4a"
           || ext == "ogg" || ext == "opus" || ext == "wma" || ext == "ape";
}

QString FileManager::sizeText(qint64 bytes)
{
    if (bytes < 1024)
        return QString::number(bytes) + " B";
    if (bytes < 1024 * 1024)
        return QString::number(bytes / 1024.0, 'f', 1) + " KB";
    if (bytes < 1024LL * 1024 * 1024)
        return QString::number(bytes / 1024.0 / 1024.0, 'f', 1) + " MB";
    return QString::number(bytes / 1024.0 / 1024.0 / 1024.0, 'f', 2) + " GB";
}

// ---------------------------------------------------------------- 发送文件

void FileManager::sendFile(const QString &to, const QString &path)
{
    QFileInfo info(path);
    if (!info.isFile()) {
        emit sendFailed("找不到文件 " + path);
        return;
    }
    if (info.size() == 0) {
        emit sendFailed("不能发送空文件");
        return;
    }
    if (info.size() > MaxFileSize) {
        emit sendFailed(info.fileName() + " 太大了，最大 1GB");
        return;
    }
    Outgoing item;
    item.to = to;
    item.path = path;
    item.name = info.fileName();
    item.size = 0;
    queue.append(item);
    if (!sending)
        startNext();
    else
        emit status(item.name + " 已加入发送队列");
}

// 第 1 步：后台计算哈希
void FileManager::startNext()
{
    if (queue.isEmpty()) {
        sending = false;
        return;
    }
    sending = true;
    emit status("正在准备 " + queue.first().name + "…");
    HashThread *thread = new HashThread(queue.first().path, this);
    connect(thread, &QThread::finished, this, &FileManager::onHashed);
    thread->start();
}

// 第 2 步：秒传——告诉服务器哈希和大小，服务器已经有就不用上传
void FileManager::onHashed()
{
    HashThread *thread = qobject_cast<HashThread *>(sender());
    thread->deleteLater();
    if (!thread->ok) {
        finishSend("读取文件失败");
        return;
    }
    Outgoing &item = queue.first();
    item.hash = thread->hash;
    item.size = thread->size;

    QUrlQuery query;
    query.addQueryItem("hash", item.hash);
    query.addQueryItem("size", QString::number(item.size));
    QNetworkRequest request(connection->fileUrl("/claim", query));
    request.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/octet-stream");
    QNetworkReply *reply = network->post(request, QByteArray());
    connect(reply, &QNetworkReply::finished, this, &FileManager::onClaimFinished);
}

void FileManager::onClaimFinished()
{
    QNetworkReply *reply = qobject_cast<QNetworkReply *>(sender());
    reply->deleteLater();
    int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (code == 200) {
        emit status(queue.first().name + " 服务器上已有，秒传完成");
        sendMessage();
    } else if (code == 404) {
        upload();    // 服务器没有，上传
    } else {
        finishSend("连接文件服务失败：" + reply->errorString());
    }
}

// 第 3 步：上传文件内容（QNetworkAccessManager 边读文件边发，不会一次读进内存）
void FileManager::upload()
{
    Outgoing &item = queue.first();
    QFile *file = new QFile(item.path);
    if (!file->open(QIODevice::ReadOnly)) {
        delete file;
        finishSend("读取文件失败");
        return;
    }
    QUrlQuery query;
    query.addQueryItem("name", item.name);
    QNetworkRequest request(connection->fileUrl("/upload", query));
    request.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/octet-stream");
    request.setHeader(QNetworkRequest::ContentLengthHeader, file->size());
    QNetworkReply *reply = network->put(request, file);
    file->setParent(reply);   // 上传结束、reply 删除时文件一起关闭删除
    connect(reply, &QNetworkReply::uploadProgress, this, &FileManager::onUploadProgress);
    connect(reply, &QNetworkReply::finished, this, &FileManager::onUploadFinished);
}

void FileManager::onUploadProgress(qint64 sent, qint64 total)
{
    if (total > 0 && !queue.isEmpty())
        emit status(QString("正在发送 %1  %2%  (%3 / %4)").arg(queue.first().name)
                        .arg(sent * 100 / total).arg(sizeText(sent), sizeText(total)));
}

void FileManager::onUploadFinished()
{
    QNetworkReply *reply = qobject_cast<QNetworkReply *>(sender());
    reply->deleteLater();
    QByteArray body = reply->readAll();
    if (reply->error() != QNetworkReply::NoError) {
        QString reason = QString::fromUtf8(body);   // 服务器的错误说明，比如“文件太大”
        finishSend("上传失败：" + (reason.isEmpty() || reason.size() > 100 ? reply->errorString() : reason));
        return;
    }
    QJsonObject obj = QJsonDocument::fromJson(body).object();
    if (obj["hash"].toString() != queue.first().hash) {
        finishSend("上传失败：文件在传输过程中损坏了");   // 服务器算出的哈希和本地不一样
        return;
    }
    sendMessage();
}

// 第 4 步：发文件消息，对方收到后可以下载
void FileManager::sendMessage()
{
    const Outgoing &item = queue.first();
    QJsonObject request;
    request["cmd"] = "send_msg";
    request["to"] = item.to;
    request["kind"] = "file";
    request["file"] = item.hash;
    request["name"] = item.name;
    connection->send(request);

    // 记住原文件的位置，自己点播放时直接用，不用再下载
    sentFiles.insert(item.hash, item.path);
    finishSend(QString());
}

void FileManager::finishSend(const QString &error)
{
    QString name = queue.first().name;
    queue.removeFirst();
    if (!error.isEmpty())
        emit sendFailed(name + "：" + error);
    else if (queue.isEmpty())
        emit status(QString());
    startNext();
}

// ---------------------------------------------------------------- 下载文件

void FileManager::fetch(const QString &hash, const QString &name)
{
    QString local = cachedPath(hash, name);
    if (!local.isEmpty()) {
        emit fileReady(hash, local);
        return;
    }
    // 已经在下载了，等它下载完就行
    QList<Download> list = downloads.values();
    for (int i = 0; i < list.size(); ++i) {
        if (list[i].hash == hash)
            return;
    }

    Download d;
    d.hash = hash;
    d.name = name;
    d.dir = storageDir();
    QDir().mkpath(d.dir);
    d.file = new QFile(d.dir + "/" + hash + ".part");
    if (!d.file->open(QIODevice::WriteOnly)) {
        delete d.file;
        emit downloadFailed(hash, "无法写入文件保存位置：" + d.dir);
        return;
    }
    d.sha = new QCryptographicHash(QCryptographicHash::Sha256);

    QUrlQuery query;
    query.addQueryItem("name", name);
    QNetworkRequest request(connection->fileUrl("/file/" + hash, query));
    request.setAttribute(QNetworkRequest::Http2AllowedAttribute, false);
    QNetworkReply *reply = network->get(request);
    downloads.insert(reply, d);
    connect(reply, &QNetworkReply::readyRead, this, &FileManager::onDownloadReadyRead);
    connect(reply, &QNetworkReply::downloadProgress, this, &FileManager::onDownloadProgress);
    connect(reply, &QNetworkReply::finished, this, &FileManager::onDownloadFinished);
    emit status("正在下载 " + name + "…");
}

// 收到一块就写一块，大文件也不占内存
void FileManager::onDownloadReadyRead()
{
    QNetworkReply *reply = qobject_cast<QNetworkReply *>(sender());
    if (!downloads.contains(reply))
        return;
    Download &d = downloads[reply];
    if (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200)
        return;   // 错误页面不写进文件
    QByteArray data = reply->readAll();
    d.file->write(data);
    d.sha->addData(data);
}

void FileManager::onDownloadProgress(qint64 received, qint64 total)
{
    QNetworkReply *reply = qobject_cast<QNetworkReply *>(sender());
    if (!downloads.contains(reply) || total <= 0)
        return;
    emit status(QString("正在下载 %1  %2%").arg(downloads[reply].name).arg(received * 100 / total));
}

void FileManager::onDownloadFinished()
{
    QNetworkReply *reply = qobject_cast<QNetworkReply *>(sender());
    reply->deleteLater();
    if (!downloads.contains(reply))
        return;
    onDownloadReadyRead();   // 最后剩下的数据
    Download d = downloads.take(reply);
    d.file->close();
    QString hash = QString::fromLatin1(d.sha->result().toHex());
    delete d.sha;

    QString error;
    int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (reply->error() != QNetworkReply::NoError || code != 200)
        error = code == 404 ? QString("文件不存在或没有权限") : reply->errorString();
    else if (hash != d.hash)
        error = "下载的文件不完整，请重试";

    QString target;
    if (error.isEmpty()) {
        target = freeName(d.dir, d.name);   // 改成原文件名
        if (!d.file->rename(target))
            error = "无法保存到 " + d.dir;
    }
    if (!error.isEmpty())
        d.file->remove();
    delete d.file;

    if (error.isEmpty()) {
        QSettings settings;
        settings.setValue("files/" + d.hash, target);   // 记下来，以后直接用
        emit status(QString());
        emit fileReady(d.hash, target);
    } else {
        emit status(QString());
        emit downloadFailed(d.hash, d.name + " 下载失败：" + error);
    }
}
