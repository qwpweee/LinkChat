#pragma once

#include <QDialog>
#include <QImage>
#include <QList>
#include <QPixmap>
#include <QTimer>
#include <QWidget>

#include <opencv2/core.hpp>

namespace Ui { class ImageEditor; }

// 显示图片，可以用鼠标拖出一个裁剪框（编辑窗口中间那块）
class CropView : public QWidget
{
    Q_OBJECT

public:
    explicit CropView(QWidget *parent = nullptr);
    void setImage(const QImage &image);   // 换图片，同时清掉裁剪框
    QRect selection() const;               // 裁剪框（图片像素坐标），没有返回空矩形
    void clearSelection();

signals:
    void selectionChanged();

protected:
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;

private:
    QRect imageRect() const;               // 图片画在窗口里的哪个位置
    QPoint toImage(const QPoint &pos) const;

    QImage image;
    QPixmap scaled;      // 缩放好的图片（窗口大小不变就不用每次重新缩放）
    QPoint start;        // 裁剪框的两个角（图片坐标）
    QPoint end;
    bool selecting;
    bool hasSelection;
};

// 图片查看 / 编辑窗口：发图片前编辑，或者点开聊天里的图片。
//
// 图片处理全部用 OpenCV：
//   读取     cv::imdecode（先用 QFile 读成字节，中文路径也没问题）
//   旋转     cv::rotate        翻转 cv::flip        裁剪 cv::Mat(roi)
//   缩小     cv::resize（INTER_AREA，缩小时最清晰）
//   效果     cv::cvtColor（黑白）、cv::transform（怀旧）、cv::filter2D（锐化）、
//            cv::GaussianBlur（柔化）、Mat::convertTo（提亮）
//   格式转换 cv::imencode：JPG / PNG / WEBP / BMP，JPG 和 WEBP 可以调质量
// 每一步改动前把图片存进 history，可以撤销。
class ImageEditor : public QDialog
{
    Q_OBJECT

public:
    ImageEditor(const QString &path, const QString &name, QWidget *parent = nullptr);
    ~ImageEditor();

    bool isLoaded() const;
    void setSendTarget(const QString &nick);   // “发送”按钮显示发给谁；空 = 没有聊天对象，隐藏发送

    static bool isImage(const QString &name);  // 按扩展名判断是不是图片
    // 用 OpenCV 读图并缩小成缩略图（最长边 maxSide），失败返回空 QImage
    static QImage thumbnail(const QString &path, int maxSide);

signals:
    // 点了“发送”：要发送的文件（没改过就是原文件，改过就是另存出来的新文件）
    void sendRequested(const QString &path);

private slots:
    void onRotateLeft();
    void onRotateRight();
    void onFlipH();
    void onFlipV();
    void onCrop();
    void onEffect(int index);
    void onUndo();
    void onReset();
    void onOptionsChanged();
    void updateInfo();          // 重新估算输出文件大小
    void onSave();
    void onSend();

private:
    void apply(const cv::Mat &result);   // 改动：旧图进撤销列表，显示新图
    void showImage();
    QByteArray encode(QString *extension) const;   // 按选择的尺寸、格式、质量编码
    cv::Mat resized() const;                        // 按“尺寸”缩小后的图
    bool unchanged() const;                         // 没改过、格式和尺寸也没变

    Ui::ImageEditor *ui;
    QString path;
    QString name;
    QString originalExt;        // 原来的格式（jpg / png / webp / bmp）
    cv::Mat original;           // 打开时的图
    cv::Mat image;              // 现在的图（BGR 或 BGRA）
    QList<cv::Mat> history;     // 撤销用
    QTimer infoTimer;           // 改选项后等一下再估算大小（编码大图要一点时间）
};
