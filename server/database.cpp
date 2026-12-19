#include "database.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QPasswordDigestor>
#include <QRandomGenerator>
#include <QSqlError>
#include <QSqlQuery>
#include <QVariant>

// 密码不保存明文：随机盐 + PBKDF2-SHA256 迭代 10 万次
static QByteArray hashPassword(const QString &password, const QByteArray &salt)
{
    return QPasswordDigestor::deriveKeyPbkdf2(QCryptographicHash::Sha256, password.toUtf8(),
                                              salt, 100000, 32);
}

static const qint64 LoginTokenLife = 30LL * 24 * 3600 * 1000;   // 自动登录 30 天内有效（每次使用都会延长）

static QString tokenHash(const QString &token)
{
    return QString::fromLatin1(QCryptographicHash::hash(token.toLatin1(), QCryptographicHash::Sha256).toHex());
}

// 查询消息时用的列，顺序和下面 messageObject() 对应
#define MESSAGE_COLUMNS "id, sender, receiver, text, time, kind, file, size"

// 把一行查询结果转成 JSON 对象。
// 文字消息：{id, from, to, text, time, kind:"text"}
// 文件消息：再加上 file（哈希）、size（字节数），text 是文件名
static QJsonObject messageObject(const QSqlQuery &q)
{
    QJsonObject message;
    message["id"] = q.value(0).toLongLong();
    message["from"] = q.value(1).toString();
    message["to"] = q.value(2).toString();
    message["text"] = q.value(3).toString();
    message["time"] = q.value(4).toLongLong();
    QString kind = q.value(5).toString();
    message["kind"] = kind;
    if (kind == "file") {
        message["file"] = q.value(6).toString();
        message["size"] = q.value(7).toLongLong();
    }
    return message;
}

bool Database::open(const QString &path, QString *error)
{
    db = QSqlDatabase::addDatabase("QSQLITE");
    db.setDatabaseName(path);
    if (!db.open()) {
        *error = db.lastError().text();
        return false;
    }
    const char *schema[] = { // 建表语句，表已存在时不会重复创建
        "PRAGMA journal_mode=WAL",
        "CREATE TABLE IF NOT EXISTS users (username TEXT PRIMARY KEY, nick TEXT NOT NULL,"
        " salt BLOB NOT NULL, hash BLOB NOT NULL, created INTEGER NOT NULL)",
        "CREATE TABLE IF NOT EXISTS contacts (owner TEXT NOT NULL, other TEXT NOT NULL,"
        " PRIMARY KEY (owner, other))",
        "CREATE TABLE IF NOT EXISTS messages (id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " sender TEXT NOT NULL, receiver TEXT NOT NULL, text TEXT NOT NULL,"
        " time INTEGER NOT NULL, delivered INTEGER NOT NULL)",
        "CREATE INDEX IF NOT EXISTS messages_pair ON messages (sender, receiver, id)",
        "CREATE INDEX IF NOT EXISTS messages_pending ON messages (receiver, delivered)",
        // 文件：每个哈希只有一行（只存一份）
        "CREATE TABLE IF NOT EXISTS files (hash TEXT PRIMARY KEY, size INTEGER NOT NULL,"
        " created INTEGER NOT NULL)",
        // 谁可以下载哪个文件：上传者，以及收到这个文件的人
        "CREATE TABLE IF NOT EXISTS file_access (hash TEXT NOT NULL, user TEXT NOT NULL,"
        " PRIMARY KEY (hash, user))",
        // 自动登录令牌（只存哈希，数据库泄露了也不能直接拿来登录）
        "CREATE TABLE IF NOT EXISTS login_tokens (hash TEXT PRIMARY KEY, user TEXT NOT NULL,"
        " created INTEGER NOT NULL, last_used INTEGER NOT NULL)",
    };
    QSqlQuery q(db);
    for (int i = 0; i < int(sizeof(schema) / sizeof(schema[0])); ++i) {
        if (!q.exec(QString::fromLatin1(schema[i]))) {
            *error = q.lastError().text();
            return false;
        }
    }

    // 旧版本的数据库没有文件消息的列，自动加上（原来的消息都算文字消息）
    bool hasKind = false;
    q.exec("PRAGMA table_info(messages)");
    while (q.next()) {
        if (q.value(1).toString() == "kind")
            hasKind = true;
    }
    if (!hasKind) {
        const char *upgrade[] = {
            "ALTER TABLE messages ADD COLUMN kind TEXT NOT NULL DEFAULT 'text'",
            "ALTER TABLE messages ADD COLUMN file TEXT",
            "ALTER TABLE messages ADD COLUMN size INTEGER NOT NULL DEFAULT 0",
        };
        for (int i = 0; i < 3; ++i) {
            if (!q.exec(QString::fromLatin1(upgrade[i]))) {
                *error = q.lastError().text();
                return false;
            }
        }
    }
    return true;
}

QString Database::registerUser(const QString &user, const QString &nick, const QString &password)
{
    if (!nickOf(user).isEmpty())
        return "用户名已被注册";
    // 16 字节随机盐
    QByteArray salt;
    for (int i = 0; i < 16; ++i)
        salt.append(char(QRandomGenerator::system()->bounded(256)));
    QSqlQuery q(db);
    q.prepare("INSERT INTO users (username, nick, salt, hash, created) VALUES (?, ?, ?, ?, ?)");
    q.addBindValue(user);
    q.addBindValue(nick);
    q.addBindValue(salt);
    q.addBindValue(hashPassword(password, salt));
    q.addBindValue(QDateTime::currentMSecsSinceEpoch());
    return q.exec() ? QString() : "注册失败：" + q.lastError().text();
}

bool Database::checkPassword(const QString &user, const QString &password, QString *nick)
{
    QSqlQuery q(db);
    q.prepare("SELECT nick, salt, hash FROM users WHERE username = ?");
    q.addBindValue(user);
    if (!q.exec() || !q.next())
        return false;
    if (hashPassword(password, q.value(1).toByteArray()) != q.value(2).toByteArray())
        return false;
    *nick = q.value(0).toString();
    return true;
}

QString Database::nickOf(const QString &user)
{
    QSqlQuery q(db);
    q.prepare("SELECT nick FROM users WHERE username = ?");
    q.addBindValue(user);
    return q.exec() && q.next() ? q.value(0).toString() : QString();
}

QString Database::createLoginToken(const QString &user)
{
    QByteArray random;
    for (int i = 0; i < 32; ++i)
        random.append(char(QRandomGenerator::system()->bounded(256)));
    QString token = QString::fromLatin1(random.toHex());
    qint64 now = QDateTime::currentMSecsSinceEpoch();
    QSqlQuery q(db);
    q.prepare("INSERT INTO login_tokens (hash, user, created, last_used) VALUES (?, ?, ?, ?)");
    q.addBindValue(tokenHash(token));
    q.addBindValue(user);
    q.addBindValue(now);
    q.addBindValue(now);
    return q.exec() ? token : QString();
}

bool Database::checkLoginToken(const QString &user, const QString &token, QString *nick)
{
    qint64 now = QDateTime::currentMSecsSinceEpoch();
    QSqlQuery clean(db);   // 顺便删掉过期的
    clean.prepare("DELETE FROM login_tokens WHERE last_used < ?");
    clean.addBindValue(now - LoginTokenLife);
    clean.exec();

    QSqlQuery q(db);
    q.prepare("SELECT u.nick FROM login_tokens t JOIN users u ON u.username = t.user"
              " WHERE t.hash = ? AND t.user = ?");
    q.addBindValue(tokenHash(token));
    q.addBindValue(user);
    if (!q.exec() || !q.next())
        return false;
    *nick = q.value(0).toString();

    QSqlQuery touch(db);   // 用一次，有效期就从现在重新算
    touch.prepare("UPDATE login_tokens SET last_used = ? WHERE hash = ?");
    touch.addBindValue(now);
    touch.addBindValue(tokenHash(token));
    touch.exec();
    return true;
}

void Database::deleteLoginToken(const QString &token)
{
    QSqlQuery q(db);
    q.prepare("DELETE FROM login_tokens WHERE hash = ?");
    q.addBindValue(tokenHash(token));
    q.exec();
}

bool Database::addContact(const QString &a, const QString &b)
{
    QSqlQuery q(db);
    q.prepare("INSERT OR IGNORE INTO contacts (owner, other) VALUES (?, ?), (?, ?)");
    q.addBindValue(a);
    q.addBindValue(b);
    q.addBindValue(b);
    q.addBindValue(a);
    return q.exec();
}

bool Database::isContact(const QString &a, const QString &b)
{
    QSqlQuery q(db);
    q.prepare("SELECT 1 FROM contacts WHERE owner = ? AND other = ?");
    q.addBindValue(a);
    q.addBindValue(b);
    return q.exec() && q.next();
}

QList<QPair<QString, QString>> Database::contacts(const QString &user)
{
    QList<QPair<QString, QString>> list;
    QSqlQuery q(db);
    q.prepare("SELECT u.username, u.nick FROM contacts c JOIN users u ON u.username = c.other"
              " WHERE c.owner = ? ORDER BY u.nick");
    q.addBindValue(user);
    if (q.exec()) {
        while (q.next())
            list.append({q.value(0).toString(), q.value(1).toString()});
    }
    return list;
}

QJsonObject Database::addMessage(const QString &from, const QString &to, const QString &text,
                                 bool delivered)
{
    return insertMessage(from, to, text, "text", QString(), 0, delivered);
}

QJsonObject Database::addFileMessage(const QString &from, const QString &to, const QString &hash,
                                     const QString &name, qint64 size, bool delivered)
{
    QJsonObject message = insertMessage(from, to, name, "file", hash, size, delivered);
    if (!message.isEmpty())
        grantFile(hash, to);  // 收到文件的人可以下载它
    return message;
}

QJsonObject Database::insertMessage(const QString &from, const QString &to, const QString &text,
                                    const QString &kind, const QString &hash, qint64 size,
                                    bool delivered)
{
    const qint64 time = QDateTime::currentMSecsSinceEpoch();
    QSqlQuery q(db);
    q.prepare("INSERT INTO messages (sender, receiver, text, time, delivered, kind, file, size)"
              " VALUES (?, ?, ?, ?, ?, ?, ?, ?)");
    q.addBindValue(from);
    q.addBindValue(to);
    q.addBindValue(text);
    q.addBindValue(time);
    q.addBindValue(delivered ? 1 : 0);
    q.addBindValue(kind);
    q.addBindValue(hash.isEmpty() ? QVariant() : QVariant(hash));
    q.addBindValue(size);
    QJsonObject message;
    if (!q.exec())
        return message; // 空对象表示保存失败
    message["id"] = q.lastInsertId().toLongLong();
    message["from"] = from;
    message["to"] = to;
    message["text"] = text;
    message["time"] = time;
    message["kind"] = kind;
    if (kind == "file") {
        message["file"] = hash;
        message["size"] = size;
    }
    return message;
}

// ---------------------------------------------------------------- 文件

bool Database::addFile(const QString &hash, qint64 size)
{
    QSqlQuery q(db);
    q.prepare("INSERT OR IGNORE INTO files (hash, size, created) VALUES (?, ?, ?)");
    q.addBindValue(hash);
    q.addBindValue(size);
    q.addBindValue(QDateTime::currentMSecsSinceEpoch());
    return q.exec();
}

qint64 Database::fileSize(const QString &hash)
{
    QSqlQuery q(db);
    q.prepare("SELECT size FROM files WHERE hash = ?");
    q.addBindValue(hash);
    return q.exec() && q.next() ? q.value(0).toLongLong() : -1;
}

void Database::grantFile(const QString &hash, const QString &user)
{
    QSqlQuery q(db);
    q.prepare("INSERT OR IGNORE INTO file_access (hash, user) VALUES (?, ?)");
    q.addBindValue(hash);
    q.addBindValue(user);
    q.exec();
}

bool Database::canAccess(const QString &hash, const QString &user)
{
    QSqlQuery q(db);
    q.prepare("SELECT 1 FROM file_access WHERE hash = ? AND user = ?");
    q.addBindValue(hash);
    q.addBindValue(user);
    return q.exec() && q.next();
}

void Database::fileStats(qint64 *storedBytes, qint64 *sentBytes)
{
    QSqlQuery q(db);
    *storedBytes = 0;
    *sentBytes = 0;
    if (q.exec("SELECT COALESCE(SUM(size), 0) FROM files") && q.next())
        *storedBytes = q.value(0).toLongLong();
    if (q.exec("SELECT COALESCE(SUM(size), 0) FROM messages WHERE kind = 'file'") && q.next())
        *sentBytes = q.value(0).toLongLong();
}

QJsonArray Database::history(const QString &a, const QString &b, int limit)
{
    QSqlQuery q(db);
    q.prepare("SELECT " MESSAGE_COLUMNS " FROM messages"
              " WHERE (sender = ? AND receiver = ?) OR (sender = ? AND receiver = ?)"
              " ORDER BY id DESC LIMIT ?");
    q.addBindValue(a);
    q.addBindValue(b);
    q.addBindValue(b);
    q.addBindValue(a);
    q.addBindValue(limit);
    // 查询结果是从新到旧，倒过来变成从旧到新
    QList<QJsonObject> newestFirst;
    if (q.exec()) {
        while (q.next())
            newestFirst.append(messageObject(q));
    }
    QJsonArray list;
    for (int i = newestFirst.size() - 1; i >= 0; --i)
        list.append(newestFirst[i]);

    // b 发给 a 的消息，a 看过历史就算已送达
    QSqlQuery mark(db);
    mark.prepare("UPDATE messages SET delivered = 1 WHERE sender = ? AND receiver = ? AND delivered = 0");
    mark.addBindValue(b);
    mark.addBindValue(a);
    mark.exec();
    return list;
}

QJsonArray Database::takePending(const QString &user)
{
    QJsonArray list;
    QSqlQuery q(db);
    q.prepare("SELECT " MESSAGE_COLUMNS " FROM messages"
              " WHERE receiver = ? AND delivered = 0 ORDER BY id");
    q.addBindValue(user);
    if (q.exec()) {
        while (q.next())
            list.append(messageObject(q));
    }
    QSqlQuery mark(db);
    mark.prepare("UPDATE messages SET delivered = 1 WHERE receiver = ? AND delivered = 0");
    mark.addBindValue(user);
    mark.exec();
    return list;
}
