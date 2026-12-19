#pragma once

#include <QElapsedTimer>
#include <QMediaCaptureSession>
#include <QTimer>
#include <QVideoFrame>
#include <QVideoSink>
#include <QWidget>

class Connection;
class QAudioSink;
class QAudioSource;
class QCamera;
class QLabel;
namespace Ui { class CallWindow; }

// 视频通话窗口。在聊天界面点“视频通话”或接听来电时才打开。
// 摄像头画面压成 JPEG、麦克风声音（PCM）通过服务器转发给对方。
class CallWindow : public QWidget
{
    Q_OBJECT

public:
    CallWindow(Connection *connection, const QString &peerUser, const QString &peerNick,
               bool outgoing, QWidget *parent = nullptr);
    ~CallWindow();

    QString peer() const;
    void start();                          // 对方接听后开始通话
    void end(const QString &reason);       // 对方挂断/拒绝/断线，显示原因后关闭
    void showVideo(const QByteArray &jpeg);
    void playAudio(const QByteArray &pcm);
    void setPeerState(bool video, bool audio);

signals:
    void closed();
    void snapshotTaken(const QString &path);   // 截图保存好了（主窗口打开图片编辑窗口）

protected:
    void closeEvent(QCloseEvent *event) override;

private slots:
    void onCameraClicked(bool on);
    void onMicClicked(bool on);
    void onFrame(const QVideoFrame &frame);   // 摄像头来了一帧
    void onMicData();                         // 麦克风有新数据
    void onCameraError();
    void onRingTimeout();                     // 呼叫 30 秒没人接
    void onTick();                            // 每秒刷新通话时长
    void onSnapshot();                        // 截下对方画面

private:
    enum State { Waiting, Active, Ended };

    void cameraOn(bool on);
    void micOn(bool on);
    void sendState();
    void stopMedia();
    void showImage(QLabel *label, const QImage &image);

    Ui::CallWindow *ui;
    Connection *connection;
    QString peerUser;
    State state;

    QTimer ringTimer;
    QTimer clock;
    QElapsedTimer callTime;

    QCamera *camera;
    QMediaCaptureSession capture;
    QVideoSink sink;
    QElapsedTimer frameTime;
    QImage peerImage;                         // 对方最新的一帧（截图用）

    QAudioSource *mic;
    QIODevice *micInput;
    QAudioSink *speaker;
    QIODevice *speakerOutput;
};
