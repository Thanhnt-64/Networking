# RPL Lab

Lab C++20 chạy độc lập để học cách các router IPv6 trong một mạng LLN xây
DODAG, chọn parent, cài route xuống và hội tụ khi link thay đổi. Simulator
truyền bản tin ICMPv6 dạng byte giữa các node ảo. Giao diện tiếng Việt dùng
cùng engine với bộ kiểm thử. Phạm vi là profile RPL unsecured, MOP 0 và
MOP 2, theo RFC 6550. [RFC 6550](https://www.rfc-editor.org/rfc/rfc6550.html)

## Chạy trên Ubuntu

Cần CMake ≥ 3.20, compiler C++20 như GCC 11 trở lên và Python 3.
Các bước chạy từ thư mục gốc của repo.

```sh
cmake -S rpl -B rpl/build -DCMAKE_BUILD_TYPE=Release
cmake --build rpl/build -j
ctest --test-dir rpl/build --output-on-failure
python3 rpl/ui/serve.py
```

Mở `http://127.0.0.1:8765`. Khi khởi động, server mô phỏng ba giây
đầu của Diamond rồi dừng để m có topology xem ngay. Chọn **Đặt lại**
để về giây 0 và dùng **Bước** để đi qua từng sự kiện, **+1 s** để tiến
một giây hoặc **Chạy** để chạy liên tục. Lab chạy offline, không cần root
hay phần cứng vô tuyến. Dùng `--port` nếu cổng mặc định đã có chương trình
khác dùng.

## Ba bài thực hành

| Kịch bản | Thử trên giao diện | Kết quả cần quan sát |
| --- | --- | --- |
| **Diamond · đổi parent** | Giữ seed `6550`, MOP 2. Probe từ N1 tới N4. Mở tab Link, chọn `N2 ↔ N4`, ngắt link, bấm **+1 s**, rồi probe lại. | Đường xuống chuyển từ `N1 → N2 → N4` sang `N1 → N3 → N4`. Rank N4 tăng từ 768 lên 1024 nhưng phiên bản DODAG vẫn là 240. |
| **Line · partition và repair** | Chọn Line, đặt lại và chạy khoảng 4 giây mô phỏng. Ngắt `N2 ↔ N3` rồi tiến thêm vài giây. Nối lại link. Sau khi mạng hội tụ, bấm **Global repair** và tiếp tục chạy. | N3 và N4 mất parent, thấy `POISON` và route cũ bị thu hồi. Khi bấm Global repair, root tăng Version trước rồi các node khác chuyển Version qua DIO. |
| **Mesh · loss, retry và Trickle** | Chọn Mesh rồi chạy. Lọc mất gói/retry. Sau đó đặt lại cùng seed và lặp lại cùng thao tác. | Quan sát `DROP`, `RETRY` và DIO bị suppress. Chọn một DIO hay DAO để đọc header, checksum và bytes thật của message. |

Để đối chiếu **MOP 0 và MOP 2**, đặt lại Diamond lần lượt với từng mode,
chờ tất cả node tham gia, rồi probe N4 → N1 và N1 → N4. MOP 0 có đường
lên. MOP 2 có thêm đường xuống sau khi DAO hội tụ.

Trong tab Node, click root để xem các `/128` đã học. Cột **Seq** là
**Path Sequence** của từng Target. Trong timeline, **DAOSequence** là
counter để ghép DAO với DAO-ACK. Để xem No-Path do node chủ động gửi về
parent cũ vẫn còn reachable, đổi *OF0 step* của link `N2 ↔ N4` từ 1 lên
5 trong Diamond và tiến thêm vài giây.

## Dùng engine qua terminal

```sh
printf 'reset diamond 6550 2\nrun 3000\nprobe 1 4\nquit\n' | rpl/build/rpl_sim
```

Engine trả một JSON snapshot cho mỗi lệnh. `rpl_sim --help` in danh sách
lệnh. Giao diện chỉ đọc snapshot và gửi thao tác. Các quyết định định
tuyến nằm trong C++.

## Tài liệu phát triển

- [Phạm vi RFC, bảng đối chiếu và giới hạn](docs/rfc-profile.md)
- [Component, class, sequence và activity diagrams](docs/architecture.md)
- [Kế hoạch kiểm thử và cách tái lập kịch bản](docs/testing.md)
