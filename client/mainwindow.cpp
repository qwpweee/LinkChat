#include "mainwindow.h"
#include "ui_mainwindow.h"

#include "callwindow.h"
#include "connection.h"
#include "contactitem.h"
#include "filemanager.h"
#include "imageeditor.h"
#include "mediadecoder.h"
#include "playerwindow.h"
#include "titlebar.h"

#include <QApplication>
#include <QCloseEvent>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QFile>
#include <QFileDialog>
#include <QJsonArray>
#include <QKeyEvent>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollBar>
#include <QSettings>
#include <QStandardPaths>
#include <QClipboard>
#include <QMimeData>
#include <QPainter>
#include <QPainterPath>

MainWindow::MainWindow(Connection *conn, const QString &user, const QString &nick, QWidget *parent)
    : QWidget(parent), ui(new Ui::MainWindow), connection(conn), me(user), myNick(nick),
      files(new FileManager(conn, this)), loggedIn(false), retryDelay(1)
{
    ui->setupUi(this);
    ui->titleBar->setup("连线", true, true);
    ui->meLabel->setText(myNick);
    ui->meUser->setText("@" + me);
    ui->inputEdit->installEventFilter(this);
    ui->stack->setCurrentWidget(ui->emptyPage);

    connect(connection, &Connection::message, this, &MainWindow::onMessage);
    connect(connection, &Connection::connected, this, &MainWindow::onConnected);
    connect(connection, &Connection::disconnected, this, &MainWindow::onDisconnected);
    reconnectTimer.setSingleShot(true);
    connect(&reconnectTimer, &QTimer::timeout, this, &MainWindow::reconnect);
    connect(connection, &Connection::videoReceived, this, &MainWindow::onVideo);
    connect(connection, &Connection::audioReceived, this, &MainWindow::onAudio);

    connect(ui->contactList, &QListWidget::currentItemChanged, this, &MainWindow::onContactSelected);
    connect(ui->addButton, &QPushButton::clicked, this, &MainWindow::onAddClicked);
    connect(ui->addEdit, &QLineEdit::returnPressed, this, &MainWindow::onAddClicked);
    connect(ui->sendButton, &QPushButton::clicked, this, &MainWindow::onSendClicked);
    connect(ui->videoButton, &QPushButton::clicked, this, &MainWindow::onVideoClicked);
    connect(ui->logoutButton, &QPushButton::clicked, this, &MainWindow::onLogoutClicked);

    // “文件位置”按钮：点一下弹出菜单
    QMenu *fileDirMenu = new QMenu(this);
    fileDirMenu->addAction("更改保存位置…", this, &MainWindow::onChangeFileDir);
    fileDirMenu->addAction("打开文件夹", this, &MainWindow::onOpenFileDir);
    fileDirMenu->addAction("恢复默认位置", this, &MainWindow::onResetFileDir);
    ui->fileDirButton->setMenu(fileDirMenu);
    updateFileDirTip();
    connect(ui->fileButton, &QPushButton::clicked, this, &MainWindow::onFileClicked);
    connect(ui->imageButton, &QPushButton::clicked, this, &MainWindow::onImageClicked);
    connect(ui->messageView, &QTextBrowser::anchorClicked, this, &MainWindow::onLinkClicked);

    connect(files, &FileManager::status, this, &MainWindow::onFileStatus);
    connect(files, &FileManager::sendFailed, this, &MainWindow::onFileStatus);
    connect(files, &FileManager::fileReady, this, &MainWindow::onFileReady);
    connect(files, &FileManager::downloadFailed, this, &MainWindow::onDownloadFailed);

    if (connection->isConnected()) {
        loginOk();       // 刚在登录窗口登录成功
    } else {
        reconnect();     // 程序启动时自动登录：还没连接，现在连
    }
}

MainWindow::~MainWindow()
{
    delete ui;
}

// ---------------------------------------------------------------- 服务器消息

void MainWindow::onMessage(const QJsonObject &obj)
{
    QString cmd = obj["cmd"].toString();

    if (cmd == "login_result") {
        if (obj["ok"].toBool()) {
            loginOk();
        } else {
            // 令牌失效（比如在别的设备上退出了登录、30 天没用）：回登录窗口
            QSettings settings;
            settings.remove("loginToken");
            reconnectTimer.stop();
            connection->close();
            emit loggedOut(obj["error"].toString());
        }
        return;
    }
    if (cmd == "contacts") {
        QJsonArray list = obj["list"].toArray();
        for (int i = 0; i < list.size(); ++i)
            addContact(list[i].toObject(), false);
    } else if (cmd == "presence") {
        setOnline(obj["user"].toString(), obj["online"].toBool());
    } else if (cmd == "add_contact_result") {
        if (obj["ok"].toBool()) {
            ui->addEdit->clear();
            ui->addNotice->clear();
            addContact(obj["contact"].toObject(), true);
        } else {
            ui->addNotice->setText(obj["error"].toString());
        }
    } else if (cmd == "contact_added") {
        QJsonObject contact = obj["contact"].toObject();
        addContact(contact, false);
        if (obj["by"].toString() == me)
            ui->addNotice->setText("已在其他设备添加 " + contact["nick"].toString());
        else
            ui->addNotice->setText(contact["nick"].toString() + " 添加你为联系人");
    } else if (cmd == "msg") {
        receiveMessage(obj["msg"].toObject());
    } else if (cmd == "history") {
        receiveHistory(obj);
    } else if (cmd == "send_failed") {
        ui->notice->setText(obj["reason"].toString());
    } else if (cmd == "incoming_call") {
        showIncomingCall(obj["from"].toString(), obj["nick"].toString());
    } else if (cmd == "call_accepted") {
        if (call && call->peer() == obj["from"].toString())
            call->start();
    } else if (cmd == "call_failed" || cmd == "call_ended") {
        QString from = obj["from"].toString();
        if (incomingFrom == from)
            closeIncomingCall();
        if (call && call->peer() == from)
            call->end(obj["reason"].toString());
    } else if (cmd == "peer_state") {
        if (call)
            call->setPeerState(obj["video"].toBool(), obj["audio"].toBool());
    }
}

// ---------------------------------------------------------------- 自动登录和断线重连

void MainWindow::setStatus(const QString &text)
{
    ui->connectionStatus->setText(text);
    ui->connectionStatus->setVisible(!text.isEmpty());
}

void MainWindow::reconnect()
{
    QSettings settings;
    setStatus("正在连接服务器…");
    connection->connectToServer(settings.value("server").toString(),
                                quint16(settings.value("port").toInt()));
}

// 连上了：用保存的令牌登录（不需要密码）
void MainWindow::onConnected()
{
    QSettings settings;
    QJsonObject login;
    login["cmd"] = "login";
    login["user"] = me;
    login["loginToken"] = settings.value("loginToken").toString();
    connection->send(login);
    setStatus("正在登录…");
}

void MainWindow::loginOk()
{
    loggedIn = true;
    retryDelay = 1;
    setStatus(QString());

    // 断线期间可能错过了消息（比如在网页上聊过），已打开过的聊天记录重新获取一次
    QList<QString> users = contacts.keys();
    for (int i = 0; i < users.size(); ++i)
        contacts[users[i]].historyLoaded = false;
    if (!current.isEmpty()) {
        QJsonObject request;
        request["cmd"] = "history";
        request["with"] = current;
        connection->send(request);
    }

    // 让服务器发联系人列表（含在线状态）和离线消息
    QJsonObject sync;
    sync["cmd"] = "sync";
    connection->send(sync);
}

void MainWindow::onDisconnected(const QString &reason)
{
    bool wasLoggedIn = loggedIn;
    loggedIn = false;
    endCall(reason);

    QSettings settings;
    if (settings.value("loginToken").toString().isEmpty()) {
        emit loggedOut(reason);   // 没有自动登录令牌（旧服务器），只能回登录窗口
        return;
    }
    // 联系人都先显示离线，重连后服务器会发最新状态
    QList<QString> users = contacts.keys();
    for (int i = 0; i < users.size(); ++i)
        setOnline(users[i], false);

    setStatus((wasLoggedIn ? "与服务器断开：" : "连接失败：") + reason
              + QString("\n%1 秒后自动重连…").arg(retryDelay));
    reconnectTimer.start(retryDelay * 1000);
    retryDelay = qMin(retryDelay * 2, 30);   // 1、2、4、8、16、30、30…
}

void MainWindow::onVideo(const QByteArray &jpeg)
{
    if (call)
        call->showVideo(jpeg);
}

void MainWindow::onAudio(const QByteArray &pcm)
{
    if (call)
        call->playAudio(pcm);
}

// ---------------------------------------------------------------- 联系人

void MainWindow::addContact(const QJsonObject &obj, bool select)
{
    QString user = obj["user"].toString();
    if (user.isEmpty())
        return;

    if (!contacts.contains(user)) {
        Contact c;
        c.user = user;
        c.nick = obj["nick"].toString();
        c.online = false;
        c.unread = 0;
        c.historyLoaded = false;

        // QListWidget 的每一行放一个自定义控件 ContactItem
        c.item = new QListWidgetItem(ui->contactList);
        c.item->setData(Qt::UserRole, user);
        c.widget = new ContactItem(c.nick, user);
        c.item->setSizeHint(c.widget->sizeHint());
        ui->contactList->setItemWidget(c.item, c.widget);
        contacts.insert(user, c);
    }
    setOnline(user, obj["online"].toBool());
    if (select)
        ui->contactList->setCurrentItem(contacts[user].item);
}

void MainWindow::setOnline(const QString &user, bool online)
{
    if (!contacts.contains(user))
        return;
    Contact &c = contacts[user];
    c.online = online;
    c.widget->setOnline(online);
    if (user == current)
        updateHeader();
}

void MainWindow::onContactSelected(QListWidgetItem *item)
{
    if (!item)
        return;
    current = item->data(Qt::UserRole).toString();
    Contact &c = contacts[current];
    c.unread = 0;
    c.widget->setUnread(0);

    ui->stack->setCurrentWidget(ui->chatPage);
    ui->notice->clear();
    updateHeader();
    renderChat();
    ui->inputEdit->setFocus();

    // 第一次打开这个联系人时，向服务器要聊天记录
    if (!c.historyLoaded) {
        QJsonObject request;
        request["cmd"] = "history";
        request["with"] = current;
        connection->send(request);
    }
}

void MainWindow::onAddClicked()
{
    QString user = ui->addEdit->text().trimmed();
    if (user.isEmpty())
        return;
    QJsonObject request;
    request["cmd"] = "add_contact";
    request["user"] = user;
    connection->send(request);
    ui->addNotice->setText("正在添加…");
}

void MainWindow::updateHeader()
{
    if (current.isEmpty())
        return;
    const Contact &c = contacts[current];
    ui->peerName->setText(c.nick);
    ui->peerStatus->setText((c.online ? "在线" : "离线") + QString("   @") + c.user);
    ui->videoButton->setEnabled(c.online && !call);
    ui->videoButton->setText(call ? "通话中" : "视频通话");
}

// ---------------------------------------------------------------- 聊天消息

void MainWindow::onSendClicked()
{
    if (current.isEmpty())
        return;
    QString text = ui->inputEdit->toPlainText().trimmed();
    if (text.isEmpty())
        return;
    if (text.size() > 4000) {
        ui->notice->setText("消息太长，最多 4000 字");
        return;
    }
    if (!loggedIn) {
        ui->notice->setText("未连接服务器，发送失败");
        return;
    }
    QJsonObject request;
    request["cmd"] = "send_msg";
    request["to"] = current;
    request["text"] = text;
    connection->send(request);
    // 服务器保存后会把消息发回来（cmd = msg），那时再显示
    ui->inputEdit->clear();
    ui->notice->clear();
}

void MainWindow::receiveMessage(const QJsonObject &msg)
{
    QString from = msg["from"].toString();
    QString other = (from == me) ? msg["to"].toString() : from;
    if (!contacts.contains(other))
        return;

    Contact &c = contacts[other];
    qint64 id = qint64(msg["id"].toDouble());
    if (c.messages.contains(id))
        return; // 已经有了
    c.messages.insert(id, msg);

    if (other == current) {
        appendBubble(msg);
    } else if (from != me) {
        c.unread++;
        c.widget->setUnread(c.unread);
    }
    if (from != me)
        QApplication::alert(this); // 窗口不在前台时任务栏闪烁
}

void MainWindow::receiveHistory(const QJsonObject &obj)
{
    QString with = obj["with"].toString();
    if (!contacts.contains(with))
        return;
    Contact &c = contacts[with];
    QJsonArray list = obj["messages"].toArray();
    for (int i = 0; i < list.size(); ++i) {
        QJsonObject msg = list[i].toObject();
        c.messages.insert(qint64(msg["id"].toDouble()), msg);
    }
    c.historyLoaded = true;
    if (with == current)
        renderChat();
}

// 重新显示当前联系人的全部消息
void MainWindow::renderChat()
{
    ui->messageView->clear();
    QList<QJsonObject> list = contacts[current].messages.values();
    for (int i = 0; i < list.size(); ++i)
        appendBubble(list[i]);
}

// 在 QTextBrowser 里加一个气泡：我发的靠右，对方发的靠左
void MainWindow::appendBubble(const QJsonObject &msg)
{
    bool mine = msg["from"].toString() == me;
    QString name = mine ? myNick : contacts[current].nick;
    QString time = QDateTime::fromMSecsSinceEpoch(qint64(msg["time"].toDouble())).toString("MM-dd hh:mm");
    QString text = msg["text"].toString().toHtmlEscaped().replace("\n", "<br>");
    if (msg["kind"].toString() == "file")
        text = fileBubble(msg);
    QString align = mine ? "right" : "left";
    QString color = mine ? "#d3efe9" : "#eef2f4";

    QString html = QString(
        "<table width=\"100%\" cellspacing=\"0\" cellpadding=\"0\"><tr><td align=\"%1\">"
        "<span style=\"color:#7c8f99; font-size:9pt;\">%2&nbsp;&nbsp;%3</span>"
        "<table cellspacing=\"0\" cellpadding=\"8\" bgcolor=\"%4\" align=\"%1\"><tr><td>%5</td></tr></table>"
        "</td></tr></table>")
        .arg(align, name.toHtmlEscaped(), time, color, text);
    ui->messageView->append(html);

    QScrollBar *bar = ui->messageView->verticalScrollBar();
    bar->setValue(bar->maximum());
}

// ---------------------------------------------------------------- 文件

// 文件消息的气泡（和网页版的摆放一样）：
//   图片：缩略图，点击打开查看/编辑
//   视频：封面卡片（第一帧 + ▶ + 时长），点击用播放窗口播放
//   音频：播放条（▶ + 文件名 + 时长），点击播放
//   其他：文件名、大小、“打开”
// 下面是文件名、大小和“另存为”。链接地址是自己定的格式，例如 lc-play:123（123 是消息 id），
// 点击时 onLinkClicked 处理
QString MainWindow::fileBubble(const QJsonObject &msg)
{
    QString name = msg["text"].toString();
    QString id = QString::number(qint64(msg["id"].toDouble()));
    QString link = "<a href=\"%1:%2\" style=\"color:#00796e; text-decoration:none;\">%3</a>";
    QString info = "<span style=\"color:#7c8f99; font-size:9pt;\">%1</span>";
    QString size = FileManager::sizeText(qint64(msg["size"].toDouble()));

    QString html;
    if (ImageEditor::isImage(name) || FileManager::isVideo(name) || FileManager::isAudio(name)) {
        html = previewHtml(msg) + "<br>" + info.arg(name.toHtmlEscaped() + " · " + size)
               + "&nbsp;&nbsp;&nbsp;" + link.arg("lc-save", id, "另存为");
    } else {
        html = "<b>" + name.toHtmlEscaped() + "</b><br>" + info.arg("文件 · " + size) + "<br>"
               + link.arg("lc-open", id, "打开") + "&nbsp;&nbsp;&nbsp;" + link.arg("lc-save", id, "另存为");
    }
    return html;
}

static QString durationText(double seconds)
{
    int total = int(seconds + 0.5);
    QString text = QString("%1:%2").arg(total % 3600 / 60, 2, 10, QChar('0')).arg(total % 60, 2, 10, QChar('0'));
    return total >= 3600 ? QString::number(total / 3600) + ":" + text : text;
}

// 画一个白色圆形播放按钮（▶）
static void drawPlayButton(QPainter &p, const QPointF &center, qreal radius, const QColor &circle, const QColor &arrow)
{
    p.setPen(Qt::NoPen);
    p.setBrush(circle);
    p.drawEllipse(center, radius, radius);
    QPainterPath triangle;
    triangle.moveTo(center.x() - radius * 0.32, center.y() - radius * 0.45);
    triangle.lineTo(center.x() - radius * 0.32, center.y() + radius * 0.45);
    triangle.lineTo(center.x() + radius * 0.5, center.y());
    triangle.closeSubpath();
    p.setBrush(arrow);
    p.drawPath(triangle);
}

// 视频卡片：有封面画封面，没有（还没下载）画深色底；中间 ▶，右下角时长
static QImage videoCard(const QImage &cover, const QString &corner, qreal ratio)
{
    QSize size(320, 180);
    if (!cover.isNull()) {
        size = cover.size().scaled(320, 320, Qt::KeepAspectRatio);
        size.setHeight(qBound(120, size.height(), 320));
    }
    QImage card(size * ratio, QImage::Format_ARGB32_Premultiplied);
    card.setDevicePixelRatio(ratio);   // 高分屏上画两倍大小，显示清楚
    card.fill(Qt::transparent);
    QPainter p(&card);
    p.setRenderHint(QPainter::Antialiasing);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    QPainterPath clip;
    clip.addRoundedRect(QRectF(0, 0, size.width(), size.height()), 8, 8);
    p.setClipPath(clip);
    p.fillRect(QRect(QPoint(0, 0), size), QColor("#1d3340"));
    if (!cover.isNull()) {
        QSize fit = cover.size().scaled(size, Qt::KeepAspectRatio);
        p.drawImage(QRect(QPoint((size.width() - fit.width()) / 2, (size.height() - fit.height()) / 2), fit), cover);
    }
    drawPlayButton(p, QPointF(size.width() / 2.0, size.height() / 2.0), 24, QColor(255, 255, 255, 215), QColor("#00796e"));
    if (!corner.isEmpty()) {
        QFont font = p.font();
        font.setPointSizeF(9);
        p.setFont(font);
        QRect box = p.fontMetrics().boundingRect(corner).adjusted(-6, -2, 6, 2);
        box.moveBottomRight(QPoint(size.width() - 8, size.height() - 8));
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(0, 0, 0, 150));
        p.drawRoundedRect(box, 4, 4);
        p.setPen(Qt::white);
        p.drawText(box, Qt::AlignCenter, corner);
    }
    return card;
}

// 音频播放条：左边 ▶，右边文件名、进度线和时长（有专辑封面时左边画封面）
static QImage audioCard(const QImage &cover, const QString &title, const QString &detail, qreal ratio)
{
    QSize size(300, 64);
    QImage card(size * ratio, QImage::Format_ARGB32_Premultiplied);
    card.setDevicePixelRatio(ratio);
    card.fill(Qt::transparent);
    QPainter p(&card);
    p.setRenderHint(QPainter::Antialiasing);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor("#ffffff"));
    p.drawRoundedRect(QRectF(0, 0, size.width(), size.height()), 8, 8);
    if (!cover.isNull()) {
        QPainterPath clip;
        clip.addRoundedRect(QRectF(8, 8, 48, 48), 6, 6);
        p.setClipPath(clip);
        p.drawImage(QRect(8, 8, 48, 48), cover.scaled(48, 48, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation));
        p.setClipping(false);
        drawPlayButton(p, QPointF(32, 32), 13, QColor(255, 255, 255, 215), QColor("#00796e"));
    } else {
        drawPlayButton(p, QPointF(32, 32), 20, QColor("#00796e"), Qt::white);
    }
    QFont font = p.font();
    font.setPointSizeF(10);
    font.setBold(true);
    p.setFont(font);
    p.setPen(QColor("#173344"));
    p.drawText(QRect(66, 8, size.width() - 76, 20), Qt::AlignLeft | Qt::AlignVCenter,
               p.fontMetrics().elidedText(title, Qt::ElideMiddle, size.width() - 76));
    p.setPen(Qt::NoPen);
    p.setBrush(QColor("#cfe3e0"));
    p.drawRoundedRect(QRectF(66, 34, size.width() - 76, 4), 2, 2);   // 进度线
    font.setBold(false);
    font.setPointSizeF(8.5);
    p.setFont(font);
    p.setPen(QColor("#5b7280"));
    p.drawText(QRect(66, 40, size.width() - 76, 18), Qt::AlignLeft | Qt::AlignVCenter, detail);
    return card;
}

// 生成预览图（文件已经在本地）：图片用 OpenCV 做缩略图，视频、音频用 FFmpeg 取封面和时长
void MainWindow::makePreview(const QString &hash, const QString &path, const QString &name)
{
    qreal ratio = devicePixelRatioF();
    QImage image;
    if (ImageEditor::isImage(name)) {
        image = ImageEditor::thumbnail(path, int(240 * ratio));
        if (image.isNull())
            return;
        image.setDevicePixelRatio(ratio);
    } else {
        QImage cover;
        double duration = 0;
        MediaDecoder::probe(path, int(320 * ratio), &cover, &duration);
        QString time = duration > 0 ? durationText(duration) : QString();
        if (FileManager::isVideo(name))
            image = videoCard(cover, time, ratio);
        else
            image = audioCard(cover, name, time.isEmpty() ? "点击播放" : time + "  ·  点击播放", ratio);
    }
    previews[hash] = image;
    previewReal[hash] = true;
}

QString MainWindow::previewHtml(const QJsonObject &msg)
{
    QString name = msg["text"].toString();
    QString hash = msg["file"].toString();
    QString id = QString::number(qint64(msg["id"].toDouble()));
    qint64 size = qint64(msg["size"].toDouble());
    bool image = ImageEditor::isImage(name);

    if (!previewReal.value(hash)) {
        QString local = files->cachedPath(hash, name);
        if (!local.isEmpty()) {
            makePreview(hash, local, name);   // 本地有（自己发的、下载过的）：马上生成
        } else if (image && size <= 20 * 1024 * 1024 && !pendingActions.contains(hash)) {
            // 图片不大：自动下载，下载好以后显示缩略图（和聊天软件一样）
            PendingAction pending;
            pending.action = LoadPreview;
            pending.name = name;
            pendingActions[hash].append(pending);
            files->fetch(hash, name);
        }
    }
    if (!previews.contains(hash)) {
        // 占位图：视频是深色卡片，音频是播放条，图片是“图片加载中”
        qreal ratio = devicePixelRatioF();
        if (FileManager::isVideo(name))
            previews[hash] = videoCard(QImage(), FileManager::sizeText(size), ratio);
        else if (FileManager::isAudio(name))
            previews[hash] = audioCard(QImage(), name, FileManager::sizeText(size) + "  ·  点击播放", ratio);
    }

    QString scheme = image ? "lc-image" : "lc-play";
    if (!previews.contains(hash))
        return "<a href=\"" + scheme + ":" + id + "\" style=\"color:#00796e;\">🖼 图片（点击查看）</a>";
    QImage preview = previews.value(hash);
    QString url = "lcprev:" + hash;
    ui->messageView->document()->addResource(QTextDocument::ImageResource, QUrl(url), preview);
    QSizeF shown = preview.deviceIndependentSize();
    return QString("<a href=\"%1:%2\"><img src=\"%3\" width=\"%4\" height=\"%5\"></a>")
        .arg(scheme, id, url).arg(int(shown.width())).arg(int(shown.height()));
}

void MainWindow::onFileClicked()
{
    if (current.isEmpty())
        return;
    if (!loggedIn) {
        ui->notice->setText("未连接服务器，发送失败");
        return;
    }
    QStringList paths = QFileDialog::getOpenFileNames(this, "选择要发送的文件");
    for (int i = 0; i < paths.size(); ++i)
        files->sendFile(current, paths[i]);
}

void MainWindow::onImageClicked()
{
    if (current.isEmpty())
        return;
    QString path = QFileDialog::getOpenFileName(this, "选择要发送的图片", QString(),
                                                "图片 (*.jpg *.jpeg *.png *.webp *.bmp *.gif)");
    if (path.isEmpty())
        return;
    if (QFileInfo(path).suffix().toLower() == "gif") {
        onImageSendRequested(path);   // GIF 动图直接发，编辑会丢掉动画
        return;
    }
    openImageEditor(path, QFileInfo(path).fileName());
}

// 打开图片编辑窗口；点“发送”发给打开窗口时正在聊天的人
void MainWindow::openImageEditor(const QString &path, const QString &name)
{
    ImageEditor *editor = new ImageEditor(path, name, this);
    if (!editor->isLoaded()) {
        delete editor;
        ui->notice->setText("无法打开图片：" + name);
        return;
    }
    editor->setProperty("to", current);
    editor->setSendTarget(current.isEmpty() ? QString() : contacts[current].nick);
    connect(editor, &ImageEditor::sendRequested, this, &MainWindow::onImageSendRequested);
    editor->show();
}

void MainWindow::onImageSendRequested(const QString &path)
{
    QString to = sender() ? sender()->property("to").toString() : current;
    if (to.isEmpty())
        to = current;
    if (to.isEmpty())
        return;
    if (!loggedIn) {
        ui->notice->setText("未连接服务器，发送失败");
        return;
    }
    files->sendFile(to, path);
}

// Ctrl+V 粘贴截图：存成临时 PNG，打开编辑窗口
void MainWindow::pasteImage()
{
    QImage image = QApplication::clipboard()->image();
    if (image.isNull() || current.isEmpty())
        return;
    QString time = QDateTime::currentDateTime().toString("yyyyMMdd_hhmmss");
    QString path = QDir::tempPath() + "/linkchat_paste_" + time + ".png";
    if (!image.save(path, "PNG")) {
        ui->notice->setText("无法保存粘贴的图片");
        return;
    }
    openImageEditor(path, "截图_" + time + ".png");
}

void MainWindow::onLinkClicked(const QUrl &url)
{
    if (current.isEmpty())
        return;
    qint64 id = url.path().toLongLong();
    const Contact &c = contacts[current];
    if (!c.messages.contains(id))
        return;
    QJsonObject msg = c.messages.value(id);
    QString hash = msg["file"].toString();
    QString name = msg["text"].toString();

    PendingAction pending;
    pending.name = name;
    if (url.scheme() == "lc-play") {
        pending.action = PlayFile;
    } else if (url.scheme() == "lc-image") {
        // GIF 用系统看图程序打开（能看动画），其他图片打开编辑窗口
        pending.action = QFileInfo(name).suffix().toLower() == "gif" ? OpenFile : ViewImage;
    } else if (url.scheme() == "lc-open") {
        pending.action = OpenFile;
    } else if (url.scheme() == "lc-save") {
        QString folder = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
        QString target = QFileDialog::getSaveFileName(this, "另存为", folder + "/" + name);
        if (target.isEmpty())
            return;
        pending.action = SaveFile;
        pending.target = target;
    } else {
        return;
    }
    // 先记下要做什么，再去下载；本地已有时 fetch 会马上发出 fileReady
    pendingActions[hash].append(pending);
    files->fetch(hash, name);
}

void MainWindow::onFileStatus(const QString &text)
{
    ui->notice->setText(text);
}

void MainWindow::onFileReady(const QString &hash, const QString &path)
{
    QList<PendingAction> list = pendingActions.take(hash);
    for (int i = 0; i < list.size(); ++i) {
        const PendingAction &p = list[i];
        if (p.action == PlayFile) {
            openPlayer(path, p.name);
        } else if (p.action == ViewImage) {
            openImageEditor(path, p.name);
        } else if (p.action == LoadPreview) {
            // 只是为了显示缩略图，下面统一处理
        } else if (p.action == OpenFile) {
            QDesktopServices::openUrl(QUrl::fromLocalFile(path));   // 用系统默认程序打开
        } else {
            if (QFile::exists(p.target))
                QFile::remove(p.target);
            if (QFile::copy(path, p.target))
                ui->notice->setText("已保存到 " + p.target);
            else
                ui->notice->setText("保存失败：" + p.target);
        }
    }
    // 下载好了：占位图换成真正的缩略图 / 封面，重新显示聊天记录
    if (!list.isEmpty() && !previewReal.value(hash)) {
        QString name = list.first().name;
        if (ImageEditor::isImage(name) || FileManager::isVideo(name) || FileManager::isAudio(name)) {
            makePreview(hash, path, name);
            if (!current.isEmpty())
                renderChat();
        }
    }
}

void MainWindow::onDownloadFailed(const QString &hash, const QString &reason)
{
    pendingActions.remove(hash);
    ui->notice->setText(reason);
}

void MainWindow::openPlayer(const QString &path, const QString &name)
{
    PlayerWindow *player = new PlayerWindow(path, name, this);
    QString error;
    if (!player->start(&error)) {
        delete player;
        ui->notice->setText("无法播放 " + name + "：" + error);
        return;
    }
    player->show();
}

// 输入框里 Enter 发送，Shift+Enter 换行
bool MainWindow::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == ui->inputEdit && event->type() == QEvent::KeyPress) {
        QKeyEvent *key = static_cast<QKeyEvent *>(event);
        bool enter = key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter;
        if (enter && !(key->modifiers() & Qt::ShiftModifier)) {
            onSendClicked();
            return true;
        }
        // Ctrl+V：剪贴板里是图片（截图）就打开图片编辑窗口，是文字就照常粘贴
        if (key->matches(QKeySequence::Paste) && QApplication::clipboard()->mimeData()->hasImage()
            && !QApplication::clipboard()->mimeData()->hasText()) {
            pasteImage();
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

// ---------------------------------------------------------------- 视频通话

void MainWindow::onVideoClicked()
{
    if (current.isEmpty() || call)
        return;
    const Contact &c = contacts[current];
    if (!c.online)
        return;

    QJsonObject request;
    request["cmd"] = "call";
    request["to"] = c.user;
    connection->send(request);

    // 打开视频窗口，显示“正在呼叫”，等对方接听
    call = new CallWindow(connection, c.user, c.nick, true, this);
    connect(call, &CallWindow::closed, this, &MainWindow::onCallWindowClosed);
    connect(call, &CallWindow::snapshotTaken, this, [this](const QString &path) {
        openImageEditor(path, QFileInfo(path).fileName());
    });
    call->show();
    updateHeader();
}

void MainWindow::showIncomingCall(const QString &from, const QString &nick)
{
    closeIncomingCall();
    incomingFrom = from;
    incomingNick = nick;

    QMessageBox *box = new QMessageBox(QMessageBox::Question, "视频来电",
                                       nick + "（@" + from + "）邀请你视频通话",
                                       QMessageBox::NoButton, this);
    box->addButton("接听", QMessageBox::AcceptRole);
    box->addButton("拒绝", QMessageBox::RejectRole);
    box->setAttribute(Qt::WA_DeleteOnClose);
    connect(box, &QMessageBox::finished, this, &MainWindow::onIncomingAnswered);
    incoming = box;
    box->open();          // 不阻塞，聊天界面还能继续用
    QApplication::alert(this);
}

void MainWindow::onIncomingAnswered(int)
{
    QMessageBox *box = qobject_cast<QMessageBox *>(sender());
    if (!box || incomingFrom.isEmpty())
        return; // 对方已经取消了
    bool accepted = box->clickedButton() && box->buttonRole(box->clickedButton()) == QMessageBox::AcceptRole;
    QString from = incomingFrom;
    QString nick = incomingNick;
    incomingFrom.clear();

    QJsonObject reply;
    reply["cmd"] = accepted ? "call_accept" : "call_reject";
    connection->send(reply);
    if (!accepted || call)
        return;

    call = new CallWindow(connection, from, nick, false, this);
    connect(call, &CallWindow::closed, this, &MainWindow::onCallWindowClosed);
    connect(call, &CallWindow::snapshotTaken, this, [this](const QString &path) {
        openImageEditor(path, QFileInfo(path).fileName());
    });
    call->show();
    call->start();
    updateHeader();
}

// 对方取消了呼叫，关掉来电提示框（不再发拒绝）
void MainWindow::closeIncomingCall()
{
    incomingFrom.clear();
    if (incoming)
        incoming->close();
}

void MainWindow::endCall(const QString &reason)
{
    closeIncomingCall();
    if (call)
        call->end(reason);
}

void MainWindow::onCallWindowClosed()
{
    call = nullptr;
    updateHeader();
}

// ---------------------------------------------------------------- 文件保存位置
// 收到的文件下载后保存在这里（保留原文件名）。改了位置以后，之前下载的文件还在原来的地方，照样能打开。

void MainWindow::updateFileDirTip()
{
    ui->fileDirButton->setToolTip("收到的文件保存在：\n" + QDir::toNativeSeparators(FileManager::storageDir()));
}

void MainWindow::onChangeFileDir()
{
    QString dir = QFileDialog::getExistingDirectory(this, "选择文件保存位置", FileManager::storageDir());
    if (dir.isEmpty())
        return;
    // 检查能不能写（比如选了光驱或没有权限的目录）
    QFile test(dir + "/.linkchat_test");
    if (!test.open(QIODevice::WriteOnly)) {
        QMessageBox::warning(this, "文件位置", "这个文件夹不能写入，请换一个：\n" + QDir::toNativeSeparators(dir));
        return;
    }
    test.close();
    test.remove();
    FileManager::setStorageDir(dir);
    updateFileDirTip();
    ui->notice->setText("以后收到的文件保存到 " + QDir::toNativeSeparators(FileManager::storageDir()));
}

void MainWindow::onOpenFileDir()
{
    QString dir = FileManager::storageDir();
    QDir().mkpath(dir);
    QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
}

void MainWindow::onResetFileDir()
{
    FileManager::setStorageDir(QString());
    updateFileDirTip();
    ui->notice->setText("已恢复默认保存位置 " + QDir::toNativeSeparators(FileManager::storageDir()));
}

// ---------------------------------------------------------------- 退出

// 退出登录：告诉服务器作废自动登录令牌，下次打开要输密码
void MainWindow::onLogoutClicked()
{
    if (call)
        call->close();
    reconnectTimer.stop();
    if (loggedIn) {
        QJsonObject logout;
        logout["cmd"] = "logout";
        connection->send(logout);
        connection->closeGracefully();   // 等 logout 发出去再断开
    } else {
        connection->close();
    }
    QSettings settings;
    settings.remove("loginToken");
    emit loggedOut(QString());
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    if (!incomingFrom.isEmpty()) {
        QJsonObject reply;
        reply["cmd"] = "call_reject";
        connection->send(reply);
        closeIncomingCall();
    }
    if (call)
        call->close();
    event->accept();
    emit closed();
}
