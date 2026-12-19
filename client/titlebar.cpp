#include "titlebar.h"

#include <QEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QPushButton>
#include <QScreen>
#include <QSizeGrip>

TitleBar::TitleBar(QWidget *parent)
    : QFrame(parent), grip(nullptr), canMaximize(true), dragging(false), maximized(false)
{
    setObjectName("titleBar");
    setFixedHeight(36);

    titleLabel = new QLabel(this);
    titleLabel->setObjectName("titleText");

    minButton = new QPushButton("—", this);
    maxButton = new QPushButton("□", this);
    closeButton = new QPushButton("✕", this);
    minButton->setObjectName("minButton");
    maxButton->setObjectName("maxButton");
    closeButton->setObjectName("closeButton");
    minButton->setToolTip("最小化");
    maxButton->setToolTip("最大化");
    closeButton->setToolTip("关闭");

    // 标题栏按钮不抢键盘焦点，也不当默认按钮（否则在对话框里按 Enter 可能触发关闭）
    QPushButton *buttons[3] = { minButton, maxButton, closeButton };
    for (int i = 0; i < 3; ++i) {
        buttons[i]->setFocusPolicy(Qt::NoFocus);
        buttons[i]->setAutoDefault(false);
    }

    QHBoxLayout *layout = new QHBoxLayout(this);
    layout->setContentsMargins(14, 0, 0, 0);
    layout->setSpacing(0);
    layout->addWidget(titleLabel);
    layout->addStretch();
    layout->addWidget(minButton);
    layout->addWidget(maxButton);
    layout->addWidget(closeButton);

    connect(minButton, &QPushButton::clicked, this, &TitleBar::onMinimizeClicked);
    connect(maxButton, &QPushButton::clicked, this, &TitleBar::onMaximizeClicked);
    connect(closeButton, &QPushButton::clicked, this, &TitleBar::onCloseClicked);
}

void TitleBar::setup(const QString &title, bool maximizable, bool resizable)
{
    QWidget *w = window();
    // 去掉系统标题栏和边框；保留 Qt::Window（视频窗口有父窗口，需要它才是独立窗口）
    w->setWindowFlag(Qt::FramelessWindowHint, true);
    w->setAttribute(Qt::WA_StyledBackground, true); // 让样式表里的背景和边框生效

    setTitle(title);
    canMaximize = maximizable;
    maxButton->setVisible(maximizable);

    if (resizable) {
        grip = new QSizeGrip(w);
        grip->setFixedSize(16, 16);
        w->installEventFilter(this); // 窗口大小变化时，把拖动块放回右下角
    }
}

void TitleBar::setTitle(const QString &title)
{
    titleLabel->setText(title);
    window()->setWindowTitle(title); // 任务栏上显示的名字
}

// ---------------------------------------------------------------- 拖动窗口

void TitleBar::mousePressEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton) {
        dragging = true;
        // 记下鼠标相对窗口左上角的位置，移动时保持这个相对位置不变
        dragOffset = event->globalPosition().toPoint() - window()->frameGeometry().topLeft();
        event->accept();
        return;
    }
    QFrame::mousePressEvent(event);
}

void TitleBar::mouseMoveEvent(QMouseEvent *event)
{
    if (!dragging || !(event->buttons() & Qt::LeftButton)) {
        QFrame::mouseMoveEvent(event);
        return;
    }
    QPoint globalPos = event->globalPosition().toPoint();

    // 最大化时拖动：先还原大小，并让鼠标仍然按在标题栏上对应比例的位置
    if (maximized) {
        double ratio = event->position().x() / double(width());
        toggleMaximize();
        QPoint inWindow = mapTo(window(), event->position().toPoint());
        dragOffset = QPoint(int(window()->width() * ratio), inWindow.y());
    }

    window()->move(globalPos - dragOffset);
    event->accept();
}

void TitleBar::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton)
        dragging = false;
    QFrame::mouseReleaseEvent(event);
}

void TitleBar::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (event->button() == Qt::LeftButton && canMaximize)
        toggleMaximize();
    QFrame::mouseDoubleClickEvent(event);
}

// ---------------------------------------------------------------- 三个按钮

void TitleBar::onMinimizeClicked()
{
    window()->showMinimized();
}

void TitleBar::onMaximizeClicked()
{
    toggleMaximize();
}

void TitleBar::onCloseClicked()
{
    window()->close(); // 会触发窗口的 closeEvent（视频窗口在那里挂断）
}

// 无边框窗口直接 showMaximized() 会盖住任务栏，所以自己设置成屏幕可用区域的大小
void TitleBar::toggleMaximize()
{
    QWidget *w = window();
    if (maximized) {
        w->setGeometry(normalGeometry);
        maximized = false;
        maxButton->setText("□");
        maxButton->setToolTip("最大化");
    } else {
        normalGeometry = w->geometry();
        w->setGeometry(w->screen()->availableGeometry());
        maximized = true;
        maxButton->setText("❐");
        maxButton->setToolTip("还原");
    }
    if (grip)
        grip->setVisible(!maximized);
}

bool TitleBar::eventFilter(QObject *watched, QEvent *event)
{
    if (grip && watched == window() && event->type() == QEvent::Resize) {
        QWidget *w = window();
        grip->move(w->width() - grip->width() - 2, w->height() - grip->height() - 2);
        grip->raise();
    }
    return QFrame::eventFilter(watched, event);
}
