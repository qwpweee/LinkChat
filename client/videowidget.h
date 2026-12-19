#pragma once

#include "mediadecoder.h"

#include <QElapsedTimer>
#include <QOpenGLFunctions>
#include <QOpenGLWidget>
#include <QString>
#include <QTimer>

// 用 OpenGL 显示视频画面。
//
// 全部用 OpenGL 原生函数（glGenTextures、glCreateShader、glCompileShader、glLinkProgram…）实现，
// 不用 Qt 封装好的 QOpenGLShaderProgram / QOpenGLTexture / QOpenGLBuffer。
// QOpenGLFunctions 只是负责在 Windows 上取到这些 OpenGL 函数的地址（相当于 glad/glew），
// 函数名、参数和 OpenGL 官方文档里的完全一样。
//
// 画面数据是 YUV（解码器直接输出，不在 CPU 上转 RGB）：
//   I420：Y、U、V 三张单通道纹理
//   NV12：Y 一张单通道纹理，UV 一张双通道纹理（硬件解码的输出）
// 片段着色器里把 YUV 转成 RGB，再交给“滤镜”函数处理，所以换滤镜就是换着色器代码。
//
// 滤镜代码要写一个函数：
//     vec4 effect(vec2 uv)          uv 是画面坐标（0~1），返回这个点的颜色
// 里面可以用：
//     vec3 videoColor(vec2 uv)      取画面上某个点的 RGB 颜色（0~1）
//     uniform vec2 uTexel           一个像素有多大（1/宽, 1/高），取旁边的像素用
//     uniform float uTime           播放器打开后经过的秒数，做动画用
class VideoWidget : public QOpenGLWidget, protected QOpenGLFunctions
{
    Q_OBJECT

public:
    explicit VideoWidget(QWidget *parent = nullptr);
    ~VideoWidget();

    void setFrame(const MediaDecoder::VideoFrame &frame);
    void setText(const QString &text);    // 没有画面时显示一行字（纯音频、正在打开…）

    // 换滤镜：编译新的着色器，失败时返回 false 和错误信息，继续用原来的滤镜
    bool setFilter(const QString &code, QString *error);
    QString filter() const;

    // 内置滤镜
    static int presetCount();
    static QString presetName(int index);
    static QString presetCode(int index);

signals:
    void clicked();         // 单击：暂停 / 继续
    void doubleClicked();   // 双击：最大化 / 还原

protected:
    void initializeGL() override;
    void paintGL() override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;

private:
    GLuint compileShader(GLenum type, const QString &source, QString *error);
    GLuint buildProgram(const QString &filterCode, QString *error);
    void findUniforms();
    void uploadFrame();
    void uploadPlane(int index, GLenum format, int width, int height, const QByteArray &data);
    void releaseGL();

    // OpenGL 对象（都是 OpenGL 给的编号）
    GLuint program;
    GLuint textures[3];
    GLuint vertexBuffer;
    int textureWidth[3];      // 纹理现在的大小，大小不变时用 glTexSubImage2D 更新，更快
    int textureHeight[3];
    GLenum textureFormat[3];
    GLint locTexY, locTexU, locTexV, locLayout, locFullRange, locBt709, locTexel, locTime;
    bool glReady;

    MediaDecoder::VideoFrame frame;
    bool hasFrame;
    bool frameDirty;          // 有新的一帧还没传给显卡
    QString text;
    QString filterCode;
    QElapsedTimer time;
    QTimer animation;         // 滤镜用了 uTime 时不停重画
    QTimer clickTimer;        // 单击后等一下，确定不是双击才算单击
    bool ignoreRelease;       // 双击的第二次松开不算单击
};
