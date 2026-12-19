#pragma once

#include <QString>

class QFile;

// 按哈希保存文件（内容寻址存储）。
//
// 每个文件用内容的 SHA-256 命名，保存在 目录/前两位/完整哈希，例如
//   files/3f/3fa9c1...e07
// 内容相同的文件哈希一定相同，所以不管被发送多少次、发给多少人，硬盘上只存一份。
//
// 上传过程：先写到 tmp/ 里的临时文件，边写边算哈希；
// 写完后改名成哈希路径。如果这个哈希已经存在，说明是重复文件，直接删掉临时文件。
class FileStore
{
public:
    // 打开存储目录（不存在就创建），并清理上次没上传完的临时文件
    bool open(const QString &dir, QString *error);

    // 哈希必须是 64 位小写十六进制，防止有人用 ../ 之类的路径读别的文件
    static bool validHash(const QString &hash);
    // 这个哈希对应的文件路径
    QString pathOf(const QString &hash) const;
    bool exists(const QString &hash) const;

    // 新建一个临时文件用来接收上传，失败返回 nullptr
    QFile *beginUpload();
    // 上传完成：临时文件改名为哈希路径。duplicate 返回 true 表示文件本来就有（去重了）
    bool finishUpload(QFile *temp, const QString &hash, bool *duplicate);
    // 上传中断：删除临时文件
    void abortUpload(QFile *temp);

private:
    QString root;
};
