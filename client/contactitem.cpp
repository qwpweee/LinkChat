#include "contactitem.h"
#include "ui_contactitem.h"

ContactItem::ContactItem(const QString &nick, const QString &user, QWidget *parent)
    : QWidget(parent), ui(new Ui::ContactItem)
{
    ui->setupUi(this);
    ui->avatar->setText(nick.left(1).toUpper());
    ui->nameLabel->setText(nick);
    ui->nameLabel->setToolTip("用户名：" + user);
    setOnline(false);
    setUnread(0);
}

ContactItem::~ContactItem()
{
    delete ui;
}

void ContactItem::setOnline(bool online)
{
    ui->statusLabel->setText(online ? "在线" : "离线");
    // 在线时头像是绿色，离线是灰色
    ui->avatar->setStyleSheet(online ? "background: #00796e;" : "background: #a7b6bd;");
}

void ContactItem::setUnread(int count)
{
    ui->unread->setVisible(count > 0);
    ui->unread->setText(count > 99 ? QString("99+") : QString::number(count));
}
