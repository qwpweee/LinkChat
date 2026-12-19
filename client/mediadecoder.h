#pragma once

#include <QByteArray>
#include <QImage>
#include <QList>
#include <QMutex>
#include <QSize>
#include <QString>
#include <QThread>

// FFmpeg 是 C 库，头文件要放在 extern "C" 里
extern "C" {
struct AVBufferRef;
struct AVCodecContext;
struct AVFormatContext;
struct AVFilterContext;
struct AVFilterGraph;
struct AVFrame;
struct AVPacket;
struct SwrContext;
struct SwsContext;
}

// 用 FFmpeg 解码音视频文件，在后台线程里运行。
//
//   解封装 avformat：从文件里一个个读出压缩的数据包（AVPacket）
//   解码   avcodec ：数据包 -> 原始帧（AVFrame）
//          视频优先用显卡硬件解码（D3D11VA，不行再试 DXVA2），显卡不支持这种编码时自动改用软件解码
//   滤镜   libavfilter：可选，用 FFmpeg 自带的过滤器处理画面（改大小 scale、翻转 hflip/vflip、
//          旋转 transpose、亮度对比度 eq…），写法和 ffmpeg 命令行的 -vf 一样
//   视频   不在 CPU 上转 RGB：直接输出 YUV 平面（NV12 或 I420），由 VideoWidget 的 OpenGL 着色器转成 RGB
//          （其他格式用 swscale 转成 I420）
//   音频   swresample：各种采样格式 -> 16 位整数 PCM，交给 waveOut 播放
//
// 解出来的画面和声音放进两个队列，播放窗口按时间（pts）取出来播放。
// 队列满了解码线程就等一等，所以不会把整个文件解码进内存。
//
// 拖动进度条（seek）时序号 serial 加 1，旧序号的帧直接丢掉，不会播放出来。
class MediaDecoder : public QThread
{
    Q_OBJECT

public:
    // 一帧 YUV 画面。每个平面都是紧凑存放的（每行没有多余的字节），可以直接传给 glTexImage2D
    enum Layout {
        I420,   // 3 个平面：Y（width x height），U、V（各 (width+1)/2 x (height+1)/2）
        NV12    // 2 个平面：Y，UV 交错（(width+1)/2 x (height+1)/2，每个点 2 字节）—— 硬件解码的输出
    };
    struct VideoFrame {
        int layout;
        int width;
        int height;
        bool fullRange; // true：YUV 取值 0-255（JPEG）；false：16-235（一般视频）
        bool bt709;     // true：高清色彩标准 BT.709；false：BT.601
        QByteArray planes[3];
        double pts;     // 这一帧应该在第几秒显示
        int serial;
        VideoFrame() : layout(I420), width(0), height(0), fullRange(false), bt709(false), pts(0), serial(0) {}
    };
    struct AudioChunk {
        QByteArray pcm; // 16 位整数，多声道交错
        double pts;     // 这段声音从第几秒开始
        int serial;
    };

    explicit MediaDecoder(QObject *parent = nullptr);
    ~MediaDecoder();

    // 打开文件（在界面线程调用，然后再 start()）。sampleRate/channels 是声卡要的格式
    bool open(const QString &path, int sampleRate, int channels, QString *error);
    bool hasVideo() const;
    bool hasAudio() const;
    double duration() const;    // 秒；不知道时为 0
    QSize videoSize() const;
    QString decoderName() const;   // 例如 “硬件解码 D3D11VA h264” 或 “软件解码 vp9”

    // FFmpeg 视频滤镜，例如 "hflip"、"scale=640:-2"、"transpose=1,eq=brightness=0.1"；空字符串 = 不用。
    // 线程安全，下一帧开始生效。写错了画面照常显示（不加滤镜），filterError() 返回原因
    void setVideoFilter(const QString &description);
    QString filterError();

    // 以下函数在界面线程调用，线程安全
    int seek(double seconds);   // 跳到某个时间，返回新的序号
    // 取出所有 pts <= clock 的画面，返回其中最新的一帧（没有返回 false）
    bool takeVideo(double clock, int serial, VideoFrame *frame);
    bool takeAudio(int serial, AudioChunk *chunk);
    bool ready(int serial);     // 这个序号已经有解出来的数据（或已到文件末尾），可以开始播了
    bool atEnd(int serial);     // 已经解码到文件末尾，并且队列都取空了
    void stop();                // 让解码线程退出

    // 聊天记录里显示用：读出时长，并解出第一帧画面缩成封面（最长边 maxSide）。
    // 纯音频文件 cover 为空（MP3 带专辑封面时返回封面）。在界面线程直接调用，只解一帧，很快
    static bool probe(const QString &path, int maxSide, QImage *cover, double *duration);

    // FFmpeg 回调（不要直接调用）：解码器问“输出什么像素格式”，有硬件格式就选硬件格式
    static int pickFormat(AVCodecContext *codec, const int *formats);

protected:
    void run() override;

private:
    bool openCodec(int stream, AVCodecContext **codec, QString *error);
    bool openVideoCodec(QString *error);        // 先试硬件解码，不行用软件解码
    void decode(AVCodecContext *codec, AVPacket *packet, bool video);
    void handleVideo(AVFrame *frame);
    void handleAudio(AVFrame *frame);
    void queueVideo(AVFrame *frame, double pts, bool hw);   // 转成 VideoFrame 放进队列
    bool buildFilter(AVFrame *frame);                      // 按当前滤镜和画面格式建立过滤器图
    void freeFilter();
    static QByteArray copyPlane(const unsigned char *data, int linesize, int rowBytes, int rows);
    bool queuesFull();
    double toSeconds(qint64 timestamp, int stream) const;
    void close();

    AVFormatContext *format;
    AVCodecContext *videoCodec;
    AVCodecContext *audioCodec;
    int videoStream;
    int audioStream;
    SwsContext *sws;        // 少见的像素格式转成 I420 时用
    SwrContext *swr;
    AVBufferRef *hwDevice;  // 硬件解码设备（D3D11VA / DXVA2），没有为空
    int hwFormat;           // 硬件帧的像素格式（AV_PIX_FMT_D3D11 等），-1 表示没用硬件
    QString hwName;
    AVFrame *swFrame;       // 硬件帧从显存复制到内存用
    AVFrame *filtered;      // 过滤器输出的帧
    AVFilterGraph *graph;   // FFmpeg 过滤器图：buffer -> 用户的滤镜 -> buffersink
    AVFilterContext *bufferSource;
    AVFilterContext *bufferSink;
    QString graphFilter;    // 当前过滤器图用的滤镜字符串
    int graphWidth;         // 建图时输入画面的宽、高、格式，变了就要重建
    int graphHeight;
    int graphFormat;
    QSize outputSize;
    int outRate;
    int outChannels;
    double startTime;       // 文件开始时间（秒），pts 都减去它，从 0 开始
    double durationSeconds;
    double nextAudioPts;    // 音频帧没有时间戳时，接着上一段往后算

    // 以下变量两个线程都会访问，要加锁
    QMutex mutex;
    QList<VideoFrame> videoQueue;
    QList<AudioChunk> audioQueue;
    qint64 audioQueuedBytes;
    bool stopping;
    bool seekRequested;
    double seekTarget;
    int serial;             // 当前序号（界面线程 seek 时加 1）
    int decodingSerial;     // 解码线程正在解的序号
    bool hwActive;          // 实际解出来的帧是不是硬件帧（显卡不支持时 FFmpeg 会自动改用软件）
    QString videoFilter;    // 界面设置的滤镜
    QString filterErrorText;
    double skipBefore;      // seek 之后，早于目标时间的帧不要
    bool eof;               // 已经读到文件末尾
};
