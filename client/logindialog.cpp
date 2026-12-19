#include "logindialog.h"
#include "ui_logindialog.h"

#include "connection.h"
#include "titlebar.h"
#include "protocol.h"

#include <QSettings>

LoginDialog::LoginDialog(Connection *conn, QWidget *parent)
    : QDialog(parent), ui(new Ui::LoginDialog), connection(conn), registering(false), waiting(false)
{
    ui->setupUi(this);
    ui->titleBar->setup("连线 · 登录", false, false); // 登录窗口：不能最大化、不能改大小

    // 记住上次填写的服务器和用户名
    QSettings settings;
    ui->serverEdit->setText(settings.value("server").toString());
    ui->portEdit->setValue(settings.value("port", Protocol::DefaultPort).toInt());
    ui->userEdit->setText(settings.value("user").toString());
    if (!ui->userEdit->text().isEmpty())
        ui->passwordEdit->setFocus();

    connect(ui->loginButton, &QPushButton::clicked, this, &LoginDialog::onLoginClicked);
    connect(ui->registerButton, &QPushButton::clicked, this, &LoginDialog::onRegisterClicked);
    connect(connection, &Connection::connected, this, &LoginDialog::onConnected);
    connect(connection, &Connection::disconnected, this, &LoginDialog::onDisconnected);
    connect(connection, &Connection::message, this, &LoginDialog::onMessage);
}

LoginDialog::~LoginDialog()
{
    delete ui;
}

void LoginDialog::setMessage(const QString &text)
{
    ui->message->setText(text);
}

QString LoginDialog::user() const
{
    return loggedUser;
}

QString LoginDialog::nick() const
{
    return loggedNick;
}

void LoginDialog::onLoginClicked()
{
    submit(false);
}

void LoginDialog::onRegisterClicked()
{
    submit(true);
}

// 检查输入；如果还没连上服务器，先连接，连上后再发请求
void LoginDialog::submit(bool registerMode)
{
    QString host = ui->serverEdit->text().trimmed();
    QString user = ui->userEdit->text().trimmed();
    QString password = ui->passwordEdit->text();
    QString nick = ui->nickEdit->text().simplified();

    if (host.isEmpty()) {
        setMessage("请填写服务器域名");
        return;
    }
    if (!Protocol::validUser(user)) {
        setMessage("用户名需为 3-20 位字母、数字或下划线");
        return;
    }
    if (password.size() < 6) {
        setMessage("密码至少 6 位");
        return;
    }
    if (registerMode && nick.isEmpty()) {
        setMessage("注册需要填写昵称");
        return;
    }

    QSettings settings;
    settings.setValue("server", host);
    settings.setValue("port", ui->portEdit->value());
    settings.setValue("user", user);

    registering = registerMode;
    waiting = true;
    setBusy(true);
    setMessage(registerMode ? "正在注册…" : "正在登录…");

    quint16 port = quint16(ui->portEdit->value());
    if (connection->isConnected() && connection->host() == host && connection->port() == port)
        sendRequest();
    else
        connection->connectToServer(host, port);
}

void LoginDialog::sendRequest()
{
    QJsonObject obj;
    obj["cmd"] = registering ? "register" : "login";
    obj["user"] = ui->userEdit->text().trimmed();
    obj["password"] = ui->passwordEdit->text();
    if (!registering)
        obj["remember"] = true;   // 让服务器发自动登录令牌，下次不用再输密码
    if (registering)
        obj["nick"] = ui->nickEdit->text().simplified();
    connection->send(obj);
}

void LoginDialog::onConnected()
{
    if (waiting)
        sendRequest();
}

void LoginDialog::onDisconnected(const QString &reason)
{
    if (waiting) {
        waiting = false;
        setBusy(false);
    }
    setMessage(reason);
}

void LoginDialog::onMessage(const QJsonObject &obj)
{
    QString cmd = obj["cmd"].toString();
    if (cmd == "register_result") {
        waiting = false;
        setBusy(false);
        if (obj["ok"].toBool())
            setMessage("注册成功，点击“登录”进入");
        else
            setMessage(obj["error"].toString());
    } else if (cmd == "login_result") {
        waiting = false;
        setBusy(false);
        if (obj["ok"].toBool()) {
            loggedUser = obj["user"].toString();
            loggedNick = obj["nick"].toString();
            // 保存自动登录令牌（不保存密码）。下次打开程序直接进入聊天界面
            QSettings settings;
            settings.setValue("loginToken", obj["loginToken"].toString());
            settings.setValue("nick", loggedNick);
            connection->disconnect(this); // 之后的消息交给主窗口处理
            accept();
        } else {
            setMessage(obj["error"].toString());
        }
    }
}

void LoginDialog::setBusy(bool busy)
{
    ui->loginButton->setEnabled(!busy);
    ui->registerButton->setEnabled(!busy);
}
