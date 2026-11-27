# Kiểm thử và nghiệm thu

Lab chạy local. Bộ unit test kiểm tra các byte trên wire bằng dữ liệu xác định, còn bộ tích hợp chạy cả đường truyền qua Linux network namespace. Hai chế độ tích hợp dùng cùng bài thử để đối chiếu Linux bridge/router và switch/router C++.

## Chạy unit test

```bash
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

Unit test và hai bài loopback không cần root hoặc interface thật. Có thể chạy riêng test L2/L3 với compiler C++20 khi chưa có CMake.

```bash
mkdir -p build
g++ -std=c++20 -Wall -Wextra -Wpedantic -Isrc \
  tests/dataplane_test.cpp src/net/dataplane.cpp -o build/dataplane_test
./build/dataplane_test
```

| Phần | Hành vi được kiểm chứng |
| --- | --- |
| Switch VLAN | Flood trong đúng VLAN, gắn tag trên trunk, bỏ tag trên access, từ chối frame sai dạng hoặc VID ngoài allow list. |
| Switch FDB | Học MAC theo VLAN, chuyển unicast về cổng đã học, flood lại khi entry hết hạn, không gửi ngược về cổng ingress. |
| IPv4 forwarder | Longest-prefix match, ARP next-hop, phát gói đang chờ khi có ARP reply và đi thẳng khi có cache. |
| GTP-U | Hai phiên dùng chung endpoint, lọc peer/TEID/UE, reject config trùng, giữ interface khi reload. |
| Radix trie | So với linear scan trên 8.192 địa chỉ thử, gồm luật ưu tiên khi prefix bằng nhau. |
| GTP-U reactor loopback | Hai datagram socket pair thay TUN. UDP thật trên loopback. Kiểm tra encapsulation, demux, cấu hình trùng bị từ chối, reload hợp lệ chỉ đổi một phiên và counters sau SIGUSR1. |
| RTCM loopback | Hai TCP client nhận đồng thời, giới hạn tám client, shutdown có join. |
| IPv4 và ICMP | Thay MAC, giữ địa chỉ IP, giảm TTL và cập nhật checksum. Loại frame thiếu hoặc sai checksum. Khi TTL hết, phát ICMP Time Exceeded với trích dẫn gói nguồn đúng định dạng. |

## Chạy kiểm thử tích hợp

Chuẩn bị Ubuntu có quyền tạo network namespace, veth và TUN, có `/dev/net/tun` và các lệnh `ip`, `ping`, `curl`, `tcpdump`, `timeout`. Chế độ C++ cần thêm `ethtool`. Build ở user thường, rồi chạy test bằng quyền root.

```bash
sudo ./tests/integration.sh build both
```

Đổi `both` thành `linux` hoặc `cpp` để chạy riêng từng cấu hình. Script dùng prefix namespace và thư mục trạng thái dành riêng cho mỗi lần chạy. Khi test thất bại, nó lưu log và capture dạng text trong thư mục báo ở stderr. Mã thoát `77` cho biết thiếu điều kiện chạy được phát hiện trước khi dựng mạng.

| Ca thử | Điều kiện pass |
| --- | --- |
| Đường truyền và dịch vụ GNSS (F2–F5) | Ping được IP N3, ping được IP server qua GTP-U, HTTP trả đúng nội dung và rover kiểm tra được CRC của ít nhất ba bản tin RTCM. Capture trên `router:trunk0` có UDP đích 2152 trên VLAN 100. |
| Sai TEID (F6) | Hai IP N3 vẫn ping được. HTTP từ rover hết thời gian chờ và log gNB có số gói `unknown_teid` lớn hơn 0. Sau khi bỏ lỗi, HTTP lại phản hồi đúng. |
| Sai VLAN (F7) | N3 ping và HTTP cùng thất bại. Sau khi phục hồi VLAN, cả hai hoạt động trở lại. |
| Hai phiên và reload (F8–F9) | HTTP chạy từ cả hai UE. Đổi RX TEID của rover 1, kiểm tra rover 2 vẫn chạy và PID gNB giữ nguyên. Khôi phục TEID rồi chạy lại HTTP từ rover 1. |

Khi cần xem từng lớp, bắt gói ở TUN để đọc IPv4/TCP bên trong, rồi bắt ở interface trunk để xem Ethernet/802.1Q, IPv4 ngoài, UDP và GTP-U. Dùng địa chỉ hai đầu N3, TEID và địa chỉ IP trong để liên hệ các điểm capture. Khác biệt giữa lỗi VLAN và TEID là vị trí gói dừng: VLAN làm mất kết nối N3, còn TEID sai khiến gNB loại gói UDP đã đến được đầu nhận.

## Xác nhận thủ công TEID và TTL ngoài

Chạy `sudo ./scripts/lab.sh up cpp` rồi mở hai terminal capture trước khi gửi ping. Có thể lặp lại với `linux` để đối chiếu.

```bash
sudo ./scripts/lab.sh exec router tcpdump -nnevv -i trunk0 'vlan 100 and udp port 2152'
sudo ./scripts/lab.sh exec router tcpdump -nvv -i n3right 'udp port 2152'
```

Từ terminal thứ ba, gửi một ICMP Echo qua tunnel.

```bash
sudo ./scripts/lab.sh exec access ping -n -c 1 -I 10.23.0.2 10.24.0.2
```

Với cùng một gói UDP đi từ `192.0.2.2` đến `198.51.100.2`, TTL ngoài ở `n3right` phải thấp hơn TTL ngoài ở `trunk0` đúng 1. Chiều về đi qua hai interface theo thứ tự ngược lại. Dùng Wireshark xem GTP-U để xác nhận TEID chiều lên là 1001 và chiều xuống là 1002. Sau phép thử, chạy `sudo ./scripts/lab.sh down`.
