#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QPair>
#include <QSqlDatabase>
#include <QString>

// 用 SQLite 保存用户、联系人、聊天记录，以及文件的哈希和访问权限。
// 文件内容本身不在数据库里，在 FileStore 的目录里。
class Database
{
public:
    bool open(const QString &path, QString *error);

    // 注册新用户，成功返回空字符串，失败返回原因
    QString registerUser(const QString &user, const QString &nick, const QString &password);
    // 校验密码，成功时通过 nick 返回昵称
    bool checkPassword(const QString &user, const QString &password, QString *nick);
    // 用户不存在时返回空字符串
    QString nickOf(const QString &user);

    // 自动登录令牌：登录成功后发给客户端保存，下次用它登录，不用再输密码。
    // 数据库里只存令牌的 SHA-256，30 天没用过就失效；退出登录时删除。
    QString createLoginToken(const QString &user);
    bool checkLoginToken(const QString &user, const QString &token, QString *nick);
    void deleteLoginToken(const QString &token);

    bool addContact(const QString &a, const QString &b); // 双向添加
    bool isContact(const QString &a, const QString &b);
    QList<QPair<QString, QString>> contacts(const QString &user); // (用户名, 昵称)

    // 保存一条文字消息，返回 {id, from, to, text, time, kind}；失败返回空对象
    QJsonObject addMessage(const QString &from, const QString &to, const QString &text, bool delivered);
    // 保存一条文件消息（text 是文件名），并让接收者可以下载这个文件
    QJsonObject addFileMessage(const QString &from, const QString &to, const QString &hash,
                               const QString &name, qint64 size, bool delivered);
    // a 和 b 之间最近 limit 条消息，按时间先后排列
    QJsonArray history(const QString &a, const QString &b, int limit);
    // 取出发给 user 的离线消息，并标记为已送达
    QJsonArray takePending(const QString &user);

    // 文件
    bool addFile(const QString &hash, qint64 size);      // 已存在时什么也不做
    qint64 fileSize(const QString &hash);                // 没有这个文件返回 -1
    void grantFile(const QString &hash, const QString &user);   // 允许 user 下载
    bool canAccess(const QString &hash, const QString &user);
    // 实际占用的空间 和 所有文件消息加起来的大小（两者之差就是去重省下的空间）
    void fileStats(qint64 *storedBytes, qint64 *sentBytes);

private:
    QJsonObject insertMessage(const QString &from, const QString &to, const QString &text,
                              const QString &kind, const QString &hash, qint64 size, bool delivered);

    QSqlDatabase db;
};
