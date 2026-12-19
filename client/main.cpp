#include "connection.h"
#include "logindialog.h"
#include "mainwindow.h"

#include <QApplication>
#include <QFont>
#include <QSettings>

// 所有窗口共用的样式
static const char *StyleSheet = R"(
QDialog#LoginDialog, QWidget#MainWindow, QWidget#CallWindow, QWidget#PlayerWindow { background: #edf3f5; border: 1px solid #c5d3d8; }
TitleBar { background: transparent; }
QLabel#titleText { color: #5b7280; font-weight: bold; }
TitleBar QPushButton { background: transparent; color: #5b7280; border: none; border-radius: 0; padding: 0;
                       min-width: 46px; max-width: 46px; min-height: 36px; max-height: 36px; font-size: 13px; }
TitleBar QPushButton:hover { background: #dbe5e8; color: #173344; }
TitleBar QPushButton:pressed { background: #c9d6da; }
TitleBar QPushButton#closeButton:hover { background: #e81123; color: white; }
TitleBar QPushButton#closeButton:pressed { background: #c50f1f; color: white; }
QLabel, QLineEdit, QSpinBox, QTextEdit, QTextBrowser { color: #173344; }
QFrame#card, QFrame#sidebar, QFrame#chatPanel { background: white; border-radius: 12px; }
QLabel#title { font-size: 24px; font-weight: bold; }
QLabel#meLabel, QLabel#peerName { font-size: 17px; font-weight: bold; }
QLabel#hint, QLabel#meUser, QLabel#peerStatus, QLabel#statusLabel, QLabel#emptyLabel { color: #5b7280; }
QLabel#message, QLabel#notice, QLabel#addNotice, QLabel#connectionStatus { color: #a34734; }
QLineEdit, QSpinBox, QTextEdit { background: #f6f9fa; border: 1px solid #d8e4e7; border-radius: 7px; padding: 6px; }
QTextBrowser { background: #f9fbfb; border: 1px solid #e6eef0; border-radius: 8px; padding: 6px; }
QListWidget { border: none; background: transparent; outline: none; }
QListWidget::item { border-radius: 8px; }
QListWidget::item:selected { background: #dff1ef; }
QListWidget::item:hover:!selected { background: #f1f6f7; }
QLabel#avatar { color: white; border-radius: 20px; font-size: 17px; font-weight: bold; }
QLabel#nameLabel { font-weight: bold; }
QLabel#statusLabel { font-size: 12px; }
QLabel#unread { background: #e0533d; color: white; border-radius: 10px; padding: 0 5px; font-size: 11px; }
QLabel#peerVideo, QLabel#localVideo { background: #162f3e; color: #bfd4dc; border-radius: 8px; }
QPushButton { border: none; padding: 8px 14px; border-radius: 7px; background: #dff1ef; color: #00675d; }
QPushButton:hover { background: #cbe9e5; }
QPushButton#fileDirButton { padding-right: 28px; }
QPushButton::menu-indicator { subcontrol-origin: padding; subcontrol-position: center right; right: 10px; }
QPushButton[primary="true"] { background: #00796e; color: white; }
QPushButton[primary="true"]:hover { background: #006358; }
QPushButton:checked, QPushButton[danger="true"] { background: #ffeae5; color: #983b29; }
QPushButton:disabled, QPushButton[primary="true"]:disabled { background: #edf1f3; color: #768993; }
)";

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    QApplication::setApplicationName("LinkChat");
    QApplication::setOrganizationName("LinkChat"); // QSettings 用来保存服务器地址
#ifdef Q_OS_WIN
    QApplication::setFont(QFont("Microsoft YaHei UI", 10));
#endif
    app.setStyleSheet(StyleSheet);
    // 窗口关闭时由我们自己决定是否退出（退出登录要回到登录窗口）
    app.setQuitOnLastWindowClosed(false);

    Connection connection;
    QString reason;

    // 以前登录过并且没有退出登录（保存了自动登录令牌）：第一次直接进聊天界面
    QSettings settings;
    bool autoLogin = !settings.value("loginToken").toString().isEmpty()
                     && !settings.value("server").toString().isEmpty()
                     && !settings.value("user").toString().isEmpty();

    while (true) {
        QString user;
        QString nick;
        if (autoLogin) {
            // 主窗口自己连接服务器，用令牌登录
            user = settings.value("user").toString();
            nick = settings.value("nick").toString();
            autoLogin = false;
        } else {
            // 1. 登录窗口
            LoginDialog login(&connection);
            login.setMessage(reason);
            if (login.exec() != QDialog::Accepted)
                return 0;
            user = login.user();
            nick = login.nick();
        }

        // 2. 主界面（断线时留在这里自动重连）
        MainWindow window(&connection, user, nick);
        bool relogin = false;
        QObject::connect(&window, &MainWindow::loggedOut, &window, [&](const QString &why) {
            relogin = true;   // 点了退出登录，或自动登录失效：回到登录窗口
            reason = why;
            window.close();
        });
        QObject::connect(&window, &MainWindow::closed, &app, &QApplication::quit);
        window.show();
        app.exec();

        if (!relogin)
            return 0;     // 用户直接关了主窗口：退出程序
        // 退出登录时连接正在发送 logout 后断开，这里不要强行中断；
        // 下次在登录窗口登录时会重新连接
    }
}
