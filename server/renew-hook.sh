#!/bin/sh
# 证书自动续期后重启聊天服务器，让它读取新证书。
# 安装：sudo cp renew-hook.sh /etc/letsencrypt/renewal-hooks/deploy/linkchat.sh
#       sudo chmod +x /etc/letsencrypt/renewal-hooks/deploy/linkchat.sh
systemctl restart linkchat-server
