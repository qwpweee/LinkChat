#pragma once

#include <QByteArray>
#include <QElapsedTimer>
#include <QString>
#include <QTimer>
#include <QWidget>

class MediaDecoder;
class QDialog;
class QLabel;
class QPlainTextEdit;
namespace Ui { class PlayerWindow; }

// 用 Windows 自带的 waveOut 接口（winmm.dll）播放 PCM 声音，不用 Qt 的 QAudioSink。
//
// 原理：准备好几块缓冲（WAVEHDR），每块装一小段声音，用 waveOutWrite 交给声卡；
// 声卡播完一块会把它标记为 WHDR_DONE，我们再往这块里装新的声音。
// 已经播到哪里用 waveOutGetPosition 查（字节数），用来算音画同步的时钟。
class WaveAudio
{
public:
    WaveAudio();
    ~WaveAudio();

    bool open(int sampleRate, int channels);   // 16 位 PCM
    void close();
    bool isOpen() const;
    qint64 bytesFree() const;                  // 现在最多还能写多少字节
    qint64 write(const char *data, qint64 size);
    double buffered() const;                   // 已写入、还没播出来的声音有几秒
    void pause();
    void resume();
    void reset();                              // 丢掉所有没播的声音（seek 时用）
    void setVolume(double volume);             // 0~1，写入时把采样值乘上它

private:
    struct Device;    // Windows 的类型放在 .cpp 里，免得 windows.h 的宏影响其他文件
    Device *d;
};

// 音视频播放窗口。
//
// MediaDecoder 在后台线程解码；这个窗口每 10 毫秒（onTick）做三件事：
//   1. 把解出来的声音写给 waveOut（声卡）
//   2. 算出“现在播放到第几秒”（clock）：
//      有声音时以声音为准 = 已写给声卡的声音的结束时间 - 声卡里还没播完的时长；
//      没有声音时用系统时钟
//   3. 取出时间 <= clock 的画面显示（画面跟着声音走，这就是音画同步）
class PlayerWindow : public QWidget
{
    Q_OBJECT

public:
    PlayerWindow(const QString &path, const QString &name, QWidget *parent = nullptr);
    ~PlayerWindow();

    // 打开文件并开始播放；文件无法播放时返回 false 和原因
    bool start(QString *error);

protected:
    void keyPressEvent(QKeyEvent *event) override;   // 空格暂停，← → 快退快进 5 秒

private slots:
    void onTick();
    void onPlayClicked();
    void onSliderReleased();
    void onSliderAction(int action);
    void onVolumeChanged(int value);
    void onVideoDoubleClicked();
    void onFilterChanged(int index);    // 选了一个内置滤镜
    void onEditShader();                // 打开着色器编辑窗口
    void onApplyShader();               // 编辑窗口里点“应用”
    void onFfmpegFilterChanged(int index);   // 选了 FFmpeg 滤镜（libavfilter）

private:
    void seekTo(double seconds);
    void setPaused(bool pause);
    void feedAudio();
    double bufferedAudio() const;     // 声卡里还没播完的声音有几秒
    void updateTime();
    static QString timeText(double seconds);

    Ui::PlayerWindow *ui;
    QString path;
    QString name;
    MediaDecoder *decoder;
    WaveAudio audio;           // 没有声音或没有声卡时没有打开
    double volume;
    int bytesPerSecond;
    int frameBytes;            // 一个采样（所有声道）几个字节

    QTimer timer;
    QElapsedTimer wall;
    qint64 lastWall;
    int serial;                // 当前播放的序号（seek 后变化）
    bool paused;
    bool ended;
    bool started;              // seek 之后是否已经有数据了（没数据时时钟不走）
    bool refreshFrame;         // 暂停时换了 FFmpeg 滤镜：重新解码当前画面显示一次
    QString lastFfmpegFilter;  // 上一个能用的 FFmpeg 滤镜（自定义写错时恢复用）
    double clock;              // 当前播放位置（秒）
    double duration;
    QByteArray pending;        // 声卡暂时放不下的声音
    double pendingPts;
    double writtenEnd;         // 已经写给声卡的声音，播到第几秒结束

    // 着色器编辑窗口
    QDialog *shaderDialog;
    QPlainTextEdit *shaderEdit;
    QLabel *shaderMessage;
};
