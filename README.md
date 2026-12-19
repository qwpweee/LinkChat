# LinkChat

LinkChat 是一套基于 C++17 和 Qt 6 的即时通讯系统。两个人可以分别用 Windows 客户端和浏览器登录同一台服务器，互加联系人、收发消息和文件，也可以直接发起音视频通话。

## 从哪里读代码

| 目录 | 主要功能 |
| --- | --- |
| [client](client) | Windows 桌面端。用 Qt Widgets 构建聊天界面，使用 FFmpeg 播放音视频，用 OpenCV 处理图片和视频画面。 |
| [server](server) | 处理注册登录、联系人、历史消息和通话转发。SQLite 保存业务数据，附件按内容哈希去重。 |
| [web](web/index.html) | 浏览器客户端。通过 WebSocket 与服务端通信，页面随服务端一起编译，无需单独部署前端。 |
| [common](common/protocol.h) | 桌面端和服务端共用的消息类型、包头格式与编解码函数。 |

要了解跨端通话的实现，可以从 [chatserver.cpp](server/chatserver.cpp) 的呼叫处理逻辑读起。服务器将呼叫请求转给联系人，对方接听后再转发 JPEG 视频帧和 PCM 音频。

## 先用浏览器试用

准备 CMake 3.16 或更高版本、C++17 编译器、Qt 6 的 Core、Network、Sql 模块和 SQLite 驱动。在仓库根目录运行以下命令。

```sh
cmake -S server -B build/server
cmake --build build/server
./build/server/LinkChatServer --no-tls
```

仅在隔离的测试环境中使用 `--no-tls`。服务默认监听所有网络接口，请限制外部访问。

1. 分别在普通窗口和隐私窗口打开 [本地网页端](http://localhost:5051)，注册两个测试账号。
2. 用用户名添加联系人，发送一条消息，再从另一个窗口回复。
3. 测试通话时允许浏览器访问摄像头和麦克风。使用两台设备时建议戴耳机。

修改 [web/index.html](web/index.html) 后，重新构建并重启服务即可更新内置页面。

## 构建 Windows 客户端

客户端已在 Windows 上编译通过。构建需要 Qt 6.5 或更高版本，包含 Widgets、Network、Multimedia、OpenGL 和 OpenGLWidgets。准备与编译器匹配的 FFmpeg 共享库和 OpenCV（core、imgproc、imgcodecs）。客户端使用 Windows 的 winmm 音频接口。

在已配置 Qt 的 Windows 开发终端中执行以下命令，将示例路径替换为本机路径。FFmpeg 目录应包含 include、lib 和 bin，OpenCV_DIR 指向包含 OpenCVConfig.cmake 的目录。

```powershell
cmake -S client -B build/client -DFFMPEG_ROOT="D:/ffmpeg" -DOpenCV_DIR="D:/opencv"
cmake --build build/client --config Release
```

## 部署与数据

服务默认启用 TLS。将证书和私钥保存在仓库外，启动时传入实际路径。

```sh
./build/server/LinkChatServer --cert /path/to/fullchain.pem --key /path/to/privkey.pem
```

桌面端默认连接端口为 `5050`，浏览器通过 `https://你的域名:5051` 访问。可用 `--port` 和 `--web-port` 修改端口。数据库默认为工作目录下的 `linkchat.db`，附件默认存放在数据库旁的 `files/`。备份时请同时保留两者。

Linux 部署可参考 [systemd 服务配置](server/linkchat-server.service) 和 [证书续期脚本](server/renew-hook.sh)，使用前请核对域名和安装路径。
