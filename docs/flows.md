# Sequence và activity diagram

Đọc cùng [component và class diagrams](component-diagrams.md).
Các đường đi dưới đây dùng profile `dual` trừ khi ghi rõ.

## Sequence · Uplink và downlink của rover 1

```mermaid
sequenceDiagram
    participant R as Rover 1
    participant G as gNB reactor
    participant S as Switch 802.1Q
    participant N as Router IPv4
    participant U as UPF reactor
    participant D as Data network server

    R->>G: Gói IP nguồn 10.23.0.2 qua tun-rover
    G->>G: Kiểm tra UE và ghi G-PDU TEID 1001
    G->>S: Outer UDP 2152 trên access port
    S->>N: Thêm VLAN 100 trên trunk
    N->>U: Tra IP ngoài, giảm TTL và đổi MAC
    U->>U: Tra RX TEID 1001, kiểm tra peer và UE
    U->>D: Bơm inner IP qua tun-upf, Linux route sang server
    D->>U: Gói trả về có đích 10.23.0.2 qua tun-upf
    U->>N: G-PDU TEID 1002
    N->>S: Forward theo outer IP, cổng VLAN 100
    S->>G: Bỏ tag khi ra access port
    G->>G: Tra RX TEID 1002, kiểm tra peer và UE
    G->>R: Ghi inner IP vào tun-rover
```

Cặp TEID cho rover 2 là 2001/2002. Hai phiên dùng chung hai địa chỉ IPv4
ngoài và cổng UDP 2152. Trên capture, inner IPv4 và TEID là hai nơi có thể
xác định gói thuộc phiên nào.

## Sequence · Router xử lý ARP cache miss

```mermaid
sequenceDiagram
    participant I as Ingress port
    participant R as Router
    participant T as Ipv4PrefixTable
    participant A as ARP cache và pending queue
    participant E as Egress port / neighbor

    I->>R: Ethernet frame chứa IPv4
    R->>R: Kiểm tra header IPv4, TTL và checksum
    R->>T: lookup(destination)
    T-->>R: Longest matching route
    R->>R: Kiểm MTU cổng ra, giảm TTL và tính lại checksum
    R->>A: Tìm MAC theo cổng ra và next hop
    alt Cache hit
        A-->>R: Next hop MAC
        R->>E: Frame đã cập nhật TTL và MAC
    else Cache miss
        R->>A: Giữ gói trong pending queue
        R->>E: ARP request nếu chưa có yêu cầu đang chờ
        alt Nhận ARP reply
            E-->>R: ARP reply
            R->>A: Học MAC và lấy các gói đang chờ
            R->>E: Gửi các frame đã đóng header Ethernet
        else Chưa nhận phản hồi
            loop Router::tick cho đến khi hết số lần thử
                R->>E: Retry ARP khi đến hạn
            end
            R->>A: Dọn queue đã hết hạn
        end
    end
```

## Sequence · Nạp lại cấu hình phiên GTP-U

```mermaid
sequenceDiagram
    participant O as Operator hoặc lab.sh
    participant F as File cấu hình
    participant E as Event loop
    participant C as Config loader
    participant S as Active session table

    O->>F: Viết file tạm rồi rename thành config đang dùng
    O->>E: SIGHUP qua signalfd
    E->>C: Parse file thành candidate độc lập
    C->>C: Kiểm tra TUN, RX TEID và TX TEID theo peer
    C-->>E: Candidate hoặc lỗi
    alt Config hợp lệ, listen và thứ tự TUN giữ nguyên
        E->>S: Swap toàn bộ bảng phiên
        E->>E: Tăng generation và ghi log reloaded
    else File lỗi hoặc thay danh sách interface
        E->>E: Ghi log reload_rejected
        E->>S: Tiếp tục dùng bảng phiên hiện tại
    end
```

Một lần reload được áp dụng giữa hai lượt xử lý, trong duy nhất một tiến
trình. Nếu đổi TEID giữa hai đầu, người vận hành cần phối hợp thứ tự cập
nhật. Kịch bản lỗi chủ động đổi riêng RX TEID của rover 1 ở gNB để tạo sai
khớp. Rover 2 vẫn dùng mapping hiện có.

## Sequence · Bản tin RTCM bị chia qua nhiều TCP read

```mermaid
sequenceDiagram
    participant W as ReplayJob
    participant T as TCP
    participant R as rover_client
    participant P as Parser
    W->>T: Gửi bytes của frame RTCM
    T-->>R: recv trả một phần frame
    R->>P: feed(chunk 1)
    P-->>R: Chưa có frame hoàn chỉnh
    T-->>R: recv trả phần còn lại và có thể thêm frame sau
    R->>P: feed(chunk 2)
    P->>P: Đọc length, đủ byte thì kiểm CRC-24Q
    P-->>R: Các frame hợp lệ đã ghép xong
    R->>R: Ghi rtcm_valid và thời gian nhận
```

## Activity · RTCM dispatcher và các worker song song

```mermaid
flowchart TD
    subgraph Main["Main thread · socket acceptor"]
        load["Đọc fixture và tạo danh sách frame bất biến"]
        wait["poll listen FD và signal FD"]
        event{"Sự kiện"}
        cap{"Có slot trống hoặc worker đã done?"}
        accept["Tạo ReplayJob và chuyển quyền sở hữu socket"]
        reject["Đóng kết nối mới và log capacity"]
        stop["request_stop cho tất cả jthread"]
        join["Hủy các ReplayJob và join"]
        exit["Thoát tiến trình"]
        load --> wait --> event
        event -->|TCP accept| cap
        cap -->|Có| accept --> wait
        cap -->|Hết slot| reject --> wait
        event -->|SIGINT hoặc SIGTERM| stop --> join --> exit
    end

    subgraph Worker["Một ReplayJob · lặp song song tối đa 8 worker"]
        first["Bắt đầu từ frame đầu tiên"]
        send["Gửi đủ frame với TCP send timeout"]
        check{"Gửi xong và còn chạy?"}
        pace["Chờ interval, có thể đánh thức bằng stop_token"]
        done["Đóng socket rồi đặt done bằng atomic release"]
        first --> send --> check
        check -->|Có| pace --> send
        check -->|Dừng hoặc lỗi| done
    end

    accept -.->|spawn| first
    stop -.->|yêu cầu hủy| pace
    done -.->|main quan sát bằng atomic acquire| cap
    done -.->|join hoàn tất| join
```

Khác với các worker RTCM chạy song song, gNB và UPF mỗi tiến trình chỉ
có một thread xử lý gói. `epoll` báo nhiều FD sẵn sàng để loop phân lượt
xử lý. Config và counters được cập nhật tuần tự ở chính thread đó.
