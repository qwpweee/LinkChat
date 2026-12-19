#include "videowidget.h"

#include <QApplication>
#include <QMouseEvent>
#include <QPainter>

// ---------------------------------------------------------------- 着色器代码
// 用最老的 GLSL 写法（attribute / varying / texture2D / gl_FragColor），
// 桌面 OpenGL 2.0 以上和 OpenGL ES 2.0（网页的 WebGL 也是这个）都能用。

static const char *VertexShader =
    "attribute vec2 aPosition;\n"     // 顶点位置（-1~1）
    "attribute vec2 aTexCoord;\n"     // 对应的纹理坐标（0~1）
    "varying vec2 vTexCoord;\n"
    "void main() {\n"
    "    vTexCoord = aTexCoord;\n"
    "    gl_Position = vec4(aPosition, 0.0, 1.0);\n"
    "}\n";

// 片段着色器的固定部分：YUV -> RGB。滤镜代码接在它后面
static const char *FragmentHeader =
    "#ifdef GL_ES\n"
    "precision mediump float;\n"
    "#endif\n"
    "varying vec2 vTexCoord;\n"
    "uniform sampler2D uTexY;\n"
    "uniform sampler2D uTexU;\n"      // NV12 时这张是 UV（r = U，a = V）
    "uniform sampler2D uTexV;\n"
    "uniform int uLayout;\n"          // 0 = I420，1 = NV12
    "uniform float uFullRange;\n"     // 1 = 0~255，0 = 16~235
    "uniform float uBt709;\n"         // 1 = BT.709，0 = BT.601
    "uniform vec2 uTexel;\n"
    "uniform float uTime;\n"
    "vec3 videoColor(vec2 uv) {\n"
    "    float y = texture2D(uTexY, uv).r;\n"
    "    float u;\n"
    "    float v;\n"
    "    if (uLayout == 1) {\n"
    "        vec4 c = texture2D(uTexU, uv);\n"
    "        u = c.r;\n"
    "        v = c.a;\n"
    "    } else {\n"
    "        u = texture2D(uTexU, uv).r;\n"
    "        v = texture2D(uTexV, uv).r;\n"
    "    }\n"
    "    if (uFullRange < 0.5) {\n"     // 16~235 拉伸到 0~1
    "        y = (y - 16.0 / 255.0) * (255.0 / 219.0);\n"
    "        u = (u - 128.0 / 255.0) * (255.0 / 224.0);\n"
    "        v = (v - 128.0 / 255.0) * (255.0 / 224.0);\n"
    "    } else {\n"
    "        u = u - 128.0 / 255.0;\n"
    "        v = v - 128.0 / 255.0;\n"
    "    }\n"
    "    vec3 rgb;\n"
    "    if (uBt709 > 0.5)\n"
    "        rgb = vec3(y + 1.5748 * v, y - 0.1873 * u - 0.4681 * v, y + 1.8556 * u);\n"
    "    else\n"
    "        rgb = vec3(y + 1.402 * v, y - 0.344136 * u - 0.714136 * v, y + 1.772 * u);\n"
    "    return clamp(rgb, 0.0, 1.0);\n"
    "}\n"
    "#line 0\n";   // 让错误信息里的行号和滤镜代码的行号对上（桌面 OpenGL：下一行算第 1 行）

static const char *FragmentFooter =
    "\nvoid main() {\n"
    "    gl_FragColor = effect(vTexCoord);\n"
    "}\n";

// 内置滤镜：名字 + 代码（网页版 index.html 里有同样的一份）
struct Preset {
    const char *name;
    const char *code;
};

static const Preset Presets[] = {
    { "原画",
      "vec4 effect(vec2 uv) {\n"
      "    return vec4(videoColor(uv), 1.0);\n"
      "}\n" },
    { "黑白",
      "vec4 effect(vec2 uv) {\n"
      "    vec3 c = videoColor(uv);\n"
      "    float gray = dot(c, vec3(0.299, 0.587, 0.114));\n"
      "    return vec4(vec3(gray), 1.0);\n"
      "}\n" },
    { "怀旧",
      "vec4 effect(vec2 uv) {\n"
      "    vec3 c = videoColor(uv);\n"
      "    vec3 sepia = vec3(dot(c, vec3(0.393, 0.769, 0.189)),\n"
      "                      dot(c, vec3(0.349, 0.686, 0.168)),\n"
      "                      dot(c, vec3(0.272, 0.534, 0.131)));\n"
      "    return vec4(min(sepia, 1.0), 1.0);\n"
      "}\n" },
    { "反色",
      "vec4 effect(vec2 uv) {\n"
      "    return vec4(1.0 - videoColor(uv), 1.0);\n"
      "}\n" },
    { "暖色",
      "vec4 effect(vec2 uv) {\n"
      "    vec3 c = videoColor(uv);\n"
      "    return vec4(clamp(c * vec3(1.12, 1.02, 0.85), 0.0, 1.0), 1.0);\n"
      "}\n" },
    { "冷色",
      "vec4 effect(vec2 uv) {\n"
      "    vec3 c = videoColor(uv);\n"
      "    return vec4(clamp(c * vec3(0.88, 1.0, 1.15), 0.0, 1.0), 1.0);\n"
      "}\n" },
    { "锐化",
      "vec4 effect(vec2 uv) {\n"
      "    vec3 c = videoColor(uv) * 5.0\n"
      "           - videoColor(uv + vec2(uTexel.x, 0.0)) - videoColor(uv - vec2(uTexel.x, 0.0))\n"
      "           - videoColor(uv + vec2(0.0, uTexel.y)) - videoColor(uv - vec2(0.0, uTexel.y));\n"
      "    return vec4(clamp(c, 0.0, 1.0), 1.0);\n"
      "}\n" },
    { "模糊",
      "vec4 effect(vec2 uv) {\n"
      "    vec3 sum = vec3(0.0);\n"
      "    for (int x = -2; x <= 2; x++)\n"
      "        for (int y = -2; y <= 2; y++)\n"
      "            sum += videoColor(uv + vec2(float(x), float(y)) * uTexel * 1.5);\n"
      "    return vec4(sum / 25.0, 1.0);\n"
      "}\n" },
    { "边缘",
      "float gray(vec2 uv) {\n"
      "    return dot(videoColor(uv), vec3(0.299, 0.587, 0.114));\n"
      "}\n"
      "vec4 effect(vec2 uv) {\n"
      "    vec2 t = uTexel;\n"
      "    // Sobel 算子：横向和纵向的亮度变化\n"
      "    float gx = gray(uv + vec2(t.x, -t.y)) + 2.0 * gray(uv + vec2(t.x, 0.0)) + gray(uv + t)\n"
      "             - gray(uv - t) - 2.0 * gray(uv - vec2(t.x, 0.0)) - gray(uv + vec2(-t.x, t.y));\n"
      "    float gy = gray(uv + vec2(-t.x, t.y)) + 2.0 * gray(uv + vec2(0.0, t.y)) + gray(uv + t)\n"
      "             - gray(uv - t) - 2.0 * gray(uv - vec2(0.0, t.y)) - gray(uv + vec2(t.x, -t.y));\n"
      "    float e = length(vec2(gx, gy));\n"
      "    return vec4(vec3(e), 1.0);\n"
      "}\n" },
    { "浮雕",
      "vec4 effect(vec2 uv) {\n"
      "    vec3 c = videoColor(uv - uTexel) - videoColor(uv + uTexel);\n"
      "    float g = dot(c, vec3(0.299, 0.587, 0.114)) + 0.5;\n"
      "    return vec4(vec3(g), 1.0);\n"
      "}\n" },
    { "像素化",
      "vec4 effect(vec2 uv) {\n"
      "    vec2 block = uTexel * 12.0;   // 12x12 个像素合成一块\n"
      "    vec2 center = (floor(uv / block) + 0.5) * block;\n"
      "    return vec4(videoColor(center), 1.0);\n"
      "}\n" },
    { "暗角",
      "vec4 effect(vec2 uv) {\n"
      "    vec3 c = videoColor(uv);\n"
      "    float d = distance(uv, vec2(0.5));\n"
      "    return vec4(c * smoothstep(0.85, 0.35, d), 1.0);\n"
      "}\n" },
    { "波浪（动画）",
      "vec4 effect(vec2 uv) {\n"
      "    uv.x += sin(uv.y * 25.0 + uTime * 4.0) * 0.006;\n"
      "    return vec4(videoColor(uv), 1.0);\n"
      "}\n" },
};

int VideoWidget::presetCount()
{
    return int(sizeof(Presets) / sizeof(Presets[0]));
}

QString VideoWidget::presetName(int index)
{
    return QString::fromUtf8(Presets[index].name);
}

QString VideoWidget::presetCode(int index)
{
    return QString::fromUtf8(Presets[index].code);
}

// ---------------------------------------------------------------- 初始化

VideoWidget::VideoWidget(QWidget *parent)
    : QOpenGLWidget(parent), program(0), vertexBuffer(0), locTexY(-1), locTexU(-1), locTexV(-1),
      locLayout(-1), locFullRange(-1), locBt709(-1), locTexel(-1), locTime(-1), glReady(false),
      hasFrame(false), frameDirty(false), filterCode(presetCode(0)), ignoreRelease(false)
{
    for (int i = 0; i < 3; ++i) {
        textures[i] = 0;
        textureWidth[i] = 0;
        textureHeight[i] = 0;
        textureFormat[i] = 0;
    }
    clickTimer.setSingleShot(true);
    clickTimer.setInterval(QApplication::doubleClickInterval());
    connect(&clickTimer, &QTimer::timeout, this, &VideoWidget::clicked);
    animation.setInterval(30);
    connect(&animation, &QTimer::timeout, this, QOverload<>::of(&VideoWidget::update));
    time.start();
    setMinimumSize(320, 180);
}

VideoWidget::~VideoWidget()
{
    makeCurrent();     // 删除 OpenGL 对象前，要先切换到这个窗口的 OpenGL 上下文
    releaseGL();
    doneCurrent();
}

void VideoWidget::releaseGL()
{
    if (!glReady)
        return;
    glDeleteTextures(3, textures);
    glDeleteBuffers(1, &vertexBuffer);
    glDeleteProgram(program);
    program = 0;
    glReady = false;
}

// Qt 创建好 OpenGL 上下文后调用一次
void VideoWidget::initializeGL()
{
    initializeOpenGLFunctions();   // 取得 OpenGL 函数地址

    // 1. 顶点缓冲：一个铺满的矩形（TRIANGLE_STRIP，4 个点组成两个三角形）
    //    每个点：x, y（屏幕坐标 -1~1），s, t（纹理坐标）。画面第一行在纹理 t=0，要显示在上面（y=1）
    static const GLfloat vertices[] = {
        -1.0f, -1.0f,   0.0f, 1.0f,
         1.0f, -1.0f,   1.0f, 1.0f,
        -1.0f,  1.0f,   0.0f, 0.0f,
         1.0f,  1.0f,   1.0f, 0.0f,
    };
    glGenBuffers(1, &vertexBuffer);
    glBindBuffer(GL_ARRAY_BUFFER, vertexBuffer);
    glBufferData(GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_STATIC_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, 0);

    // 2. 三张纹理（Y、U、V 或 Y、UV）
    glGenTextures(3, textures);
    for (int i = 0; i < 3; ++i) {
        glBindTexture(GL_TEXTURE_2D, textures[i]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);   // 缩放时线性插值
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    glBindTexture(GL_TEXTURE_2D, 0);

    // 3. 着色器程序
    QString error;
    program = buildProgram(filterCode, &error);
    if (!program) {
        filterCode = presetCode(0);              // 设置的滤镜编译不过，用原画
        program = buildProgram(filterCode, &error);
    }
    glReady = program != 0;
    if (glReady)
        findUniforms();
    frameDirty = hasFrame;
}

// 编译一个着色器：glCreateShader -> glShaderSource -> glCompileShader -> 检查结果
GLuint VideoWidget::compileShader(GLenum type, const QString &source, QString *error)
{
    QByteArray code = source.toUtf8();
    const char *text = code.constData();
    GLint length = code.size();

    GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &text, &length);
    glCompileShader(shader);

    GLint ok = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (ok != GL_TRUE) {
        GLint logLength = 0;
        glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &logLength);
        QByteArray log(qMax(logLength, 1), '\0');
        glGetShaderInfoLog(shader, log.size(), nullptr, log.data());
        *error = QString(type == GL_VERTEX_SHADER ? "顶点着色器编译失败：\n" : "着色器编译失败：\n")
                 + QString::fromUtf8(log.constData()).trimmed();
        glDeleteShader(shader);
        return 0;
    }
    return shader;
}

// 链接程序：glCreateProgram -> glAttachShader -> glBindAttribLocation -> glLinkProgram -> 检查结果
GLuint VideoWidget::buildProgram(const QString &code, QString *error)
{
    GLuint vertex = compileShader(GL_VERTEX_SHADER, VertexShader, error);
    if (!vertex)
        return 0;
    GLuint fragment = compileShader(GL_FRAGMENT_SHADER,
                                    QString(FragmentHeader) + code + FragmentFooter, error);
    if (!fragment) {
        glDeleteShader(vertex);
        return 0;
    }

    GLuint newProgram = glCreateProgram();
    glAttachShader(newProgram, vertex);
    glAttachShader(newProgram, fragment);
    glBindAttribLocation(newProgram, 0, "aPosition");   // 顶点属性固定用 0 号和 1 号
    glBindAttribLocation(newProgram, 1, "aTexCoord");
    glLinkProgram(newProgram);
    glDeleteShader(vertex);       // 链接进程序以后，着色器对象就不需要了
    glDeleteShader(fragment);

    GLint ok = GL_FALSE;
    glGetProgramiv(newProgram, GL_LINK_STATUS, &ok);
    if (ok != GL_TRUE) {
        GLint logLength = 0;
        glGetProgramiv(newProgram, GL_INFO_LOG_LENGTH, &logLength);
        QByteArray log(qMax(logLength, 1), '\0');
        glGetProgramInfoLog(newProgram, log.size(), nullptr, log.data());
        *error = "着色器链接失败：\n" + QString::fromUtf8(log.constData()).trimmed();
        glDeleteProgram(newProgram);
        return 0;
    }
    return newProgram;
}

// 找到各个 uniform 变量的位置（滤镜没用到的变量会被优化掉，位置是 -1，设置时 OpenGL 会忽略）
void VideoWidget::findUniforms()
{
    locTexY = glGetUniformLocation(program, "uTexY");
    locTexU = glGetUniformLocation(program, "uTexU");
    locTexV = glGetUniformLocation(program, "uTexV");
    locLayout = glGetUniformLocation(program, "uLayout");
    locFullRange = glGetUniformLocation(program, "uFullRange");
    locBt709 = glGetUniformLocation(program, "uBt709");
    locTexel = glGetUniformLocation(program, "uTexel");
    locTime = glGetUniformLocation(program, "uTime");
}

bool VideoWidget::setFilter(const QString &code, QString *error)
{
    if (!glReady) {
        // 窗口还没显示，OpenGL 还没准备好：先记下来，initializeGL 时编译
        filterCode = code;
    } else {
        makeCurrent();
        GLuint newProgram = buildProgram(code, error);
        if (newProgram) {
            glDeleteProgram(program);
            program = newProgram;
            filterCode = code;
            findUniforms();
        }
        doneCurrent();
        if (!newProgram)
            return false;   // 编译失败，继续用原来的滤镜
    }

    // 用到时间的滤镜要一直重画，才有动画
    if (filterCode.contains("uTime"))
        animation.start();
    else
        animation.stop();
    update();
    return true;
}

QString VideoWidget::filter() const
{
    return filterCode;
}

// ---------------------------------------------------------------- 画面

void VideoWidget::setFrame(const MediaDecoder::VideoFrame &newFrame)
{
    frame = newFrame;
    hasFrame = true;
    frameDirty = true;
    text.clear();
    update();   // 请求重画，Qt 会在合适的时候调用 paintGL
}

void VideoWidget::setText(const QString &newText)
{
    text = newText;
    hasFrame = false;
    update();
}

// 把一个平面传给显卡。大小没变就只更新内容（glTexSubImage2D），变了就重新分配（glTexImage2D）
void VideoWidget::uploadPlane(int index, GLenum format, int width, int height, const QByteArray &data)
{
    glBindTexture(GL_TEXTURE_2D, textures[index]);
    if (textureWidth[index] == width && textureHeight[index] == height && textureFormat[index] == format) {
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, format, GL_UNSIGNED_BYTE, data.constData());
    } else {
        glTexImage2D(GL_TEXTURE_2D, 0, format, width, height, 0, format, GL_UNSIGNED_BYTE, data.constData());
        textureWidth[index] = width;
        textureHeight[index] = height;
        textureFormat[index] = format;
    }
}

void VideoWidget::uploadFrame()
{
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);   // 每行紧挨着，没有 4 字节对齐
    int cw = (frame.width + 1) / 2;
    int ch = (frame.height + 1) / 2;
    // GL_LUMINANCE：单通道，着色器里用 .r 读；GL_LUMINANCE_ALPHA：双通道，用 .r 和 .a 读
    uploadPlane(0, GL_LUMINANCE, frame.width, frame.height, frame.planes[0]);
    if (frame.layout == MediaDecoder::NV12) {
        uploadPlane(1, GL_LUMINANCE_ALPHA, cw, ch, frame.planes[1]);
    } else {
        uploadPlane(1, GL_LUMINANCE, cw, ch, frame.planes[1]);
        uploadPlane(2, GL_LUMINANCE, cw, ch, frame.planes[2]);
    }
    glBindTexture(GL_TEXTURE_2D, 0);
    frameDirty = false;
}

void VideoWidget::paintGL()
{
    // QPainter 画字时会改 OpenGL 状态，所以每次都把要用的状态设一遍
    qreal ratio = devicePixelRatio();
    int w = int(width() * ratio);
    int h = int(height() * ratio);
    glViewport(0, 0, w, h);
    glDisable(GL_BLEND);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);

    if (hasFrame && glReady && frame.width > 0) {
        if (frameDirty)
            uploadFrame();

        // 保持比例：算出画面在窗口中间的位置，用 glViewport 只画在那块区域
        QSize size = QSize(frame.width, frame.height).scaled(w, h, Qt::KeepAspectRatio);
        glViewport((w - size.width()) / 2, (h - size.height()) / 2, size.width(), size.height());

        glUseProgram(program);
        // 纹理绑到 0、1、2 号纹理单元，再告诉着色器每个 sampler 用哪个单元
        for (int i = 0; i < 3; ++i) {
            glActiveTexture(GL_TEXTURE0 + i);
            glBindTexture(GL_TEXTURE_2D, textures[i]);
        }
        glUniform1i(locTexY, 0);
        glUniform1i(locTexU, 1);
        glUniform1i(locTexV, 2);
        glUniform1i(locLayout, frame.layout == MediaDecoder::NV12 ? 1 : 0);
        glUniform1f(locFullRange, frame.fullRange ? 1.0f : 0.0f);
        glUniform1f(locBt709, frame.bt709 ? 1.0f : 0.0f);
        glUniform2f(locTexel, 1.0f / frame.width, 1.0f / frame.height);
        glUniform1f(locTime, time.elapsed() / 1000.0f);

        // 顶点数据：每个点 4 个 float，前 2 个是位置，后 2 个是纹理坐标
        glBindBuffer(GL_ARRAY_BUFFER, vertexBuffer);
        glEnableVertexAttribArray(0);
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(GLfloat), reinterpret_cast<void *>(0));
        glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(GLfloat),
                              reinterpret_cast<void *>(2 * sizeof(GLfloat)));
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

        // 恢复，免得影响 Qt 自己的绘制
        glDisableVertexAttribArray(0);
        glDisableVertexAttribArray(1);
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        for (int i = 2; i >= 0; --i) {
            glActiveTexture(GL_TEXTURE0 + i);
            glBindTexture(GL_TEXTURE_2D, 0);
        }
        glUseProgram(0);
        glViewport(0, 0, w, h);
    } else if (!text.isEmpty()) {
        // 没有画面：写一行字
        QPainter painter(this);
        painter.setPen(QColor("#c9d6da"));
        QFont font = painter.font();
        font.setPointSize(13);
        painter.setFont(font);
        painter.drawText(rect().adjusted(20, 0, -20, 0), Qt::AlignCenter | Qt::TextWordWrap, text);
    }
}

// ---------------------------------------------------------------- 鼠标

void VideoWidget::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton)
        return;
    if (ignoreRelease)
        ignoreRelease = false;
    else
        clickTimer.start();
}

void VideoWidget::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton)
        return;
    clickTimer.stop();      // 是双击，取消前面那次单击
    ignoreRelease = true;
    emit doubleClicked();
}
