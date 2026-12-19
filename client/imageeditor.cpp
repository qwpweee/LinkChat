#include "imageeditor.h"
#include "ui_imageeditor.h"

#include "filemanager.h"

#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QImageReader>
#include <QMouseEvent>
#include <QPainter>
#include <QStandardPaths>

#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <vector>

// ================================================================ OpenCV 小工具

// 用 OpenCV 读图片。先用 QFile 读成字节再 imdecode（cv::imread 在 Windows 上不认中文路径）
static cv::Mat readImage(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return cv::Mat();
    QByteArray bytes = file.readAll();
    if (bytes.isEmpty())
        return cv::Mat();
    QString ext = QFileInfo(path).suffix().toLower();
    // PNG、WEBP 可能有透明通道，按原样读；其他格式读成彩色，并按照片的 EXIF 方向自动转正
    int flags = (ext == "png" || ext == "webp") ? cv::IMREAD_UNCHANGED : cv::IMREAD_COLOR;
    cv::Mat image;
    try {
        cv::Mat data(1, int(bytes.size()), CV_8UC1, bytes.data());
        image = cv::imdecode(data, flags);
    } catch (const cv::Exception &) {
        return cv::Mat();
    }
    if (image.empty())
        return image;
    // 统一成 8 位 BGR 或 BGRA
    if (image.depth() == CV_16U)
        image.convertTo(image, CV_8U, 1.0 / 256);
    if (image.channels() == 1)
        cv::cvtColor(image, image, cv::COLOR_GRAY2BGR);
    if (image.channels() == 4) {
        double minAlpha = 0;
        cv::Mat alpha;
        cv::extractChannel(image, alpha, 3);
        cv::minMaxLoc(alpha, &minAlpha);
        if (minAlpha >= 255)   // 透明通道全是不透明，去掉，后面处理简单些
            cv::cvtColor(image, image, cv::COLOR_BGRA2BGR);
    }
    return image;
}

// OpenCV 的图（BGR / BGRA）转成 QImage 显示
static QImage toQImage(const cv::Mat &mat)
{
    cv::Mat rgb;
    if (mat.channels() == 4) {
        cv::cvtColor(mat, rgb, cv::COLOR_BGRA2RGBA);
        return QImage(rgb.data, rgb.cols, rgb.rows, int(rgb.step), QImage::Format_RGBA8888).copy();
    }
    cv::cvtColor(mat, rgb, cv::COLOR_BGR2RGB);
    return QImage(rgb.data, rgb.cols, rgb.rows, int(rgb.step), QImage::Format_RGB888).copy();
}

// 有透明通道的图转成不透明的（JPG、BMP 不支持透明）：透明的地方当作白色
static cv::Mat flattenOnWhite(const cv::Mat &bgra)
{
    cv::Mat bgr, alpha, alpha3, color, result;
    cv::cvtColor(bgra, bgr, cv::COLOR_BGRA2BGR);
    cv::extractChannel(bgra, alpha, 3);
    cv::cvtColor(alpha, alpha3, cv::COLOR_GRAY2BGR);
    alpha3.convertTo(alpha3, CV_32FC3, 1.0 / 255);
    bgr.convertTo(color, CV_32FC3);
    cv::Mat ones(alpha3.size(), CV_32FC3, cv::Scalar::all(1.0));
    cv::Mat mixed = color.mul(alpha3) + (ones - alpha3) * 255.0;   // 颜色 * 不透明度 + 白色 * 透明度
    mixed.convertTo(result, CV_8UC3);
    return result;
}

// 效果（编号和 effectCombo 里的顺序一样）。有透明通道时只处理颜色，透明度保持不变
static cv::Mat applyEffect(const cv::Mat &src, int effect)
{
    cv::Mat bgr, alpha, out;
    if (src.channels() == 4) {
        cv::cvtColor(src, bgr, cv::COLOR_BGRA2BGR);
        cv::extractChannel(src, alpha, 3);
    } else {
        bgr = src;
    }

    if (effect == 1) {            // 黑白
        cv::Mat gray;
        cv::cvtColor(bgr, gray, cv::COLOR_BGR2GRAY);
        cv::cvtColor(gray, out, cv::COLOR_GRAY2BGR);
    } else if (effect == 2) {     // 怀旧：每个像素乘一个 3x3 颜色矩阵（OpenCV 是 B、G、R 顺序）
        cv::Matx33f sepia(0.131f, 0.534f, 0.272f,
                          0.168f, 0.686f, 0.349f,
                          0.189f, 0.769f, 0.393f);
        cv::transform(bgr, out, sepia);
    } else if (effect == 3) {     // 锐化：中间 5，上下左右 -1
        float values[9] = { 0, -1, 0, -1, 5, -1, 0, -1, 0 };
        cv::Mat kernel(3, 3, CV_32F, values);
        cv::filter2D(bgr, out, -1, kernel);
    } else if (effect == 4) {     // 柔化：高斯模糊
        cv::GaussianBlur(bgr, out, cv::Size(0, 0), 2.0);
    } else if (effect == 5) {     // 提亮：像素 * 1.1 + 20
        bgr.convertTo(out, -1, 1.1, 20);
    } else if (effect == 6) {     // 自动对比度：只对亮度做直方图均衡，颜色不变
        cv::Mat ycrcb;
        cv::cvtColor(bgr, ycrcb, cv::COLOR_BGR2YCrCb);
        std::vector<cv::Mat> channels;
        cv::split(ycrcb, channels);
        cv::equalizeHist(channels[0], channels[0]);
        cv::merge(channels, ycrcb);
        cv::cvtColor(ycrcb, out, cv::COLOR_YCrCb2BGR);
    } else {
        out = bgr.clone();
    }

    if (!alpha.empty()) {
        cv::cvtColor(out, out, cv::COLOR_BGR2BGRA);
        cv::insertChannel(alpha, out, 3);
    }
    return out;
}

bool ImageEditor::isImage(const QString &name)
{
    QString ext = QFileInfo(name).suffix().toLower();
    return ext == "jpg" || ext == "jpeg" || ext == "png" || ext == "webp" || ext == "bmp" || ext == "gif";
}

QImage ImageEditor::thumbnail(const QString &path, int maxSide)
{
    cv::Mat image = readImage(path);
    if (image.empty()) {
        // OpenCV 读不了的（比如 GIF 动图）用 Qt 读第一帧
        QImageReader reader(path);
        reader.setAutoTransform(true);
        QImage qimage = reader.read();
        if (qimage.isNull())
            return QImage();
        return qimage.width() > maxSide || qimage.height() > maxSide
                   ? qimage.scaled(maxSide, maxSide, Qt::KeepAspectRatio, Qt::SmoothTransformation)
                   : qimage;
    }
    double scale = double(maxSide) / qMax(image.cols, image.rows);
    if (scale < 1.0) {
        cv::Mat small;
        cv::resize(image, small, cv::Size(), scale, scale, cv::INTER_AREA);   // 缩小用 INTER_AREA 最清楚
        image = small;
    }
    return toQImage(image);
}

// ================================================================ CropView

CropView::CropView(QWidget *parent)
    : QWidget(parent), selecting(false), hasSelection(false)
{
    setMinimumSize(320, 240);
    setCursor(Qt::CrossCursor);
}

void CropView::setImage(const QImage &newImage)
{
    image = newImage;
    scaled = QPixmap();
    clearSelection();
    update();
}

void CropView::clearSelection()
{
    hasSelection = false;
    selecting = false;
    update();
    emit selectionChanged();
}

QRect CropView::selection() const
{
    if (!hasSelection)
        return QRect();
    return QRect(start, end).normalized().intersected(QRect(QPoint(0, 0), image.size()));
}

// 图片按比例缩放后放在窗口中间
QRect CropView::imageRect() const
{
    if (image.isNull())
        return QRect();
    QSize size = image.size();
    if (size.width() > width() || size.height() > height())
        size = size.scaled(this->size(), Qt::KeepAspectRatio);
    return QRect(QPoint((width() - size.width()) / 2, (height() - size.height()) / 2), size);
}

QPoint CropView::toImage(const QPoint &pos) const
{
    QRect r = imageRect();
    if (r.isEmpty())
        return QPoint();
    int x = (pos.x() - r.x()) * image.width() / r.width();
    int y = (pos.y() - r.y()) * image.height() / r.height();
    return QPoint(qBound(0, x, image.width()), qBound(0, y, image.height()));
}

void CropView::resizeEvent(QResizeEvent *)
{
    scaled = QPixmap();   // 大小变了，重新缩放
}

void CropView::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.fillRect(rect(), QColor("#1d3340"));
    if (image.isNull())
        return;
    QRect r = imageRect();
    if (scaled.size() != r.size())
        scaled = QPixmap::fromImage(image.scaled(r.size(), Qt::IgnoreAspectRatio, Qt::SmoothTransformation));
    painter.drawPixmap(r.topLeft(), scaled);

    QRect sel = selection();
    if (!sel.isEmpty()) {
        // 图片坐标 -> 窗口坐标
        QRect box(r.x() + sel.x() * r.width() / image.width(), r.y() + sel.y() * r.height() / image.height(),
                  sel.width() * r.width() / image.width(), sel.height() * r.height() / image.height());
        // 框外面变暗，框是白色虚线
        QRegion outside = QRegion(r).subtracted(QRegion(box));
        painter.setClipRegion(outside);
        painter.fillRect(r, QColor(0, 0, 0, 130));
        painter.setClipping(false);
        painter.setPen(QPen(Qt::white, 1, Qt::DashLine));
        painter.drawRect(box.adjusted(0, 0, -1, -1));
        painter.drawText(box.adjusted(4, 2, 0, 0), Qt::AlignLeft | Qt::AlignTop,
                         QString("%1 × %2").arg(sel.width()).arg(sel.height()));
    }
}

void CropView::mousePressEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton || image.isNull())
        return;
    start = toImage(event->position().toPoint());
    end = start;
    selecting = true;
    hasSelection = false;
    update();
}

void CropView::mouseMoveEvent(QMouseEvent *event)
{
    if (!selecting)
        return;
    end = toImage(event->position().toPoint());
    hasSelection = true;
    update();
}

void CropView::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() != Qt::LeftButton || !selecting)
        return;
    selecting = false;
    QRect sel = selection();
    hasSelection = sel.width() >= 4 && sel.height() >= 4;   // 太小当作点了一下，不算
    update();
    emit selectionChanged();
}

// ================================================================ ImageEditor

static const char *Formats[] = { "jpg", "png", "webp", "bmp" };
static const int Sizes[] = { 0, 2560, 1920, 1280, 800 };   // 最长边；0 = 原图

ImageEditor::ImageEditor(const QString &filePath, const QString &fileName, QWidget *parent)
    : QDialog(parent), ui(new Ui::ImageEditor), path(filePath), name(fileName)
{
    ui->setupUi(this);
    setAttribute(Qt::WA_DeleteOnClose);
    setWindowTitle(name);

    ui->effectCombo->addItems(QStringList() << "效果…" << "黑白" << "怀旧" << "锐化" << "柔化" << "提亮" << "自动对比度");
    ui->sizeCombo->addItems(QStringList() << "原图" << "最长边 2560" << "最长边 1920" << "最长边 1280" << "最长边 800");
    ui->formatCombo->addItems(QStringList() << "JPG" << "PNG" << "WEBP" << "BMP");

    originalExt = QFileInfo(name).suffix().toLower();
    if (originalExt == "jpeg")
        originalExt = "jpg";
    int format = 0;   // 默认 JPG（GIF 等也转成 JPG）
    for (int i = 0; i < 4; ++i) {
        if (originalExt == Formats[i])
            format = i;
    }
    ui->formatCombo->setCurrentIndex(format);

    original = readImage(path);
    image = original;
    showImage();
    if (original.empty())
        ui->messageLabel->setText("无法打开这张图片");

    infoTimer.setSingleShot(true);
    infoTimer.setInterval(150);
    connect(&infoTimer, &QTimer::timeout, this, &ImageEditor::updateInfo);
    connect(ui->rotateLeftButton, &QPushButton::clicked, this, &ImageEditor::onRotateLeft);
    connect(ui->rotateRightButton, &QPushButton::clicked, this, &ImageEditor::onRotateRight);
    connect(ui->flipHButton, &QPushButton::clicked, this, &ImageEditor::onFlipH);
    connect(ui->flipVButton, &QPushButton::clicked, this, &ImageEditor::onFlipV);
    connect(ui->cropButton, &QPushButton::clicked, this, &ImageEditor::onCrop);
    connect(ui->effectCombo, QOverload<int>::of(&QComboBox::activated), this, &ImageEditor::onEffect);
    connect(ui->undoButton, &QPushButton::clicked, this, &ImageEditor::onUndo);
    connect(ui->resetButton, &QPushButton::clicked, this, &ImageEditor::onReset);
    connect(ui->sizeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &ImageEditor::onOptionsChanged);
    connect(ui->formatCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, &ImageEditor::onOptionsChanged);
    connect(ui->qualitySlider, &QSlider::valueChanged, this, &ImageEditor::onOptionsChanged);
    connect(ui->view, &CropView::selectionChanged, this, [this]() {
        ui->cropButton->setEnabled(!ui->view->selection().isEmpty());
    });
    connect(ui->cancelButton, &QPushButton::clicked, this, &QDialog::reject);
    connect(ui->saveButton, &QPushButton::clicked, this, &ImageEditor::onSave);
    connect(ui->sendButton, &QPushButton::clicked, this, &ImageEditor::onSend);

    ui->cropButton->setEnabled(false);
    onOptionsChanged();
    // 窗口大小按图片比例
    if (!original.empty()) {
        QSize size = QSize(original.cols, original.rows).scaled(1000, 640, Qt::KeepAspectRatio);
        resize(qMax(size.width() + 40, 760), size.height() + 150);
    }
}

ImageEditor::~ImageEditor()
{
    delete ui;
}

bool ImageEditor::isLoaded() const
{
    return !original.empty();
}

void ImageEditor::setSendTarget(const QString &nick)
{
    ui->sendButton->setVisible(!nick.isEmpty());
    ui->sendButton->setText("发送给 " + nick);
}

// ---------------------------------------------------------------- 编辑

void ImageEditor::apply(const cv::Mat &result)
{
    if (result.empty())
        return;
    history.append(image);   // 记下改之前的，撤销用
    image = result;
    showImage();
}

void ImageEditor::showImage()
{
    bool ok = !image.empty();
    ui->view->setImage(ok ? toQImage(image) : QImage());
    ui->undoButton->setEnabled(!history.isEmpty());
    ui->resetButton->setEnabled(!history.isEmpty());
    for (QPushButton *b : { ui->rotateLeftButton, ui->rotateRightButton, ui->flipHButton, ui->flipVButton,
                            ui->saveButton, ui->sendButton })
        b->setEnabled(ok);
    ui->effectCombo->setEnabled(ok);
    infoTimer.start();
}

void ImageEditor::onRotateLeft()
{
    cv::Mat out;
    cv::rotate(image, out, cv::ROTATE_90_COUNTERCLOCKWISE);
    apply(out);
}

void ImageEditor::onRotateRight()
{
    cv::Mat out;
    cv::rotate(image, out, cv::ROTATE_90_CLOCKWISE);
    apply(out);
}

void ImageEditor::onFlipH()
{
    cv::Mat out;
    cv::flip(image, out, 1);   // 1：左右翻转
    apply(out);
}

void ImageEditor::onFlipV()
{
    cv::Mat out;
    cv::flip(image, out, 0);   // 0：上下翻转
    apply(out);
}

void ImageEditor::onCrop()
{
    QRect sel = ui->view->selection();
    if (sel.isEmpty())
        return;
    // cv::Rect 取出一块（ROI），clone 复制成独立的图
    cv::Rect roi(sel.x(), sel.y(), sel.width(), sel.height());
    roi &= cv::Rect(0, 0, image.cols, image.rows);
    if (roi.width < 1 || roi.height < 1)
        return;
    apply(image(roi).clone());
}

void ImageEditor::onEffect(int index)
{
    ui->effectCombo->setCurrentIndex(0);   // 下拉框只是用来选，选完回到“效果…”
    if (index <= 0)
        return;
    apply(applyEffect(image, index));
}

void ImageEditor::onUndo()
{
    if (history.isEmpty())
        return;
    image = history.takeLast();
    showImage();
}

void ImageEditor::onReset()
{
    history.clear();
    image = original;
    showImage();
}

// ---------------------------------------------------------------- 输出

void ImageEditor::onOptionsChanged()
{
    int format = ui->formatCombo->currentIndex();
    bool lossy = format == 0 || format == 2;   // JPG、WEBP 有质量
    ui->qualityLabel->setVisible(lossy);
    ui->qualitySlider->setVisible(lossy);
    ui->qualityLabel->setText(QString("质量 %1").arg(ui->qualitySlider->value()));
    infoTimer.start();
}

cv::Mat ImageEditor::resized() const
{
    int maxSide = Sizes[ui->sizeCombo->currentIndex()];
    int longest = qMax(image.cols, image.rows);
    if (maxSide == 0 || longest <= maxSide)
        return image;
    double scale = double(maxSide) / longest;
    cv::Mat out;
    cv::resize(image, out, cv::Size(), scale, scale, cv::INTER_AREA);
    return out;
}

// 用 cv::imencode 编码成选择的格式
QByteArray ImageEditor::encode(QString *extension) const
{
    QString ext = Formats[ui->formatCombo->currentIndex()];
    *extension = ext;
    cv::Mat out = resized();
    if (out.channels() == 4 && (ext == "jpg" || ext == "bmp"))
        out = flattenOnWhite(out);

    std::vector<int> params;
    if (ext == "jpg") {
        params.push_back(cv::IMWRITE_JPEG_QUALITY);
        params.push_back(ui->qualitySlider->value());
    } else if (ext == "webp") {
        params.push_back(cv::IMWRITE_WEBP_QUALITY);
        params.push_back(ui->qualitySlider->value());
    } else if (ext == "png") {
        params.push_back(cv::IMWRITE_PNG_COMPRESSION);
        params.push_back(6);
    }
    std::vector<uchar> buffer;
    try {
        if (!cv::imencode("." + ext.toStdString(), out, buffer, params))
            return QByteArray();
    } catch (const cv::Exception &) {
        return QByteArray();
    }
    return QByteArray(reinterpret_cast<const char *>(buffer.data()), int(buffer.size()));
}

// 没做任何修改：直接用原文件（不重新压缩，不损失画质）
bool ImageEditor::unchanged() const
{
    return history.isEmpty() && ui->sizeCombo->currentIndex() == 0
           && originalExt == Formats[ui->formatCombo->currentIndex()] && ui->qualitySlider->value() == 85;
}

void ImageEditor::updateInfo()
{
    if (image.empty())
        return;
    cv::Mat out = resized();
    qint64 originalSize = QFileInfo(path).size();
    QString text = QString("%1 × %2").arg(out.cols).arg(out.rows);
    if (unchanged()) {
        text += "  ·  " + FileManager::sizeText(originalSize) + "（原图）";
    } else {
        QString ext;
        QByteArray data = encode(&ext);
        text += "  ·  约 " + FileManager::sizeText(data.size()) + "（原来 " + FileManager::sizeText(originalSize) + "）";
    }
    ui->infoLabel->setText(text);
}

void ImageEditor::onSave()
{
    QString ext = Formats[ui->formatCombo->currentIndex()];
    QString folder = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
    QString target = QFileDialog::getSaveFileName(this, "另存为", folder + "/" + QFileInfo(name).completeBaseName() + "." + ext);
    if (target.isEmpty())
        return;
    bool ok;
    if (unchanged()) {
        QFile::remove(target);
        ok = QFile::copy(path, target);
    } else {
        QByteArray data = encode(&ext);
        QFile file(target);
        ok = !data.isEmpty() && file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
    }
    ui->messageLabel->setText(ok ? "已保存到 " + QDir::toNativeSeparators(target) : "保存失败");
}

void ImageEditor::onSend()
{
    if (unchanged()) {
        emit sendRequested(path);
        accept();
        return;
    }
    // 改过：编码后存到“文件位置”里（文件名后面加 (1) 之类，不覆盖已有文件），发送这个新文件
    QString ext;
    QByteArray data = encode(&ext);
    QString dir = FileManager::storageDir();
    QDir().mkpath(dir);
    QString target = FileManager::freeName(dir, QFileInfo(name).completeBaseName() + "." + ext);
    QFile file(target);
    if (data.isEmpty() || !file.open(QIODevice::WriteOnly) || file.write(data) != data.size()) {
        ui->messageLabel->setText("无法保存编辑后的图片：" + QDir::toNativeSeparators(target));
        return;
    }
    file.close();
    emit sendRequested(target);
    accept();
}
