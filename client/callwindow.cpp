#include "callwindow.h"
#include "ui_callwindow.h"

#include "connection.h"
#include "filemanager.h"
#include "titlebar.h"

#include <QAudioFormat>
#include <QAudioSink>
#include <QAudioSource>
#include <QBuffer>
#include <QCamera>
#include <QCloseEvent>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QImageReader>
#include <QJsonObject>
#include <QMediaDevices>

#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <vector>

// 视频：480x360，JPEG 质量 60，约每 80 毫秒一帧（每秒约 12 帧）
static const int VideoWidth = 480;
static const int VideoHeight = 360;
static const int FrameInterval = 80;
// 发送缓冲积压超过这么多字节就丢包，控制延迟
static const qint64 VideoBacklog = 64 * 1024;
static const qint64 AudioBacklog = 48 * 1024;   // 约 0.5 秒声音

// 双方使用相同的声音格式：48 kHz、16 位、单声道
static QAudioFormat voiceFormat()
{
    QAudioFormat format;
    format.setSampleRate(48000);
    format.setSampleFormat(QAudioFormat::Int16);
    format.setChannelCount(1);
    return format;
}

// ---------------------------------------------------------------- OpenCV 画面效果
// 摄像头每一帧（480x360）发送前先经过这里，对方看到的就是处理后的画面

static const char *Effects[] = { "原画", "镜像", "美颜", "增亮（暗光）", "黑白", "素描", "卡通", "马赛克" };

static cv::Mat processFrame(const cv::Mat &bgr, int effect)
{
    cv::Mat out;
    if (effect == 1) {                 // 镜像：像照镜子一样左右翻转
        cv::flip(bgr, out, 1);
    } else if (effect == 2) {          // 美颜：双边滤波磨皮（保留边缘），再稍微提亮
        cv::Mat smooth;
        cv::bilateralFilter(bgr, smooth, 9, 40, 7);
        smooth.convertTo(out, -1, 1.05, 10);
    } else if (effect == 3) {          // 增亮：对亮度做 CLAHE（分块自适应直方图均衡），暗处看得清
        cv::Mat lab;
        cv::cvtColor(bgr, lab, cv::COLOR_BGR2Lab);
        std::vector<cv::Mat> channels;
        cv::split(lab, channels);
        cv::Ptr<cv::CLAHE> clahe = cv::createCLAHE(3.0, cv::Size(8, 8));
        clahe->apply(channels[0], channels[0]);
        cv::merge(channels, lab);
        cv::cvtColor(lab, out, cv::COLOR_Lab2BGR);
    } else if (effect == 4) {          // 黑白
        cv::Mat gray;
        cv::cvtColor(bgr, gray, cv::COLOR_BGR2GRAY);
        cv::cvtColor(gray, out, cv::COLOR_GRAY2BGR);
    } else if (effect == 5) {          // 素描：灰度 ÷ 模糊后的反相灰度（“颜色减淡”）
        cv::Mat gray, inverted, blurred, sketch;
        cv::cvtColor(bgr, gray, cv::COLOR_BGR2GRAY);
        cv::bitwise_not(gray, inverted);
        cv::GaussianBlur(inverted, blurred, cv::Size(21, 21), 0);
        cv::bitwise_not(blurred, blurred);
        cv::divide(gray, blurred, sketch, 256.0);
        cv::cvtColor(sketch, out, cv::COLOR_GRAY2BGR);
    } else if (effect == 6) {          // 卡通：颜色减少成几档 + 黑色边线
        cv::Mat gray, edges, color;
        cv::cvtColor(bgr, gray, cv::COLOR_BGR2GRAY);
        cv::medianBlur(gray, gray, 7);
        cv::adaptiveThreshold(gray, edges, 255, cv::ADAPTIVE_THRESH_MEAN_C, cv::THRESH_BINARY, 9, 4);
        cv::bilateralFilter(bgr, color, 7, 60, 7);
        color = color / 48 * 48 + cv::Scalar::all(24);   // 每个颜色分量只留几档
        out = cv::Mat::zeros(bgr.size(), bgr.type());
        color.copyTo(out, edges);                         // 边线处保持黑色
    } else if (effect == 7) {          // 马赛克：缩小再用最近邻放大
        cv::Mat small;
        cv::resize(bgr, small, cv::Size(bgr.cols / 16, bgr.rows / 16), 0, 0, cv::INTER_AREA);
        cv::resize(small, out, bgr.size(), 0, 0, cv::INTER_NEAREST);
    } else {
        out = bgr;
    }
    return out;
}

CallWindow::CallWindow(Connection *conn, const QString &user, const QString &nick,
                       bool outgoing, QWidget *parent)
    : QWidget(parent), ui(new Ui::CallWindow), connection(conn), peerUser(user), state(Waiting),
      camera(nullptr), mic(nullptr), micInput(nullptr), speaker(nullptr), speakerOutput(nullptr)
{
    ui->setupUi(this);
    setWindowFlag(Qt::Window);              // 有父窗口，但显示为独立窗口
    setAttribute(Qt::WA_DeleteOnClose);     // 关闭后自动删除
    ui->titleBar->setup("与 " + nick + " 视频通话", true, true); // 点 × 等于挂断
    ui->peerName->setText(nick);
    ui->statusLabel->setText(outgoing ? "正在呼叫，等待对方接听…" : "正在连接…");
    ui->peerVideo->setText("等待对方接听");
    for (int i = 0; i < int(sizeof(Effects) / sizeof(Effects[0])); ++i)
        ui->effectCombo->addItem(Effects[i]);
    ui->snapshotButton->setEnabled(false);
    connect(ui->snapshotButton, &QPushButton::clicked, this, &CallWindow::onSnapshot);
    ui->localVideo->setText("摄像头未开启");
    ui->cameraButton->setEnabled(false);
    ui->micButton->setEnabled(false);

    connect(ui->cameraButton, &QPushButton::clicked, this, &CallWindow::onCameraClicked);
    connect(ui->micButton, &QPushButton::clicked, this, &CallWindow::onMicClicked);
    connect(ui->hangupButton, &QPushButton::clicked, this, &QWidget::close);

    capture.setVideoSink(&sink);
    connect(&sink, &QVideoSink::videoFrameChanged, this, &CallWindow::onFrame);

    ringTimer.setSingleShot(true);
    connect(&ringTimer, &QTimer::timeout, this, &CallWindow::onRingTimeout);
    if (outgoing)
        ringTimer.start(30000);
    connect(&clock, &QTimer::timeout, this, &CallWindow::onTick);
}

CallWindow::~CallWindow()
{
    stopMedia();
    delete ui;
}

QString CallWindow::peer() const
{
    return peerUser;
}

void CallWindow::start()
{
    if (state != Waiting)
        return;
    state = Active;
    ringTimer.stop();
    callTime.start();
    clock.start(1000);
    onTick();
    ui->peerVideo->setText("对方未开视频");
    ui->cameraButton->setEnabled(true);
    ui->micButton->setEnabled(true);
    // 接通后自动打开摄像头和麦克风
    cameraOn(true);
    micOn(true);
}

void CallWindow::end(const QString &reason)
{
    if (state == Ended)
        return;
    state = Ended;
    stopMedia();
    ringTimer.stop();
    clock.stop();
    ui->statusLabel->setText(reason);
    ui->cameraButton->setEnabled(false);
    ui->micButton->setEnabled(false);
    ui->hangupButton->setText("关闭");
    QTimer::singleShot(1500, this, &QWidget::close); // 1.5 秒后自动关闭
}

// 用户点挂断或关窗口：通知服务器
void CallWindow::closeEvent(QCloseEvent *event)
{
    if (state != Ended) {
        QJsonObject obj;
        obj["cmd"] = "call_end";
        connection->send(obj);
        state = Ended;
    }
    stopMedia();
    event->accept();
    emit closed();
}

void CallWindow::onRingTimeout()
{
    if (state != Waiting)
        return;
    QJsonObject obj;
    obj["cmd"] = "call_end";
    connection->send(obj);
    end("对方无人接听");
}

void CallWindow::onTick()
{
    qint64 seconds = callTime.elapsed() / 1000;
    ui->statusLabel->setText(QString("通话中  %1:%2")
                                 .arg(seconds / 60, 2, 10, QChar('0'))
                                 .arg(seconds % 60, 2, 10, QChar('0')));
}

void CallWindow::stopMedia()
{
    cameraOn(false);
    micOn(false);
    playAudio(QByteArray());
}

// 告诉对方我的摄像头、麦克风是否开着
void CallWindow::sendState()
{
    if (state != Active)
        return;
    QJsonObject obj;
    obj["cmd"] = "media_state";
    obj["video"] = camera != nullptr;
    obj["audio"] = mic != nullptr;
    connection->send(obj);
}

void CallWindow::setPeerState(bool video, bool audio)
{
    if (!video) {
        ui->peerVideo->setPixmap(QPixmap());
        ui->peerVideo->setText("对方未开视频");
    }
    if (!audio)
        playAudio(QByteArray());
}

// ---------------------------------------------------------------- 摄像头

void CallWindow::onCameraClicked(bool on)
{
    cameraOn(on);
}

void CallWindow::cameraOn(bool on)
{
    if (on) {
        if (camera || state != Active)
            return;
        ui->notice->clear();
        QCameraDevice device = QMediaDevices::defaultVideoInput();
        if (device.isNull()) {
            ui->notice->setText("未找到摄像头");
            ui->cameraButton->setChecked(false);
            return;
        }
        camera = new QCamera(device, this);
        connect(camera, &QCamera::errorOccurred, this, &CallWindow::onCameraError);
        capture.setCamera(camera);
        frameTime.invalidate();
        camera->start();
        ui->cameraButton->setChecked(true);
        ui->cameraButton->setText("关闭视频");
        sendState();
    } else {
        if (camera) {
            camera->disconnect(this);
            capture.setCamera(nullptr);
            camera->stop();
            camera->deleteLater();
            camera = nullptr;
            sendState();
        }
        ui->localVideo->setPixmap(QPixmap());
        ui->localVideo->setText("摄像头未开启");
        ui->cameraButton->setChecked(false);
        ui->cameraButton->setText("开启视频");
    }
}

void CallWindow::onCameraError()
{
    ui->notice->setText("摄像头无法使用");
    cameraOn(false);
}

void CallWindow::onFrame(const QVideoFrame &frame)
{
    if (!camera || !frame.isValid())
        return;
    // 控制帧率
    if (frameTime.isValid() && frameTime.elapsed() < FrameInterval)
        return;
    frameTime.start();

    QImage image = frame.toImage().scaled(VideoWidth, VideoHeight, Qt::KeepAspectRatio);
    if (image.isNull())
        return;
    int effect = ui->effectCombo->currentIndex();
    if (effect > 0) {
        // QImage -> cv::Mat（共用同一块内存，不复制），处理完写回同一块内存
        image = image.convertToFormat(QImage::Format_RGB888);
        cv::Mat rgb(image.height(), image.width(), CV_8UC3, image.bits(), size_t(image.bytesPerLine()));
        cv::Mat bgr;
        cv::cvtColor(rgb, bgr, cv::COLOR_RGB2BGR);
        cv::Mat result = processFrame(bgr, effect);
        cv::cvtColor(result, rgb, cv::COLOR_BGR2RGB);
    }
    showImage(ui->localVideo, image);

    QBuffer jpg;
    jpg.open(QIODevice::WriteOnly);
    if (image.save(&jpg, "JPEG", 60))
        connection->sendMedia(Protocol::Video, jpg.data(), VideoBacklog);
}

void CallWindow::showVideo(const QByteArray &jpeg)
{
    if (state != Active)
        return;
    QBuffer buffer;
    buffer.setData(jpeg);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer, "JPEG");
    QSize size = reader.size();
    // 只接受合理大小的图片，防止恶意数据占用大量内存
    if (size.isValid() && size.width() <= 1280 && size.height() <= 960) {
        QImage image = reader.read();
        if (image.isNull())
            return;
        peerImage = image;
        ui->snapshotButton->setEnabled(true);
        showImage(ui->peerVideo, image);
    }
}

// 截图：用 OpenCV 把对方当前画面存成 PNG（放在“文件位置”里），再交给主窗口打开图片编辑窗口
void CallWindow::onSnapshot()
{
    if (peerImage.isNull())
        return;
    QImage image = peerImage.convertToFormat(QImage::Format_RGB888);
    cv::Mat rgb(image.height(), image.width(), CV_8UC3, image.bits(), size_t(image.bytesPerLine()));
    cv::Mat bgr;
    cv::cvtColor(rgb, bgr, cv::COLOR_RGB2BGR);
    std::vector<uchar> png;
    if (!cv::imencode(".png", bgr, png)) {
        ui->notice->setText("截图失败");
        return;
    }
    QString dir = FileManager::storageDir();
    QDir().mkpath(dir);
    QString name = "通话截图_" + QDateTime::currentDateTime().toString("yyyyMMdd_hhmmss") + ".png";
    QString path = FileManager::freeName(dir, name);
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)
        || file.write(reinterpret_cast<const char *>(png.data()), qint64(png.size())) != qint64(png.size())) {
        ui->notice->setText("截图保存失败：" + QDir::toNativeSeparators(path));
        return;
    }
    file.close();
    ui->notice->setText("截图已保存：" + QDir::toNativeSeparators(path));
    emit snapshotTaken(path);
}


void CallWindow::showImage(QLabel *label, const QImage &image)
{
    if (image.isNull())
        return;
    label->setPixmap(QPixmap::fromImage(
        image.scaled(label->size(), Qt::KeepAspectRatio, Qt::SmoothTransformation)));
}

// ---------------------------------------------------------------- 麦克风和扬声器

void CallWindow::onMicClicked(bool on)
{
    micOn(on);
}

void CallWindow::micOn(bool on)
{
    if (on) {
        if (mic || state != Active)
            return;
        ui->notice->clear();
        QAudioDevice device = QMediaDevices::defaultAudioInput();
        if (device.isNull() || !device.isFormatSupported(voiceFormat())) {
            ui->notice->setText(device.isNull() ? "未找到麦克风" : "麦克风不支持 48kHz 单声道");
            ui->micButton->setChecked(false);
            return;
        }
        mic = new QAudioSource(device, voiceFormat(), this);
        micInput = mic->start();
        if (!micInput) {
            ui->notice->setText("麦克风无法启动");
            micOn(false);
            return;
        }
        connect(micInput, &QIODevice::readyRead, this, &CallWindow::onMicData);
        ui->micButton->setChecked(true);
        ui->micButton->setText("关闭麦克风");
        sendState();
    } else {
        if (mic) {
            mic->stop();
            mic->deleteLater();
            mic = nullptr;
            micInput = nullptr;
            sendState();
        }
        ui->micButton->setChecked(false);
        ui->micButton->setText("开启麦克风");
    }
}

void CallWindow::onMicData()
{
    if (!micInput)
        return;
    QByteArray pcm = micInput->readAll();
    if (!pcm.isEmpty() && state == Active)
        connection->sendMedia(Protocol::Audio, pcm, AudioBacklog);
}

// 播放对方的声音；传入空数据表示停止播放
void CallWindow::playAudio(const QByteArray &pcm)
{
    if (pcm.isEmpty()) {
        if (speaker) {
            speaker->stop();
            speaker->deleteLater();
            speaker = nullptr;
            speakerOutput = nullptr;
        }
        return;
    }
    if (state != Active)
        return;
    if (!speaker) {
        speaker = new QAudioSink(voiceFormat(), this);
        speaker->setBufferSize(48000 * 2 / 5); // 0.4 秒缓冲
        speakerOutput = speaker->start();
        if (!speakerOutput)
            ui->notice->setText("扬声器无法启动");
    }
    if (speakerOutput)
        speakerOutput->write(pcm);
}
