#include "filestore.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRandomGenerator>

bool FileStore::open(const QString &dir, QString *error)
{
    QDir d;
    if (!d.mkpath(dir + "/tmp")) {
        *error = "无法创建目录 " + dir;
        return false;
    }
    root = QFileInfo(dir).absoluteFilePath();

    // 上次服务器关闭时没传完的临时文件，删掉
    QDir tmp(root + "/tmp");
    QStringList leftovers = tmp.entryList(QDir::Files);
    for (int i = 0; i < leftovers.size(); ++i)
        tmp.remove(leftovers[i]);
    return true;
}

bool FileStore::validHash(const QString &hash)
{
    if (hash.size() != 64)
        return false;
    for (int i = 0; i < hash.size(); ++i) {
        QChar c = hash[i];
        bool digit = c >= QLatin1Char('0') && c <= QLatin1Char('9');
        bool letter = c >= QLatin1Char('a') && c <= QLatin1Char('f');
        if (!digit && !letter)
            return false;
    }
    return true;
}

QString FileStore::pathOf(const QString &hash) const
{
    return root + "/" + hash.left(2) + "/" + hash;
}

bool FileStore::exists(const QString &hash) const
{
    return validHash(hash) && QFile::exists(pathOf(hash));
}

QFile *FileStore::beginUpload()
{
    // 随机文件名，多个人同时上传也不会冲突
    QString name = QString::number(QRandomGenerator::system()->generate64(), 16) + ".part";
    QFile *file = new QFile(root + "/tmp/" + name);
    if (!file->open(QIODevice::WriteOnly)) {
        delete file;
        return nullptr;
    }
    return file;
}

bool FileStore::finishUpload(QFile *temp, const QString &hash, bool *duplicate)
{
    temp->close();
    QString target = pathOf(hash);
    *duplicate = QFile::exists(target);
    if (*duplicate) {
        temp->remove();   // 已经有一样的文件了，不用再存一份
        return true;
    }
    QDir().mkpath(root + "/" + hash.left(2));
    if (!temp->rename(target)) {
        // 极少数情况：另一个人同时上传了同一个文件，刚刚抢先存好了
        if (QFile::exists(target)) {
            temp->remove();
            *duplicate = true;
            return true;
        }
        temp->remove();
        return false;
    }
    return true;
}

void FileStore::abortUpload(QFile *temp)
{
    temp->close();
    temp->remove();
}
