# Kiến trúc và sơ đồ thành phần

Bắt đầu từ component diagram để thấy ranh giới tiến trình. Sau đó dùng
class diagram để tìm điểm vào trong code và [sơ đồ luồng](flows.md)
để theo dõi từng hành vi.

## Toàn hệ thống

```mermaid
flowchart LR
    subgraph Access["Namespace access"]
        rover["Rover 1 · 10.23.0.2"]
        rover2["Rover 2 · 10.23.0.3 · dual"]
        client["OpenSSH sftp client"]
        at["Linux TUN × 1 hoặc 2"]
        gnb["gtp_tunnel · gNB"]
        rover <--> at
        rover2 <--> at
        client <--> at
        at <--> gnb
    end

    subgraph Transport["Mạng truyền tải N3"]
        sw["switch namespace · Linux bridge hoặc l2_switch"]
        rt["router namespace · Linux routing hoặc ipv4_router"]
        sw <-->|"Ethernet 802.1Q · VLAN 100"| rt
    end

    subgraph Upf["Namespace upf"]
        upf["gtp_tunnel · UPF"]
        ut["Linux TUN × 1 hoặc 2"]
        ip["Linux IPv4 forwarding"]
        upf <--> ut
        ut <--> ip
    end

    subgraph Server["Namespace server"]
        health["HTTP probe · TCP 8080"]
        rtcm["RTCM replay · TCP 9000"]
        sftp["SSH/SFTP · TCP 2222"]
        file["Fixture RTCM"]
        export["SFTP export"]
        file --> rtcm
        sftp <--> export
    end

    subgraph Management["Ubuntu host"]
        cli["scripts/lab.sh"]
        cfg["Config gNB và UPF"]
        cli --> cfg
    end

    gnb <-->|"UDP 2152 · GTP-U"| sw
    rt <-->|"UDP 2152 · GTP-U"| upf
    ip <-->|"IPv4 · TCP"| health
    ip <-->|"IPv4 · TCP"| rtcm
    ip <-->|"IPv4 · TCP"| sftp
    cfg -.-> gnb
    cfg -.-> upf
```

| Thành phần | Điểm vào và trách nhiệm |
| --- | --- |
| Orchestrator | `scripts/lab.sh` dựng namespace, veth, VLAN, TUN, route và tiến trình. Profile `dual` còn tạo config phiên và gửi SIGHUP khi thử lỗi TEID. |
| L2 dataplane | `src/switch.cpp` mở các cổng Ethernet qua `PacketPort`. `Switch::ingest` xử lý VLAN, học MAC và chọn cổng ra. |
| L3 dataplane | `src/router.cpp` cấp cổng và route. `Router::ingest` xử lý ARP và IPv4. `Router::tick` làm aging và retry ARP. |
| N3 endpoint | `src/gtp_tunnel.cpp` gắn TUN, còn `src/tunnel/reactor.cpp` điều phối TUN, UDP và tín hiệu. `src/tunnel/session.cpp` đọc cấu hình, định danh phiên và lọc gói. |
| Ứng dụng GNSS | `src/rtcm_server.cpp` replay bản tin đã qua CRC. `src/rover_client.cpp` đọc TCP và tách bản tin RTCM. |
| Đích HTTP | `scripts/health.py` cung cấp `GET /health` để kiểm tra chiều đi và về của tunnel. |
| Truyền file | `src/sftp/main.cpp` mở listener, `Transport` và `SessionChannel` chạy SSHv2, `Sftp` xử lý file trong export. [Class diagram và luồng SSH/SFTP](sftp-spec.md#điểm-đọc-code) |

## L2 · Ethernet và VLAN

```mermaid
classDiagram
    class PacketPort {
        +read() optional
        +send(frame)
    }
    class Switch {
        -ports_
        -mac_table_
        +ingest(port, frame, now)
    }
    class SwitchPort {
        +trunk
        +vlans
    }
    class Transmission {
        +port
        +frame
    }
    Switch *-- SwitchPort : port policy
    Switch ..> Transmission : emits
    PacketPort ..> Transmission : runtime dispatch
```

`Switch` nhận frame và timestamp, trả danh sách frame cần gửi. Cổng thật
được mở ở phần runtime. Bảng MAC dùng khóa `(VID, MAC)`, nên cùng MAC
có thể tồn tại độc lập trên hai VLAN. Policy access/trunk quyết định
classification, flood domain và cách ghi tag ở đầu ra.

## L3 · IPv4 và ARP

```mermaid
classDiagram
    class Router {
        -neighbors_
        -pending_
        +ingest(port, frame, now)
        +tick(now)
    }
    class RouterPort {
        +mac
        +ip
        +prefix
        +mtu
    }
    class Ipv4PrefixTable~Route~ {
        -nodes_
        +insert(address, prefix, route)
        +lookup(address)
    }
    class Route {
        +network
        +prefix
        +port
        +next_hop
    }
    class Transmission {
        +port
        +frame
    }
    Router *-- RouterPort
    Router *-- Ipv4PrefixTable
    Ipv4PrefixTable *-- Route
    Router ..> Transmission : emits
```

Router nạp route kết nối trước, rồi nạp route tĩnh. Trie giữ route đầu tiên
ở cùng prefix. Mỗi lookup đi từ bit cao nhất của IPv4 và nhớ node có route
sâu nhất đã gặp. Lookup cần tối đa 32 bước. Bộ nhớ có thể tăng tới 32 node
cho một prefix mới chưa chia sẻ nhánh, nên thiết kế này ưu tiên cấu trúc
đơn giản và thời gian lookup có cận trên rõ ràng. IP router dùng ARP cache
riêng theo cổng. Queue chờ ARP có giới hạn để việc mất một neighbor
không chiếm hết bộ nhớ.

## N3 · GTP-U endpoint

```mermaid
classDiagram
    class TunnelReactor {
        -epoll_
        -udp_
        -signals_
        -tuns_
        -session_stats_
        +run()
        -reload()
    }
    class Config {
        +listen
        +sessions
    }
    class SessionTable {
        -entries_
        -receive_index_
        +receive(peer, datagram) Received
    }
    class Session {
        +device
        +peer
        +tx_teid
        +rx_teid
        +ue
        +role
        +accepts_inner(packet, from_tun)
    }
    class Fd {
        +get()
    }
    class DeviceFactory {
        +open(device) Fd
    }
    class SessionCounters {
        +tx
        +rx
        +tx_bytes
        +rx_bytes
        +unexpected_peer
        +unexpected_ue
    }
    TunnelReactor ..> DeviceFactory : opens packet endpoints
    TunnelReactor *-- Config
    TunnelReactor *-- Fd : socket and devices
    TunnelReactor *-- SessionCounters
    Config *-- SessionTable
    SessionTable *-- Session
```

Bảng phiên chứa dữ liệu và policy, kiểm thử được bằng byte buffer mà không
cần TUN. `TunnelReactor` là Adapter từ Linux file descriptor vào luồng
xử lý GTP-U. Nó áp dụng **Reactor pattern** với `epoll`, xử lý tối đa
32 gói mỗi lượt sẵn sàng của một FD, rồi chuyển sang FD tiếp theo.
Mọi cập nhật config chạy trong cùng event loop. UDP, TUN và signal FD
được đóng theo tuổi thọ của đối tượng `Fd` qua **RAII**. Factory được
truyền vào runtime tại startup. CLI sản phẩm mở TUN, còn test loopback
dùng datagram socket pair để đưa và nhận packet qua đúng event loop.

## Ứng dụng · Replay và parser RTCM

```mermaid
classDiagram
    class ReplayServer {
        -frames_
        -interval_
        -jobs_
        +accept_one(listener)
    }
    class ReplayJob {
        +done
        +worker
    }
    class Parser {
        +feed(bytes)
        +finish()
        +bad_crc()
    }
    class Fd {
        +get()
    }
    ReplayServer *-- ReplayJob : up to 8
    ReplayJob *-- Fd : client socket
    class Frame
    ReplayServer o-- Frame : shared immutable recording
    Parser ..> Frame : produces
```

`rtcm_server` tạo một collection frame bất biến, rồi các worker cùng
đọc collection đó. Mỗi worker có socket, nhịp phát và vị trí replay riêng.
`rover_client` là một CLI dùng `Parser` trực tiếp. Parser giữ phần bản tin
chưa đủ byte qua các lần `recv()`. Hai ứng dụng cùng tái sử dụng codec.

## Ứng dụng · HTTP probe

```mermaid
classDiagram
    class ThreadingHTTPServer
    class BaseHTTPRequestHandler
    class HealthHandler {
        +do_GET()
    }
    BaseHTTPRequestHandler <|-- HealthHandler
    ThreadingHTTPServer ..> HealthHandler : dispatch request
```

`HealthHandler` chỉ có một endpoint trả trạng thái. HTTP 200 từ rover
xác nhận ứng dụng đã gửi request TCP tới data network và nhận chiều về.

## Bản đồ độ phức tạp

| Đường xử lý | Cấu trúc | Giới hạn quan trọng |
| --- | --- | --- |
| Tra route IPv4 | `Ipv4PrefixTable<Route>` dùng binary radix trie | Tối đa 32 bước lookup. |
| Nhận G-PDU | Hash index theo RX TEID và vector session | Tối đa 64 phiên, lookup kỳ vọng O(1). |
| Gửi G-PDU | Chỉ số FD trong event loop map tới session | Buffer tái sử dụng, encode vào vùng nhớ có sẵn. |
| Học MAC L2 | Map có thứ tự theo `(VID, MAC)` | 4.096 entry. Aging hiện quét bảng khi nhận frame. |
| Phát RTCM | Dispatcher và worker theo kết nối | 8 socket client hoạt động. Gửi TCP bị chặn có timeout. |
