#pragma once

#include <QWidget>

namespace Ui { class ContactItem; }

// 联系人列表（QListWidget）里每一行显示的控件：
// 头像（昵称首字）、昵称、在线状态、未读消息数
class ContactItem : public QWidget
{
    Q_OBJECT

public:
    ContactItem(const QString &nick, const QString &user, QWidget *parent = nullptr);
    ~ContactItem();

    void setOnline(bool online);
    void setUnread(int count);

private:
    Ui::ContactItem *ui;
};
