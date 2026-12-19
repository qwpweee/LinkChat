#pragma once

#include <QHash>
#include <QList>
#include <QJsonObject>
#include <QMap>
#include <QPointer>
#include <QTimer>
#include <QUrl>
#include <QWidget>

class CallWindow;
class Connection;
class ContactItem;
class FileManager;
class QListWidgetItem;
class QMessageBox;
namespace Ui { class MainWindow; }

// 主界面：左边联系人列表，右边和当前联系人的聊天记录。
// 点“视频通话”时才打开视频窗口 CallWindow。
// 点“文件”发送文件；聊天记录里的视频、音频点“播放”用 PlayerWindow（FFmpeg）播放。
//
// 和服务器断开时不退出，留在聊天界面，每隔一段时间自动重连（1、2、4…最多 30 秒），
// 连上后用保存的自动登录令牌重新登录。只有点“退出登录”才回到登录窗口。
class MainWindow : public QWidget
{
    Q_OBJECT

public:
    MainWindow(Connection *connection, const QString &user, const QString &nick,
               QWidget *parent = nullptr);
    ~MainWindow();

signals:
    void loggedOut(const QString &reason);  // 退出登录，或自动登录失效，要回到登录窗口
    void closed();                          // 窗口被关闭

protected:
    bool eventFilter(QObject *watched, QEvent *event) override; // Enter 发送
    void closeEvent(QCloseEvent *event) override;

private slots:
    void onMessage(const QJsonObject &obj);      // 处理服务器发来的 JSON 消息
    void onConnected();                          // 重连成功（TLS 握手完成），发自动登录
    void onDisconnected(const QString &reason);  // 断开：安排重连
    void reconnect();
    void onVideo(const QByteArray &jpeg);
    void onAudio(const QByteArray &pcm);
    void onContactSelected(QListWidgetItem *item);
    void onAddClicked();
    void onSendClicked();
    void onVideoClicked();
    void onLogoutClicked();
    void onChangeFileDir();      // 文件位置 -> 更改保存位置
    void onOpenFileDir();        // 文件位置 -> 打开文件夹
    void onResetFileDir();       // 文件位置 -> 恢复默认位置
    void onIncomingAnswered(int result);       // 来电提示框：接听 / 拒绝
    void onCallWindowClosed();
    void onFileClicked();                      // 选择文件发送
    void onImageClicked();                     // 选择图片，编辑后发送
    void onImageSendRequested(const QString &path);   // 图片编辑窗口点了“发送”
    void onLinkClicked(const QUrl &url);       // 点了文件消息里的“播放 / 打开 / 另存为”
    void onFileStatus(const QString &text);
    void onFileReady(const QString &hash, const QString &path);
    void onDownloadFailed(const QString &hash, const QString &reason);

private:
    // 一个联系人
    struct Contact {
        QString user;
        QString nick;
        bool online;
        int unread;
        bool historyLoaded;
        QMap<qint64, QJsonObject> messages;   // 消息 id -> 消息，按 id 自动排序、去重
        QListWidgetItem *item;
        ContactItem *widget;
    };

    void loginOk();                 // （重新）登录成功：同步联系人和消息
    void setStatus(const QString &text);
    void updateFileDirTip();     // 鼠标停在“文件位置”上显示当前目录
    void addContact(const QJsonObject &obj, bool select);
    void receiveMessage(const QJsonObject &msg);
    void receiveHistory(const QJsonObject &obj);
    void setOnline(const QString &user, bool online);
    void updateHeader();
    void renderChat();
    void appendBubble(const QJsonObject &msg);
    void showIncomingCall(const QString &from, const QString &nick);
    void closeIncomingCall();
    void endCall(const QString &reason);
    QString fileBubble(const QJsonObject &msg);
    QString previewHtml(const QJsonObject &msg);   // 图片缩略图 / 视频封面 / 音频播放条
    void makePreview(const QString &hash, const QString &path, const QString &name);
    void openPlayer(const QString &path, const QString &name);
    void openImageEditor(const QString &path, const QString &name);
    void pasteImage();             // 输入框里 Ctrl+V 粘贴了图片

    Ui::MainWindow *ui;
    Connection *connection;
    QString me;       // 我的用户名
    QString myNick;   // 我的昵称
    QHash<QString, Contact> contacts;
    QString current;  // 当前正在聊天的联系人用户名
    bool loggedIn;    // 已经登录（断线重连期间为 false）
    QTimer reconnectTimer;
    int retryDelay;   // 下次重连等几秒

    FileManager *files;
    // 文件下载好以后要做的事：播放 / 用系统程序打开 / 另存为
    enum FileAction { PlayFile, OpenFile, SaveFile, ViewImage, LoadPreview };
    struct PendingAction {
        FileAction action;
        QString name;
        QString target;   // 另存为的路径
    };
    QHash<QString, QList<PendingAction> > pendingActions;   // 文件哈希 -> 下载完要做的事
    // 聊天记录里的预览图：文件哈希 -> 画好的图（图片缩略图、视频封面卡片、音频播放条）
    QHash<QString, QImage> previews;
    QHash<QString, bool> previewReal;    // true：已经是真正的缩略图/封面；false：还是占位图

    QPointer<CallWindow> call;          // 视频通话窗口，没有通话时为空
    QPointer<QMessageBox> incoming;     // 来电提示框
    QString incomingFrom;
    QString incomingNick;
};
