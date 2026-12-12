# IPC Sockets

IPC Sockets là chương trình minh họa giao tiếp giữa các tiến trình trên Linux,
được viết bằng C++17 và các Unix/POSIX system call. Hệ thống gồm một ứng dụng
chat nhiều client, dịch vụ nhận log và các chương trình demo những cách giao
tiếp khác nhau bằng socket.

Mục tiêu của dự án là giúp người dùng chạy và quan sát các mô hình IPC thực tế:
Unix domain stream socket, Unix domain datagram socket, `socketpair()` kết hợp
`fork()`, và chuyển file descriptor bằng `SCM_RIGHTS`. Ngoài ra, ứng dụng chat
có chế độ TCP tùy chọn để kết nối giữa hai máy trong mạng riêng.

## Hệ thống có những gì?

| Thành phần | Chức năng |
|---|---|
| `chat_server` | Server chat một tiến trình, dùng `poll()` để phục vụ nhiều client. Mặc định giao tiếp qua Unix domain socket. |
| `chat_client` | Client chạy trong terminal; hỗ trợ chat nhóm, nhắn riêng, xem danh sách người dùng và gửi file. |
| `log_server` | Nhận và hiển thị log qua Unix domain datagram socket. |
| `socketpair_demo` | Minh họa tiến trình cha và con trao đổi hai chiều qua `socketpair()` sau `fork()`. |
| `fdpass_demo` | Minh họa gửi file descriptor giữa các tiến trình bằng `SCM_RIGHTS`. |
| Chế độ TCP | Cho phép client chat từ máy khác kết nối tới server qua IPv4 TCP. Đây là chế độ mở rộng; Unix socket vẫn là mặc định. |

## Yêu cầu

- Ubuntu hoặc Linux có hỗ trợ Unix/POSIX socket.
- `g++` hỗ trợ C++17 và các công cụ build cơ bản.
- Không cần thư viện ngoài, không cần quyền root để build hoặc chạy.

Trên Ubuntu, cài compiler nếu máy chưa có:

```sh
sudo apt update
sudo apt install build-essential
```

## Cài đặt và build

Chuyển mã nguồn vào máy Linux/Ubuntu, mở terminal tại thư mục dự án, sau đó
chạy:

```sh
chmod +x build.sh run_demo.sh tests/smoke.sh
./build.sh
```

Các chương trình đã biên dịch được tạo trong thư mục `bin/`. Nếu build thành
công, có thể tiếp tục chạy chat hoặc demo bên dưới.

## Chạy hệ thống chat

Mở các terminal riêng tại thư mục dự án. Trước tiên chạy logger và server:

**Terminal 1 — logger**

```sh
./bin/log_server
```

**Terminal 2 — chat server**

```sh
./bin/chat_server
```

Sau đó mở một terminal cho mỗi người dùng:

**Terminal 3**

```sh
./bin/chat_client alice
```

**Terminal 4**

```sh
./bin/chat_client bob
```

Trong cửa sổ client, nhập nội dung bất kỳ để gửi tin nhắn nhóm. Các lệnh có
sẵn:

| Lệnh | Tác dụng |
|---|---|
| `/list` | Xem những người đang kết nối. |
| `/msg bob Xin chao Bob` | Gửi tin nhắn riêng cho người dùng `bob`. |
| `/send bob /duong/dan/toi/file` | Gửi file cho người dùng `bob`. |
| `/quit` | Thoát client. |

Có thể chạy nhiều client hơn bằng cách mở thêm terminal và dùng tên khác.
Server và client mặc định dùng socket `/tmp/ipcchat.sock`; có thể truyền đường
dẫn socket khác khi chạy:

```sh
./bin/chat_server /tmp/chat-demo.sock
./bin/chat_client alice /tmp/chat-demo.sock
```

## Gửi file

Trong client, dùng lệnh:

```text
/send <ten_nguoi_nhan> <duong_dan_file>
```

File nhận được lưu trong thư mục `received/` của client nhận. Tính năng này
hỗ trợ file từ 1 byte đến tối đa 5 MiB và chỉ xử lý một lượt truyền tại một
thời điểm. Đây là tính năng minh họa, không phải dịch vụ truyền file có resume
hay bảo đảm toàn vẹn bằng checksum.

## Chạy các demo IPC

Sau khi build, có thể chạy độc lập các chương trình:

```sh
./bin/socketpair_demo
./bin/fdpass_demo
```

`socketpair_demo` tạo kết nối hai chiều không cần tên giữa tiến trình cha và
con. `fdpass_demo` gửi một file descriptor qua Unix socket bằng `SCM_RIGHTS`;
nó minh họa việc chuyển quyền truy cập descriptor, không phải truyền nội dung
file qua tính năng chat.

Để chạy kịch bản tự động gồm logger, chat server, hai client và các demo:

```sh
./run_demo.sh
```

## Chat qua TCP giữa hai máy (tùy chọn)

Chỉ sử dụng chế độ này trên mạng riêng đáng tin cậy. Trên máy server, chọn
địa chỉ IPv4 của máy và một port, ví dụ:

```sh
./bin/chat_server --tcp 192.168.1.50 5050
```

Trên máy client, kết nối tới địa chỉ server:

```sh
./bin/chat_client --tcp 192.168.1.50 5050 bob
```

Cả hai máy cần có bản build của dự án. Chế độ TCP không có mật khẩu hay mã
hóa; không bind ra mạng công cộng hoặc mở port ra Internet. Logger vẫn chạy
cục bộ trên máy server và tiếp tục dùng Unix datagram socket.

## Kiểm tra

Chạy kiểm tra tổng thể bằng:

```sh
./tests/smoke.sh
```

Script sẽ build chương trình và kiểm tra các luồng chat, logger, gửi file,
`socketpair()`, `SCM_RIGHTS` và TCP loopback. TCP loopback chỉ xác nhận hoạt
động trên cùng máy, không thay thế việc thử kết nối thực tế giữa hai máy.

## Cấu trúc dự án

```text
README.md
build.sh
run_demo.sh
src/
  chat_server.cpp
  chat_client.cpp
  log_server.cpp
  chat_protocol.hpp
  socketpair_demo.cpp
  fdpass_demo.cpp
docs/
  ARCHITECTURE.md
  IMPLEMENTATION_LOG.md
  report.md
tests/
  smoke.sh
  tcp_smoke.py
```

## Giới hạn và tài liệu thêm

- Server chat dùng một tiến trình và `poll()`; đây là chương trình minh họa,
  không nhắm tới triển khai chat quy mô lớn.
- Gửi file có giới hạn 5 MiB, tuần tự và không hỗ trợ tiếp tục truyền khi bị
  gián đoạn.
- Chat TCP không cung cấp xác thực người dùng hoặc mã hóa.

Chi tiết thiết kế nằm trong [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md);
nhật ký triển khai và kiểm thử nằm trong
[docs/IMPLEMENTATION_LOG.md](docs/IMPLEMENTATION_LOG.md).
