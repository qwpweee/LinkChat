#pragma once

#include <QDialog>
#include <QJsonObject>

class Connection;
namespace Ui { class LoginDialog; }

// 登录 / 注册窗口。登录成功后 exec() 返回 Accepted，
// 用 user() 和 nick() 取得登录的用户名和昵称。
class LoginDialog : public QDialog
{
    Q_OBJECT

public:
    explicit LoginDialog(Connection *connection, QWidget *parent = nullptr);
    ~LoginDialog();

    void setMessage(const QString &text);   // 显示提示，比如“与服务器断开”
    QString user() const;
    QString nick() const;

private slots:
    void onLoginClicked();
    void onRegisterClicked();
    void onConnected();
    void onDisconnected(const QString &reason);
    void onMessage(const QJsonObject &obj);

private:
    void submit(bool registerMode);
    void sendRequest();
    void setBusy(bool busy);

    Ui::LoginDialog *ui;
    Connection *connection;
    bool registering;   // 当前请求是注册还是登录
    bool waiting;       // 正在等服务器回复
    QString loggedUser;
    QString loggedNick;
};
