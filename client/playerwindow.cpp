#include "playerwindow.h"
#include "ui_playerwindow.h"

#include "mediadecoder.h"
#include "titlebar.h"

#include <QDialog>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QVBoxLayout>

// windows.h 放在 Qt 头文件后面；NOMINMAX：不要定义 min/max 宏，免得和 qMin/std::min 冲突
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmsystem.h>

// ================================================================ WaveAudio：waveOut 播放 PCM

static const int BlockCount = 12;     // 12 块缓冲
static const int BlockMs = 25;        // 每块 25 毫秒，一共 0.3 秒

struct WaveAudio::Device {
    HWAVEOUT handle;
    WAVEHDR headers[BlockCount];
    QByteArray blocks[BlockCount];    // 每块缓冲的内存
    int blockBytes;
    int bytesPerSecond;
    int frameBytes;                   // 一个采样（所有声道）几个字节
    qint64 written;                   // 上次 reset 以后一共写了多少字节
    double volume;
};

WaveAudio::WaveAudio() : d(nullptr)
{
}

WaveAudio::~WaveAudio()
{
    close();
}

bool WaveAudio::open(int sampleRate, int channels)
{
    close();
    // 声音格式：PCM，16 位
    WAVEFORMATEX format;
    memset(&format, 0, sizeof(format));
    format.wFormatTag = WAVE_FORMAT_PCM;
    format.nChannels = WORD(channels);
    format.nSamplesPerSec = DWORD(sampleRate);
    format.wBitsPerSample = 16;
    format.nBlockAlign = WORD(channels * 2);
    format.nAvgBytesPerSec = DWORD(sampleRate * channels * 2);

    HWAVEOUT handle = nullptr;
    // WAVE_MAPPER：系统默认的播放设备；CALLBACK_NULL：不用回调，我们自己查缓冲的状态
    if (waveOutOpen(&handle, WAVE_MAPPER, &format, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR)
        return false;

    d = new Device;
    d->handle = handle;
    d->frameBytes = channels * 2;
    d->bytesPerSecond = sampleRate * d->frameBytes;
    d->blockBytes = d->bytesPerSecond * BlockMs / 1000 / d->frameBytes * d->frameBytes;
    d->written = 0;
    d->volume = 1.0;
    for (int i = 0; i < BlockCount; ++i) {
        d->blocks[i].resize(d->blockBytes);
        memset(&d->headers[i], 0, sizeof(WAVEHDR));
    }
    return true;
}

void WaveAudio::close()
{
    if (!d)
        return;
    waveOutReset(d->handle);   // 停止播放，所有缓冲都标记为播完
    for (int i = 0; i < BlockCount; ++i) {
        if (d->headers[i].dwFlags & WHDR_PREPARED)
            waveOutUnprepareHeader(d->handle, &d->headers[i], sizeof(WAVEHDR));
    }
    waveOutClose(d->handle);
    delete d;
    d = nullptr;
}

bool WaveAudio::isOpen() const
{
    return d != nullptr;
}

// 不在声卡队列里的缓冲块都可以用
qint64 WaveAudio::bytesFree() const
{
    if (!d)
        return 0;
    qint64 free = 0;
    for (int i = 0; i < BlockCount; ++i) {
        if (!(d->headers[i].dwFlags & WHDR_INQUEUE))
            free += d->blockBytes;
    }
    return free;
}

qint64 WaveAudio::write(const char *data, qint64 size)
{
    if (!d)
        return 0;
    qint64 done = 0;
    for (int i = 0; i < BlockCount && done < size; ++i) {
        WAVEHDR &header = d->headers[i];
        if (header.dwFlags & WHDR_INQUEUE)
            continue;   // 这块还在播
        if (header.dwFlags & WHDR_PREPARED)
            waveOutUnprepareHeader(d->handle, &header, sizeof(WAVEHDR));

        int count = int(qMin(qint64(d->blockBytes), size - done));
        count -= count % d->frameBytes;
        if (count <= 0)
            break;
        // 复制进缓冲块，顺便调音量（16 位采样乘以音量）
        qint16 *out = reinterpret_cast<qint16 *>(d->blocks[i].data());
        const qint16 *in = reinterpret_cast<const qint16 *>(data + done);
        for (int k = 0; k < count / 2; ++k)
            out[k] = qint16(in[k] * d->volume);

        header.lpData = d->blocks[i].data();
        header.dwBufferLength = DWORD(count);
        header.dwFlags = 0;
        waveOutPrepareHeader(d->handle, &header, sizeof(WAVEHDR));
        waveOutWrite(d->handle, &header, sizeof(WAVEHDR));   // 交给声卡，排在前面的后面播
        done += count;
        d->written += count;
    }
    return done;
}

// 还没播出来的 = 写进去的 - 已经播放的位置
double WaveAudio::buffered() const
{
    if (!d)
        return 0;
    MMTIME time;
    memset(&time, 0, sizeof(time));
    time.wType = TIME_BYTES;
    if (waveOutGetPosition(d->handle, &time, sizeof(time)) != MMSYSERR_NOERROR)
        return 0;
    qint64 played = 0;
    if (time.wType == TIME_BYTES)
        played = time.u.cb;
    else if (time.wType == TIME_SAMPLES)   // 有的设备不支持按字节，只给采样数
        played = qint64(time.u.sample) * d->frameBytes;
    else
        return 0;
    return qMax(qint64(0), d->written - played) / double(d->bytesPerSecond);
}

void WaveAudio::pause()
{
    if (d)
        waveOutPause(d->handle);
}

void WaveAudio::resume()
{
    if (d)
        waveOutRestart(d->handle);
}

void WaveAudio::reset()
{
    if (!d)
        return;
    waveOutReset(d->handle);   // 丢掉没播的声音，播放位置回到 0
    d->written = 0;
}

void WaveAudio::setVolume(double volume)
{
    if (d)
        d->volume = qBound(0.0, volume, 1.0);
}

// ================================================================ PlayerWindow

// FFmpeg 滤镜（libavfilter），写法和 ffmpeg 命令行的 -vf 参数一样
struct FfmpegPreset {
    const char *name;
    const char *filter;
};

static const FfmpegPreset FfmpegPresets[] = {
    { "不使用", "" },
    { "水平翻转（镜像）", "hflip" },
    { "垂直翻转（倒过来）", "vflip" },
    { "顺时针旋转 90°", "transpose=1" },
    { "逆时针旋转 90°", "transpose=2" },
    { "旋转 180°", "hflip,vflip" },
    { "缩小到一半", "scale=iw/2:ih/2" },
    { "缩放到 640 宽", "scale=640:-2" },
    { "亮度 / 对比度 / 饱和度", "eq=brightness=0.06:contrast=1.25:saturation=1.4" },
    { "去色（灰度）", "hue=s=0" },
    { "降噪", "hqdn3d=4:3:6:4" },
    { "锐化", "unsharp=5:5:1.2" },
    { "左右对称", "crop=iw/2:ih:0:0,split[a][b];[b]hflip[c];[a][c]hstack" },
    { "加白边", "pad=iw+40:ih+40:20:20:white" },
};
static const int FfmpegPresetCount = int(sizeof(FfmpegPresets) / sizeof(FfmpegPresets[0]));

PlayerWindow::PlayerWindow(const QString &filePath, const QString &fileName, QWidget *parent)
    : QWidget(parent), ui(new Ui::PlayerWindow), path(filePath), name(fileName),
      decoder(new MediaDecoder(this)), volume(0.8), bytesPerSecond(0), frameBytes(4), lastWall(0),
      serial(0), paused(false), ended(false), started(false), refreshFrame(false), clock(0), duration(0),
      pendingPts(0), writtenEnd(0), shaderDialog(nullptr), shaderEdit(nullptr), shaderMessage(nullptr)
{
    ui->setupUi(this);
    setWindowFlag(Qt::Window);              // 有父窗口，但显示为独立窗口
    setAttribute(Qt::WA_DeleteOnClose);
    ui->titleBar->setup(name, true, true);
    ui->videoView->setText("正在打开…");

    // 着色器滤镜（OpenGL）：内置的 + 最后一项“自定义”
    for (int i = 0; i < VideoWidget::presetCount(); ++i)
        ui->filterCombo->addItem(VideoWidget::presetName(i));
    ui->filterCombo->addItem("自定义");
    // FFmpeg 滤镜：内置的 + “自定义…”
    for (int i = 0; i < FfmpegPresetCount; ++i)
        ui->ffmpegCombo->addItem(QString::fromUtf8(FfmpegPresets[i].name));
    ui->ffmpegCombo->addItem("自定义…");

    connect(&timer, &QTimer::timeout, this, &PlayerWindow::onTick);
    connect(ui->playButton, &QPushButton::clicked, this, &PlayerWindow::onPlayClicked);
    connect(ui->videoView, &VideoWidget::clicked, this, &PlayerWindow::onPlayClicked);
    connect(ui->videoView, &VideoWidget::doubleClicked, this, &PlayerWindow::onVideoDoubleClicked);
    connect(ui->positionSlider, &QSlider::sliderReleased, this, &PlayerWindow::onSliderReleased);
    connect(ui->positionSlider, &QSlider::actionTriggered, this, &PlayerWindow::onSliderAction);
    connect(ui->volumeSlider, &QSlider::valueChanged, this, &PlayerWindow::onVolumeChanged);
    connect(ui->filterCombo, QOverload<int>::of(&QComboBox::activated), this, &PlayerWindow::onFilterChanged);
    connect(ui->shaderButton, &QPushButton::clicked, this, &PlayerWindow::onEditShader);
    connect(ui->ffmpegCombo, QOverload<int>::of(&QComboBox::activated), this, &PlayerWindow::onFfmpegFilterChanged);
}

PlayerWindow::~PlayerWindow()
{
    timer.stop();
    audio.close();
    delete decoder;   // 析构时会停止解码线程
    delete ui;
}

bool PlayerWindow::start(QString *error)
{
    // 1. 声音格式：48000Hz 双声道 16 位（Windows 的混音器会转换成声卡要的格式）
    const int rate = 48000;
    const int channels = 2;

    // 2. 打开文件（解码器会把声音转换成上面的格式）
    if (!decoder->open(path, rate, channels, error))
        return false;
    duration = decoder->duration();

    // 3. 有声音才打开 waveOut；没有声卡时打开失败，就只放画面
    if (decoder->hasAudio() && audio.open(rate, channels)) {
        frameBytes = channels * 2;
        bytesPerSecond = rate * frameBytes;
        volume = ui->volumeSlider->value() / 100.0;
        audio.setVolume(volume);
    }
    if (!decoder->hasVideo()) {
        ui->videoView->setText(QString::fromUtf8("♪  ") + name);   // 纯音频
        ui->filterCombo->setEnabled(false);
        ui->shaderButton->setEnabled(false);
        ui->ffmpegCombo->setEnabled(false);
    } else {
        ui->videoView->setText(QString());
    }
    ui->volumeSlider->setEnabled(audio.isOpen());

    // 4. 进度条：单位毫秒；不知道总时长就不能拖
    ui->positionSlider->setRange(0, int(duration * 1000));
    ui->positionSlider->setPageStep(10000);
    ui->positionSlider->setEnabled(duration > 0);

    // 窗口大小跟视频比例差不多
    if (decoder->hasVideo()) {
        QSize video = decoder->videoSize().scaled(960, 540, Qt::KeepAspectRatio);
        resize(qMax(video.width(), 640), video.height() + 130);
    } else {
        resize(640, 320);
    }

    decoder->start();   // 开始后台解码
    wall.start();
    lastWall = 0;
    timer.start(10);
    updateTime();
    return true;
}

// ---------------------------------------------------------------- 播放循环

void PlayerWindow::onTick()
{
    // 状态栏：硬件/软件解码，或者 FFmpeg 滤镜的错误
    QString info = decoder->filterError();
    if (info.isEmpty())
        info = decoder->decoderName();
    if (ui->decoderLabel->text() != info) {
        ui->decoderLabel->setText(info);
        ui->decoderLabel->setToolTip(info);
    }

    if (paused) {
        // 暂停时换了 FFmpeg 滤镜：把当前位置重新解出来的画面显示一下
        MediaDecoder::VideoFrame frame;
        if (refreshFrame && decoder->takeVideo(clock + 0.1, serial, &frame)) {
            ui->videoView->setFrame(frame);
            refreshFrame = false;
        }
        return;
    }
    qint64 now = wall.elapsed();
    double passed = (now - lastWall) / 1000.0;
    lastWall = now;

    if (!started && decoder->ready(serial))
        started = true;    // seek 后第一批数据到了，时钟开始走

    // 1. 喂声音
    feedAudio();

    // 2. 算时钟
    double buffered = bufferedAudio();
    if (audio.isOpen() && buffered > 0.05) {
        double audioClock = writtenEnd - buffered;
        if (audioClock > clock)
            clock = audioClock;   // 以声音为准（只往前走，不倒退）
    } else if (started) {
        clock += passed;          // 没有声音、或者声音暂时断了：用系统时钟
    }

    // 3. 显示到时间的画面
    MediaDecoder::VideoFrame frame;
    if (decoder->hasVideo() && decoder->takeVideo(clock, serial, &frame))
        ui->videoView->setFrame(frame);

    // 4. 播完了
    if (decoder->atEnd(serial) && pending.isEmpty() && buffered < 0.02) {
        ended = true;
        setPaused(true);
        ui->playButton->setText("重播");
        if (duration > 0)
            clock = duration;
    }
    updateTime();
}

void PlayerWindow::feedAudio()
{
    if (!audio.isOpen())
        return;
    while (true) {
        if (pending.isEmpty()) {
            MediaDecoder::AudioChunk chunk;
            if (!decoder->takeAudio(serial, &chunk))
                return;   // 暂时没有了
            double length = chunk.pcm.size() / double(bytesPerSecond);
            if (started && chunk.pts + length < clock - 0.05)
                continue; // 已经过了这段的时间（比如声音断过），丢掉
            pending = chunk.pcm;
            pendingPts = chunk.pts;
        }
        qint64 count = qMin(audio.bytesFree(), qint64(pending.size()));
        count -= count % frameBytes;   // 按整个采样写，不能把一个采样切开
        if (count <= 0)
            return;   // 声卡缓冲满了，下次再写
        qint64 written = audio.write(pending.constData(), count);
        if (written <= 0)
            return;
        pending.remove(0, int(written));
        pendingPts += written / double(bytesPerSecond);
        writtenEnd = pendingPts;
    }
}

double PlayerWindow::bufferedAudio() const
{
    return audio.buffered();
}

// ---------------------------------------------------------------- 控制

void PlayerWindow::setPaused(bool pause)
{
    paused = pause;
    ui->playButton->setText(paused ? "播放" : "暂停");
    if (paused)
        audio.pause();    // 声卡暂停，缓冲里的声音保留
    else
        audio.resume();
    lastWall = wall.elapsed();  // 暂停的这段时间不算
}

void PlayerWindow::onPlayClicked()
{
    if (ended) {
        seekTo(0);   // 播完了，从头再播
        setPaused(false);
        return;
    }
    setPaused(!paused);
}

void PlayerWindow::seekTo(double seconds)
{
    if (duration > 0)
        seconds = qBound(0.0, seconds, duration);
    else
        seconds = qMax(0.0, seconds);
    serial = decoder->seek(seconds);
    clock = seconds;
    writtenEnd = seconds;
    pending.clear();
    started = false;
    ended = false;
    // 丢掉声卡里旧位置的声音
    audio.reset();
    if (paused)
        audio.pause();
    if (!paused)
        ui->playButton->setText("暂停");
    updateTime();
}

// 拖动进度条松开时跳转
void PlayerWindow::onSliderReleased()
{
    seekTo(ui->positionSlider->value() / 1000.0);
}

// 点击进度条空白处（前进/后退 10 秒）
void PlayerWindow::onSliderAction(int action)
{
    if (action == QAbstractSlider::SliderPageStepAdd || action == QAbstractSlider::SliderPageStepSub)
        seekTo(ui->positionSlider->sliderPosition() / 1000.0);
}

void PlayerWindow::onVolumeChanged(int value)
{
    volume = value / 100.0;
    audio.setVolume(volume);   // 之后写进声卡的声音生效（缓冲只有 0.3 秒，马上就听得出来）
}

void PlayerWindow::onVideoDoubleClicked()
{
    ui->titleBar->toggleMaximize();
}

void PlayerWindow::keyPressEvent(QKeyEvent *event)
{
    if (event->key() == Qt::Key_Space)
        onPlayClicked();
    else if (event->key() == Qt::Key_Left)
        seekTo(clock - 5);
    else if (event->key() == Qt::Key_Right && duration > 0)
        seekTo(clock + 5);
    else
        QWidget::keyPressEvent(event);
}

// ---------------------------------------------------------------- 着色器滤镜（OpenGL）

void PlayerWindow::onFilterChanged(int index)
{
    if (index >= VideoWidget::presetCount()) {
        onEditShader();   // 选了“自定义”：打开编辑窗口
        return;
    }
    QString code = VideoWidget::presetCode(index);
    QString error;
    ui->videoView->setFilter(code, &error);   // 内置滤镜一定能编译
    if (shaderEdit) {
        shaderEdit->setPlainText(code);
        shaderMessage->setText("已切换到“" + VideoWidget::presetName(index) + "”");
    }
}

// 着色器编辑窗口：改完点“应用”马上生效，写错了显示编译错误，画面继续用原来的滤镜
void PlayerWindow::onEditShader()
{
    if (!shaderDialog) {
        shaderDialog = new QDialog(this);
        shaderDialog->setWindowTitle("编辑着色器（GLSL）");
        shaderDialog->resize(620, 520);
        QVBoxLayout *layout = new QVBoxLayout(shaderDialog);

        QLabel *help = new QLabel(shaderDialog);
        help->setWordWrap(true);
        help->setTextFormat(Qt::PlainText);
        help->setText("写一个函数 vec4 effect(vec2 uv)，返回画面上 uv 这个点（0~1）的颜色。可以用：\n"
                      "  vec3 videoColor(vec2 uv)   取视频上某点的颜色\n"
                      "  uTexel   一个像素的大小（vec2），取旁边的像素：videoColor(uv + vec2(uTexel.x, 0.0))\n"
                      "  uTime    经过的秒数（float），用了它画面会一直刷新，可以做动画");
        layout->addWidget(help);

        shaderEdit = new QPlainTextEdit(shaderDialog);
        shaderEdit->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        shaderEdit->setLineWrapMode(QPlainTextEdit::NoWrap);
        shaderEdit->setTabStopDistance(32);
        layout->addWidget(shaderEdit, 1);

        shaderMessage = new QLabel(shaderDialog);
        shaderMessage->setWordWrap(true);
        shaderMessage->setTextFormat(Qt::PlainText);
        shaderMessage->setTextInteractionFlags(Qt::TextSelectableByMouse);
        layout->addWidget(shaderMessage);

        QHBoxLayout *buttons = new QHBoxLayout;
        buttons->addStretch(1);
        QPushButton *close = new QPushButton("关闭", shaderDialog);
        QPushButton *apply = new QPushButton("应用", shaderDialog);
        apply->setProperty("primary", true);
        buttons->addWidget(close);
        buttons->addWidget(apply);
        layout->addLayout(buttons);
        connect(apply, &QPushButton::clicked, this, &PlayerWindow::onApplyShader);
        connect(close, &QPushButton::clicked, shaderDialog, &QDialog::close);
    }
    shaderEdit->setPlainText(ui->videoView->filter());
    shaderMessage->setText("改完点“应用”。");
    shaderMessage->setStyleSheet("color: #5b7280;");
    shaderDialog->show();
    shaderDialog->raise();
    shaderDialog->activateWindow();
}

void PlayerWindow::onApplyShader()
{
    QString code = shaderEdit->toPlainText();
    QString error;
    if (!ui->videoView->setFilter(code, &error)) {
        shaderMessage->setText(error);
        shaderMessage->setStyleSheet("color: #a34734;");
        return;
    }
    shaderMessage->setText("已应用。");
    shaderMessage->setStyleSheet("color: #00796e;");
    // 和某个内置滤镜一样就选中它，否则选“自定义”
    int index = VideoWidget::presetCount();
    for (int i = 0; i < VideoWidget::presetCount(); ++i) {
        if (VideoWidget::presetCode(i).trimmed() == code.trimmed())
            index = i;
    }
    ui->filterCombo->setCurrentIndex(index);
}

// ---------------------------------------------------------------- FFmpeg 滤镜（libavfilter）

void PlayerWindow::onFfmpegFilterChanged(int index)
{
    QString filter;
    if (index < FfmpegPresetCount) {
        filter = QString::fromUtf8(FfmpegPresets[index].filter);
    } else {
        bool ok = false;
        filter = QInputDialog::getText(this, "FFmpeg 滤镜",
                                       "写法和 ffmpeg 命令行的 -vf 一样，多个用逗号隔开，例如：\n"
                                       "scale=1280:-2,hflip      eq=gamma=1.3      rotate=PI/12      boxblur=4",
                                       QLineEdit::Normal, lastFfmpegFilter, &ok);
        if (!ok)
            return;
        filter = filter.trimmed();
    }
    lastFfmpegFilter = filter;
    decoder->setVideoFilter(filter);
    // 从当前位置重新解码，新滤镜马上生效（队列里已经解好的旧画面丢掉）
    double position = clock;
    bool wasEnded = ended;
    seekTo(position);
    if (wasEnded) {
        ended = true;
        ui->playButton->setText("重播");
    }
    refreshFrame = paused;
}

// ---------------------------------------------------------------- 时间显示

void PlayerWindow::updateTime()
{
    double position = duration > 0 ? qMin(clock, duration) : clock;
    if (!ui->positionSlider->isSliderDown())   // 正在拖的时候不要改它
        ui->positionSlider->setValue(int(position * 1000));
    ui->timeLabel->setText(timeText(position) + " / " + (duration > 0 ? timeText(duration) : QString("--:--")));
}

// 125 -> "02:05"，3725 -> "1:02:05"
QString PlayerWindow::timeText(double seconds)
{
    int total = int(seconds);
    int h = total / 3600;
    int m = total % 3600 / 60;
    int s = total % 60;
    QString text = QString("%1:%2").arg(m, 2, 10, QChar('0')).arg(s, 2, 10, QChar('0'));
    if (h > 0)
        text = QString::number(h) + ":" + text;
    return text;
}
