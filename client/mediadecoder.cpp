#include "mediadecoder.h"

#include <QMutexLocker>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/hwcontext.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixdesc.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

static const int MaxVideoFrames = 8;         // 画面队列最多 8 帧
static const int HardMaxVideoFrames = 48;    // 音频不够时允许多解一些画面，但不能超过这个

// FFmpeg 的错误码转成文字
static QString ffmpegError(int code)
{
    char text[AV_ERROR_MAX_STRING_SIZE] = {0};
    av_strerror(code, text, sizeof(text));
    return QString::fromUtf8(text);
}

MediaDecoder::MediaDecoder(QObject *parent)
    : QThread(parent), format(nullptr), videoCodec(nullptr), audioCodec(nullptr),
      videoStream(-1), audioStream(-1), sws(nullptr), swr(nullptr), hwDevice(nullptr), hwFormat(-1),
      swFrame(av_frame_alloc()), filtered(av_frame_alloc()), graph(nullptr), bufferSource(nullptr),
      bufferSink(nullptr), graphWidth(0), graphHeight(0), graphFormat(-1), outRate(48000), outChannels(2),
      startTime(0), durationSeconds(0), nextAudioPts(0), audioQueuedBytes(0), stopping(false),
      seekRequested(false), seekTarget(0), serial(0), decodingSerial(0), hwActive(false), skipBefore(-1), eof(false)
{
}

MediaDecoder::~MediaDecoder()
{
    stop();
    wait();     // 等解码线程结束，再释放 FFmpeg 的东西
    close();
}

bool MediaDecoder::open(const QString &path, int sampleRate, int channels, QString *error)
{
    outRate = sampleRate;
    outChannels = channels;
    av_log_set_level(AV_LOG_ERROR);   // FFmpeg 只打印错误，不打印一大堆提示

    // 1. 打开文件，读取文件头和流信息（FFmpeg 在 Windows 上也接受 UTF-8 路径）
    int ret = avformat_open_input(&format, path.toUtf8().constData(), nullptr, nullptr);
    if (ret < 0) {
        *error = "无法打开文件：" + ffmpegError(ret);
        return false;
    }
    ret = avformat_find_stream_info(format, nullptr);
    if (ret < 0) {
        *error = "无法识别文件格式：" + ffmpegError(ret);
        return false;
    }
    if (format->start_time != AV_NOPTS_VALUE)
        startTime = format->start_time / double(AV_TIME_BASE);
    if (format->duration != AV_NOPTS_VALUE)
        durationSeconds = format->duration / double(AV_TIME_BASE);

    // 2. 找到最合适的视频流和音频流
    videoStream = av_find_best_stream(format, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    audioStream = av_find_best_stream(format, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    // MP3 的专辑封面也算一个“视频流”，只有一张图，不当作视频
    if (videoStream >= 0 && (format->streams[videoStream]->disposition & AV_DISPOSITION_ATTACHED_PIC))
        videoStream = -1;
    if (videoStream < 0 && audioStream < 0) {
        *error = "文件里没有音频或视频";
        return false;
    }

    // 3. 打开解码器
    if (videoStream >= 0 && !openVideoCodec(error))
        return false;
    if (audioStream >= 0 && !openCodec(audioStream, &audioCodec, error))
        return false;

    // 4. 视频尺寸（原尺寸输出，缩放交给显卡）
    if (videoCodec) {
        outputSize = QSize(videoCodec->width, videoCodec->height);
        if (outputSize.width() <= 0 || outputSize.height() <= 0) {
            *error = "视频尺寸无效";
            return false;
        }
    }

    // 5. 音频：重采样成 声卡采样率 / 16 位整数 / 声卡声道数
    if (audioCodec) {
        AVChannelLayout outLayout;
        av_channel_layout_default(&outLayout, outChannels);
        ret = swr_alloc_set_opts2(&swr, &outLayout, AV_SAMPLE_FMT_S16, outRate,
                                  &audioCodec->ch_layout, audioCodec->sample_fmt,
                                  audioCodec->sample_rate, 0, nullptr);
        av_channel_layout_uninit(&outLayout);
        if (ret < 0 || swr_init(swr) < 0) {
            *error = "无法转换音频格式";
            return false;
        }
    }
    return true;
}

bool MediaDecoder::openCodec(int stream, AVCodecContext **codec, QString *error)
{
    AVCodecParameters *params = format->streams[stream]->codecpar;
    const AVCodec *decoder = avcodec_find_decoder(params->codec_id);
    if (!decoder) {
        *error = QString("不支持的编码格式：") + avcodec_get_name(params->codec_id);
        return false;
    }
    *codec = avcodec_alloc_context3(decoder);
    avcodec_parameters_to_context(*codec, params);
    (*codec)->pkt_timebase = format->streams[stream]->time_base;
    (*codec)->thread_count = 0;   // 0：自动使用多线程解码
    int ret = avcodec_open2(*codec, decoder, nullptr);
    if (ret < 0) {
        *error = "无法打开解码器：" + ffmpegError(ret);
        return false;
    }
    return true;
}

// ---------------------------------------------------------------- 封面（聊天记录里的缩略图）

bool MediaDecoder::probe(const QString &path, int maxSide, QImage *cover, double *duration)
{
    *cover = QImage();
    *duration = 0;
    AVFormatContext *fmt = nullptr;
    if (avformat_open_input(&fmt, path.toUtf8().constData(), nullptr, nullptr) < 0)
        return false;
    if (avformat_find_stream_info(fmt, nullptr) < 0) {
        avformat_close_input(&fmt);
        return false;
    }
    if (fmt->duration != AV_NOPTS_VALUE)
        *duration = fmt->duration / double(AV_TIME_BASE);

    int stream = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    const AVCodec *decoder = stream >= 0 ? avcodec_find_decoder(fmt->streams[stream]->codecpar->codec_id) : nullptr;
    AVCodecContext *codec = decoder ? avcodec_alloc_context3(decoder) : nullptr;
    if (codec) {
        avcodec_parameters_to_context(codec, fmt->streams[stream]->codecpar);
        codec->thread_count = 1;
        if (avcodec_open2(codec, decoder, nullptr) < 0)
            avcodec_free_context(&codec);
    }
    if (codec) {
        // 读包、解码，直到解出第一帧（最多读 300 个包，防止坏文件一直读）
        AVPacket *packet = av_packet_alloc();
        AVFrame *frame = av_frame_alloc();
        bool got = false;
        for (int i = 0; i < 300 && !got; ++i) {
            bool end = av_read_frame(fmt, packet) < 0;
            if (end || packet->stream_index == stream) {
                avcodec_send_packet(codec, end ? nullptr : packet);
                got = avcodec_receive_frame(codec, frame) == 0;
            }
            av_packet_unref(packet);
            if (end)
                break;
        }
        if (got && frame->width > 0 && frame->height > 0) {
            // 缩小并转成 RGB32，直接写进 QImage
            QSize size(frame->width, frame->height);
            if (size.width() > maxSide || size.height() > maxSide)
                size = size.scaled(maxSide, maxSide, Qt::KeepAspectRatio);
            QImage image(size, QImage::Format_RGB32);
            SwsContext *scale = sws_getContext(frame->width, frame->height, AVPixelFormat(frame->format),
                                               size.width(), size.height(), AV_PIX_FMT_RGB32,
                                               SWS_AREA, nullptr, nullptr, nullptr);
            if (scale) {
                uint8_t *dst[4] = { image.bits(), nullptr, nullptr, nullptr };
                int dstLinesize[4] = { int(image.bytesPerLine()), 0, 0, 0 };
                sws_scale(scale, frame->data, frame->linesize, 0, frame->height, dst, dstLinesize);
                sws_freeContext(scale);
                *cover = image;
            }
        }
        av_frame_free(&frame);
        av_packet_free(&packet);
        avcodec_free_context(&codec);
    }
    avformat_close_input(&fmt);
    return true;
}

// ---------------------------------------------------------------- 硬件解码
//
// 流程：
//   1. av_hwdevice_ctx_create 创建硬件设备（Windows 上 D3D11VA，不行就 DXVA2）
//   2. 把设备交给解码器（hw_device_ctx），并设置 get_format 回调
//   3. 解码器解出的帧在显存里（格式是 AV_PIX_FMT_D3D11 等），用 av_hwframe_transfer_data
//      复制到内存，得到 NV12，再交给 OpenGL 显示
// 显卡不支持这种编码（比如有些老显卡不支持 VP9、AV1）时，get_format 里没有硬件格式，
// 自动用软件解码，所以播放不会失败。

// FFmpeg 的回调函数必须是普通函数
static AVPixelFormat getFormatCallback(AVCodecContext *codec, const AVPixelFormat *formats)
{
    return AVPixelFormat(MediaDecoder::pickFormat(codec, reinterpret_cast<const int *>(formats)));
}

int MediaDecoder::pickFormat(AVCodecContext *codec, const int *formats)
{
    MediaDecoder *self = static_cast<MediaDecoder *>(codec->opaque);
    for (const int *f = formats; *f != AV_PIX_FMT_NONE; ++f) {
        if (*f == self->hwFormat)
            return *f;          // 硬件格式
    }
    // 没有硬件格式：用 FFmpeg 默认的软件格式
    return avcodec_default_get_format(codec, reinterpret_cast<const AVPixelFormat *>(formats));
}

bool MediaDecoder::openVideoCodec(QString *error)
{
    AVCodecParameters *params = format->streams[videoStream]->codecpar;
    const AVCodec *decoder = avcodec_find_decoder(params->codec_id);
    if (!decoder) {
        *error = QString("不支持的视频编码：") + avcodec_get_name(params->codec_id);
        return false;
    }

    // 按顺序试硬件类型，找到解码器支持、显卡也能创建的那个
    AVHWDeviceType types[] = { AV_HWDEVICE_TYPE_D3D11VA, AV_HWDEVICE_TYPE_DXVA2 };
    for (int t = 0; t < 2 && !hwDevice; ++t) {
        for (int i = 0;; ++i) {
            const AVCodecHWConfig *config = avcodec_get_hw_config(decoder, i);
            if (!config)
                break;
            if ((config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) && config->device_type == types[t]) {
                if (av_hwdevice_ctx_create(&hwDevice, types[t], nullptr, nullptr, 0) == 0) {
                    hwFormat = config->pix_fmt;
                    hwName = av_hwdevice_get_type_name(types[t]);
                }
                break;
            }
        }
    }

    videoCodec = avcodec_alloc_context3(decoder);
    avcodec_parameters_to_context(videoCodec, params);
    videoCodec->pkt_timebase = format->streams[videoStream]->time_base;
    videoCodec->thread_count = 0;   // 软件解码时自动多线程
    if (hwDevice) {
        videoCodec->hw_device_ctx = av_buffer_ref(hwDevice);
        videoCodec->opaque = this;
        videoCodec->get_format = getFormatCallback;
    }
    int ret = avcodec_open2(videoCodec, decoder, nullptr);
    if (ret < 0 && hwDevice) {
        // 硬件打不开：释放掉，改用纯软件再试一次
        avcodec_free_context(&videoCodec);
        av_buffer_unref(&hwDevice);
        hwFormat = -1;
        hwName.clear();
        return openCodec(videoStream, &videoCodec, error);
    }
    if (ret < 0) {
        *error = "无法打开视频解码器：" + ffmpegError(ret);
        return false;
    }
    return true;
}

QString MediaDecoder::decoderName() const
{
    if (!videoCodec)
        return QString();
    QString codec = avcodec_get_name(videoCodec->codec_id);
    QMutexLocker lock(const_cast<QMutex *>(&mutex));
    if (hwActive)
        return "硬件解码 " + hwName.toUpper() + "  " + codec;
    return "软件解码  " + codec;
}

void MediaDecoder::close()
{
    avcodec_free_context(&videoCodec);
    avcodec_free_context(&audioCodec);
    avformat_close_input(&format);
    sws_freeContext(sws);
    sws = nullptr;
    swr_free(&swr);
    av_buffer_unref(&hwDevice);
    av_frame_free(&swFrame);
    freeFilter();
    av_frame_free(&filtered);
}

bool MediaDecoder::hasVideo() const { return videoCodec != nullptr; }
bool MediaDecoder::hasAudio() const { return audioCodec != nullptr; }
double MediaDecoder::duration() const { return durationSeconds; }
QSize MediaDecoder::videoSize() const { return outputSize; }

double MediaDecoder::toSeconds(qint64 timestamp, int stream) const
{
    return timestamp * av_q2d(format->streams[stream]->time_base) - startTime;
}

// ---------------------------------------------------------------- 界面线程调用

int MediaDecoder::seek(double seconds)
{
    QMutexLocker lock(&mutex);
    serial++;
    seekRequested = true;
    seekTarget = seconds;
    videoQueue.clear();
    audioQueue.clear();
    audioQueuedBytes = 0;
    return serial;
}

bool MediaDecoder::takeVideo(double clock, int wantSerial, VideoFrame *out)
{
    QMutexLocker lock(&mutex);
    bool found = false;
    while (!videoQueue.isEmpty()) {
        const VideoFrame &frame = videoQueue.first();
        if (frame.serial == wantSerial && frame.pts > clock)
            break;   // 还没到显示时间
        if (frame.serial == wantSerial) {
            *out = frame;   // 到时间了；如果有好几帧都到了，只留最新的（丢帧追上进度）
            found = true;
        }
        videoQueue.removeFirst();
    }
    return found;
}

bool MediaDecoder::takeAudio(int wantSerial, AudioChunk *chunk)
{
    QMutexLocker lock(&mutex);
    while (!audioQueue.isEmpty()) {
        AudioChunk first = audioQueue.takeFirst();
        audioQueuedBytes -= first.pcm.size();
        if (first.serial == wantSerial) {
            *chunk = first;
            return true;
        }
    }
    return false;
}

bool MediaDecoder::ready(int wantSerial)
{
    QMutexLocker lock(&mutex);
    if (seekRequested || decodingSerial != wantSerial)
        return false;
    if (eof)
        return true;
    for (int i = 0; i < videoQueue.size(); ++i) {
        if (videoQueue[i].serial == wantSerial)
            return true;
    }
    for (int i = 0; i < audioQueue.size(); ++i) {
        if (audioQueue[i].serial == wantSerial)
            return true;
    }
    return false;
}

bool MediaDecoder::atEnd(int wantSerial)
{
    QMutexLocker lock(&mutex);
    return eof && !seekRequested && decodingSerial == wantSerial
           && videoQueue.isEmpty() && audioQueue.isEmpty();
}

void MediaDecoder::stop()
{
    QMutexLocker lock(&mutex);
    stopping = true;
}

// ---------------------------------------------------------------- 解码线程

// 队列够多了就先不解码。音频快没了的时候，就算画面队列满了也继续解（避免互相等待卡死）
bool MediaDecoder::queuesFull()
{
    QMutexLocker lock(&mutex);
    qint64 bytesPerSecond = qint64(outRate) * outChannels * 2;
    bool audioFull = audioCodec && audioQueuedBytes >= bytesPerSecond * 2;      // 2 秒
    bool audioLow = audioCodec && audioQueuedBytes < bytesPerSecond * 3 / 10;  // 0.3 秒
    bool videoFull = videoCodec && videoQueue.size() >= (audioLow ? HardMaxVideoFrames : MaxVideoFrames);
    return audioFull || videoFull;
}

void MediaDecoder::run()
{
    AVPacket *packet = av_packet_alloc();
    while (true) {
        // 处理退出和 seek 请求
        mutex.lock();
        bool quit = stopping;
        bool doSeek = seekRequested;
        double target = seekTarget;
        if (doSeek) {
            seekRequested = false;
            decodingSerial = serial;
            eof = false;
        }
        bool atFileEnd = eof;
        mutex.unlock();
        if (quit)
            break;

        if (doSeek) {
            qint64 timestamp = qint64((target + startTime) * AV_TIME_BASE);
            // 跳到目标之前最近的关键帧，再把目标之前的帧丢掉，这样位置才准
            av_seek_frame(format, -1, timestamp, AVSEEK_FLAG_BACKWARD);
            if (videoCodec)
                avcodec_flush_buffers(videoCodec);
            if (audioCodec)
                avcodec_flush_buffers(audioCodec);
            skipBefore = target;
            nextAudioPts = target;
        }

        if (atFileEnd || queuesFull()) {
            msleep(5);
            continue;
        }

        int ret = av_read_frame(format, packet);
        if (ret < 0) {
            // 读完了（或出错）：把解码器里剩下的帧取出来
            if (videoCodec)
                decode(videoCodec, nullptr, true);
            if (audioCodec)
                decode(audioCodec, nullptr, false);
            QMutexLocker lock(&mutex);
            eof = true;
            continue;
        }
        if (packet->stream_index == videoStream)
            decode(videoCodec, packet, true);
        else if (packet->stream_index == audioStream)
            decode(audioCodec, packet, false);
        av_packet_unref(packet);
    }
    av_packet_free(&packet);
}

// 送一个数据包进解码器，再把能取出来的帧都取出来
void MediaDecoder::decode(AVCodecContext *codec, AVPacket *packet, bool video)
{
    if (avcodec_send_packet(codec, packet) < 0)
        return;
    AVFrame *frame = av_frame_alloc();
    while (avcodec_receive_frame(codec, frame) == 0) {
        if (video)
            handleVideo(frame);
        else
            handleAudio(frame);
        av_frame_unref(frame);
    }
    av_frame_free(&frame);
}

void MediaDecoder::handleVideo(AVFrame *frame)
{
    double pts = frame->best_effort_timestamp == AV_NOPTS_VALUE
                     ? skipBefore : toSeconds(frame->best_effort_timestamp, videoStream);
    if (pts < skipBefore - 0.001)
        return;   // seek 目标之前的帧不要

    // 1. 硬件帧在显存里，先复制到内存（通常得到 NV12）
    bool hw = frame->format == hwFormat;
    if (hw) {
        av_frame_unref(swFrame);
        if (av_hwframe_transfer_data(swFrame, frame, 0) < 0)
            return;
        av_frame_copy_props(swFrame, frame);
        frame = swFrame;
    }

    // 2. 有 FFmpeg 滤镜：送进过滤器图，取出处理后的帧（大多数滤镜一进一出）
    if (buildFilter(frame)) {
        if (av_buffersrc_add_frame_flags(bufferSource, frame, AV_BUFFERSRC_FLAG_KEEP_REF) < 0)
            return;
        while (av_buffersink_get_frame(bufferSink, filtered) >= 0) {
            double outPts = filtered->pts == AV_NOPTS_VALUE ? pts : toSeconds(filtered->pts, videoStream);
            queueVideo(filtered, outPts, hw);
            av_frame_unref(filtered);
        }
        return;
    }
    queueVideo(frame, pts, hw);
}

// ---------------------------------------------------------------- FFmpeg 过滤器（libavfilter）

void MediaDecoder::setVideoFilter(const QString &description)
{
    QMutexLocker lock(&mutex);
    videoFilter = description.trimmed();
    filterErrorText.clear();
}

QString MediaDecoder::filterError()
{
    QMutexLocker lock(&mutex);
    return filterErrorText;
}

void MediaDecoder::freeFilter()
{
    avfilter_graph_free(&graph);   // 图里的 buffer、buffersink 等也一起释放
    bufferSource = nullptr;
    bufferSink = nullptr;
    graphFilter.clear();
}

// 返回 true 表示要用过滤器（图已经建好）；没设滤镜或者滤镜写错了返回 false
bool MediaDecoder::buildFilter(AVFrame *frame)
{
    mutex.lock();
    QString wanted = videoFilter;
    mutex.unlock();
    if (wanted.isEmpty()) {
        if (graph)
            freeFilter();
        return false;
    }
    // 滤镜和输入格式都没变：继续用原来的图
    if (graph && wanted == graphFilter && frame->width == graphWidth && frame->height == graphHeight
        && frame->format == graphFormat)
        return true;
    if (!graph && wanted == graphFilter)
        return false;   // 这个滤镜上次建图失败了，不要每一帧都再试

    freeFilter();
    graphFilter = wanted;
    graphWidth = frame->width;
    graphHeight = frame->height;
    graphFormat = frame->format;

    // 输入端 buffer 的参数：画面大小、像素格式、时间单位、像素宽高比
    AVRational timeBase = format->streams[videoStream]->time_base;
    AVRational aspect = frame->sample_aspect_ratio.num ? frame->sample_aspect_ratio : AVRational{1, 1};
    QString args = QString("video_size=%1x%2:pix_fmt=%3:time_base=%4/%5:pixel_aspect=%6/%7")
                       .arg(frame->width).arg(frame->height).arg(frame->format)
                       .arg(timeBase.num).arg(timeBase.den).arg(aspect.num).arg(aspect.den);
    // 用户的滤镜后面再加一个 format，保证输出是我们能显示的 YUV 格式
    QString chain = "[in]" + wanted + ",format=pix_fmts=yuv420p|nv12[out]";

    graph = avfilter_graph_alloc();
    AVFilterInOut *outputs = avfilter_inout_alloc();
    AVFilterInOut *inputs = avfilter_inout_alloc();
    int ret = avfilter_graph_create_filter(&bufferSource, avfilter_get_by_name("buffer"), "in",
                                           args.toUtf8().constData(), nullptr, graph);
    if (ret >= 0)
        ret = avfilter_graph_create_filter(&bufferSink, avfilter_get_by_name("buffersink"), "out",
                                           nullptr, nullptr, graph);
    if (ret >= 0) {
        // 把我们的 buffer 接到字符串里的 [in]，[out] 接到 buffersink
        outputs->name = av_strdup("in");
        outputs->filter_ctx = bufferSource;
        outputs->pad_idx = 0;
        outputs->next = nullptr;
        inputs->name = av_strdup("out");
        inputs->filter_ctx = bufferSink;
        inputs->pad_idx = 0;
        inputs->next = nullptr;
        ret = avfilter_graph_parse_ptr(graph, chain.toUtf8().constData(), &inputs, &outputs, nullptr);
    }
    if (ret >= 0)
        ret = avfilter_graph_config(graph, nullptr);
    avfilter_inout_free(&inputs);
    avfilter_inout_free(&outputs);

    if (ret < 0) {
        avfilter_graph_free(&graph);
        bufferSource = nullptr;
        bufferSink = nullptr;
        QMutexLocker lock(&mutex);
        filterErrorText = "FFmpeg 滤镜“" + wanted + "”无法使用：" + ffmpegError(ret);
        return false;
    }
    return true;
}

// 一帧画面（内存里的 YUV）复制成 VideoFrame，放进队列
void MediaDecoder::queueVideo(AVFrame *frame, double pts, bool hw)
{
    VideoFrame item;
    item.width = frame->width;
    item.height = frame->height;
    item.pts = pts;
    item.fullRange = frame->color_range == AVCOL_RANGE_JPEG || frame->format == AV_PIX_FMT_YUVJ420P;
    // 没写色彩标准时，按惯例：高清（宽 >= 1280 或高 >= 720）用 BT.709
    item.bt709 = frame->colorspace == AVCOL_SPC_BT709
                 || (frame->colorspace == AVCOL_SPC_UNSPECIFIED && (frame->width >= 1280 || frame->height >= 720));
    int cw = (frame->width + 1) / 2;    // 色度平面的宽高（4:2:0 是亮度的一半）
    int ch = (frame->height + 1) / 2;

    if (frame->format == AV_PIX_FMT_NV12) {
        // 2. 硬件解码的结果：Y + UV 交错
        item.layout = NV12;
        item.planes[0] = copyPlane(frame->data[0], frame->linesize[0], frame->width, frame->height);
        item.planes[1] = copyPlane(frame->data[1], frame->linesize[1], cw * 2, ch);
    } else if (frame->format == AV_PIX_FMT_YUV420P || frame->format == AV_PIX_FMT_YUVJ420P) {
        // 3. 软件解码最常见的格式：Y、U、V 三个平面
        item.layout = I420;
        item.planes[0] = copyPlane(frame->data[0], frame->linesize[0], frame->width, frame->height);
        item.planes[1] = copyPlane(frame->data[1], frame->linesize[1], cw, ch);
        item.planes[2] = copyPlane(frame->data[2], frame->linesize[2], cw, ch);
    } else {
        // 4. 其他格式（10 位、4:4:4、RGB…）：用 swscale 转成 I420
        sws = sws_getCachedContext(sws, frame->width, frame->height, AVPixelFormat(frame->format),
                                   frame->width, frame->height, AV_PIX_FMT_YUV420P,
                                   SWS_BILINEAR, nullptr, nullptr, nullptr);
        if (!sws)
            return;
        item.layout = I420;
        item.fullRange = false;   // swscale 输出的是 16-235
        item.planes[0].resize(frame->width * frame->height);
        item.planes[1].resize(cw * ch);
        item.planes[2].resize(cw * ch);
        uint8_t *dst[4] = { reinterpret_cast<uint8_t *>(item.planes[0].data()),
                            reinterpret_cast<uint8_t *>(item.planes[1].data()),
                            reinterpret_cast<uint8_t *>(item.planes[2].data()), nullptr };
        int dstLinesize[4] = { frame->width, cw, cw, 0 };
        sws_scale(sws, frame->data, frame->linesize, 0, frame->height, dst, dstLinesize);
    }

    QMutexLocker lock(&mutex);
    hwActive = hw;
    item.serial = decodingSerial;
    videoQueue.append(item);
}

// 把一个平面复制成紧凑的（FFmpeg 每行末尾可能有对齐用的多余字节）
QByteArray MediaDecoder::copyPlane(const uint8_t *data, int linesize, int rowBytes, int rows)
{
    QByteArray plane;
    plane.resize(rowBytes * rows);
    for (int y = 0; y < rows; ++y)
        memcpy(plane.data() + y * rowBytes, data + y * linesize, rowBytes);
    return plane;
}

void MediaDecoder::handleAudio(AVFrame *frame)
{
    double pts = frame->best_effort_timestamp == AV_NOPTS_VALUE
                     ? nextAudioPts : toSeconds(frame->best_effort_timestamp, audioStream);

    // 重采样后最多会有多少个采样
    int maxSamples = swr_get_out_samples(swr, frame->nb_samples);
    if (maxSamples <= 0)
        return;
    QByteArray pcm;
    pcm.resize(maxSamples * outChannels * 2);
    uint8_t *out = reinterpret_cast<uint8_t *>(pcm.data());
    int samples = swr_convert(swr, &out, maxSamples,
                              const_cast<const uint8_t **>(frame->extended_data), frame->nb_samples);
    if (samples <= 0)
        return;
    pcm.resize(samples * outChannels * 2);
    double length = double(samples) / outRate;
    nextAudioPts = pts + length;

    if (pts + length < skipBefore)
        return;   // 整段都在 seek 目标之前
    if (pts < skipBefore) {
        // 前一部分在目标之前，切掉
        int cut = int((skipBefore - pts) * outRate) * outChannels * 2;
        pcm = pcm.mid(cut);
        pts = skipBefore;
    }

    QMutexLocker lock(&mutex);
    AudioChunk item;
    item.pcm = pcm;
    item.pts = pts;
    item.serial = decodingSerial;
    audioQueue.append(item);
    audioQueuedBytes += pcm.size();
}
