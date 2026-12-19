#pragma once

#include <QFrame>
#include <QPoint>
#include <QRect>

class QLabel;
class QPushButton;
class QSizeGrip;

// 自定义标题栏，像微信、QQ 那样：
//   - 去掉系统自带的标题栏和边框（无边框窗口）
//   - 按住标题栏拖动窗口（重写鼠标事件实现）
//   - 双击标题栏最大化 / 还原
//   - 自己画的 最小化、最大化、关闭(×) 按钮，鼠标移到 × 上变红
//   - 可选：右下角拖动改变窗口大小
//
// 用法：在 .ui 里放一个 QFrame，“提升为” TitleBar，
// 然后在窗口构造函数里 setupUi() 之后调用 ui->titleBar->setup(...)。
class TitleBar : public QFrame
{
    Q_OBJECT

public:
    explicit TitleBar(QWidget *parent = nullptr);

    // title：标题文字；canMaximize：是否显示最大化按钮；resizable：右下角能否拖动改变大小
    void setup(const QString &title, bool canMaximize, bool resizable);
    void setTitle(const QString &title);
    void toggleMaximize();   // 最大化 / 还原（双击标题栏或最大化按钮时调用）

protected:
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;  // 窗口大小变化时摆放右下角的拖动块

private slots:
    void onMinimizeClicked();
    void onMaximizeClicked();
    void onCloseClicked();

private:

    QLabel *titleLabel;
    QPushButton *minButton;
    QPushButton *maxButton;
    QPushButton *closeButton;
    QSizeGrip *grip;          // 右下角改变大小的拖动块

    bool canMaximize;
    bool dragging;            // 正在拖动窗口
    QPoint dragOffset;        // 鼠标按下时，鼠标相对窗口左上角的位置
    bool maximized;           // 自己记录的最大化状态
    QRect normalGeometry;     // 最大化之前窗口的位置和大小，用于还原
};
