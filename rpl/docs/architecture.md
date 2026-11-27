# Kiến trúc RPL Lab

## Component diagram

```mermaid
flowchart LR
    Browser["Trình duyệt · HTML/CSS/JS"]
    Http["serve.py · HTTP localhost"]
    Cli["rpl_sim · JSON lines"]
    Sim["Simulator · đồng hồ và hàng đợi"]
    Nodes["Node × N · control plane"]
    Codec["wire · ICMPv6 codec"]
    Timers["Trickle và lollipop counters"]

    Browser <-->|"HTTP + JSON"| Http
    Http <-->|"stdin và stdout"| Cli
    Cli --> Sim
    Sim <-->|"NodeIo · timer và chuyển phát"| Nodes
    Sim --> Codec
    Nodes --> Timers
```

`rpl_core` không dùng HTTP, giao diện hay thư viện từ project 5G.
`rpl_sim` là một adapter chuyển lệnh text thành thao tác trên engine,
rồi tạo snapshot JSON. Python phục vụ frontend và giữ một tiến trình
C++ sống qua nhiều request. Khi test chạy headless, CTest gọi trực tiếp
engine hoặc API đã gắn engine thật.

## Class diagram

```mermaid
classDiagram
    class NodeIo {
        <<interface>>
        +now()
        +step(source, neighbor)
        +schedule(node, timer, delay, token)
        +transmit(source, destination, control)
        +note(node, kind, text)
    }
    class Simulator {
        -scheduled_
        -nodes_
        -log_
        +run(duration)
        +step_event()
        +set_link(index, up, loss, cost)
        +probe(source, target)
    }
    class Node {
        -rank_
        -version_
        -parent_
        -neighbors_
        -routes_
        +on_control(sender, multicast, control)
        +on_timer(timer, token)
        +on_link(peer, up)
    }
    class Trickle {
        -interval_
        -consistent_
        +begin_interval(generator)
        +reset()
        +should_transmit()
    }
    class DownRoute {
        +via
        +sequence
        +lifetime
        +expires
        +reachable
    }
    class Event {
        +when
        +order
        +data
    }

    NodeIo <|.. Simulator
    Simulator *-- Node
    Simulator *-- Event
    Node ..> NodeIo
    Node *-- Trickle
    Node *-- DownRoute
```

Mỗi Node chỉ được hỏi reachability và cost của neighbor trên một hop.
Nó không biết topology đầy đủ khi chọn parent. Min-heap sắp sự kiện theo
`(when, order)`, đảm bảo thứ tự ổn định nếu hai timer cùng đến hạn. Link
có epoch. Nếu link đổi trạng thái trong khi packet đang bay, engine loại
delivery thuộc epoch cũ. Các delivery multicast cùng chia sẻ buffer
ICMPv6 bất biến. Token trong sự kiện timer tránh dùng lại lịch đã bị
thay thế do Trickle reset hoặc chuyển Version.

## Sequence · Tham gia DODAG và cài đường xuống

```mermaid
sequenceDiagram
    participant S as Sensor
    participant P as Relay / DAO parent
    participant R as Root

    S->>P: DIS tới ff02::1a
    P->>P: Trickle inconsistency
    P->>S: DIO quảng bá Version, Rank và Config
    S->>S: Kiểm neighbor và chọn preferred parent theo OF0
    S->>S: Chờ DelayDAO
    S->>P: DAO unicast Target ULA /128, K=1
    P-->>S: DAO-ACK echo DAOSequence
    P->>P: Cài route qua Sensor và gom DAO
    P->>R: DAO với sequence của Relay và Path Sequence gốc
    R-->>P: DAO-ACK
    R->>P: Probe xuống theo route đã học
    P->>S: Forward tới Target /128
```

Ở MOP 0, flow dừng ở bước chọn parent và default route hướng lên.
Ở MOP 2, router lưu cả next hop cho Target đi xuống.

## Sequence · Link down và chọn lại parent

```mermaid
sequenceDiagram
    participant UI as Thao tác ngắt link
    participant V as Simulator
    participant N as Node bị mất parent
    participant B as Neighbor còn lại
    participant R as Root

    UI->>V: Link down
    V->>N: Thông báo một hop không còn reachable
    N->>N: Loại neighbor và tính lại candidate
    alt Có alternate parent hợp lệ
        N->>B: DAO với Path Sequence mới sau DelayDAO
        B->>R: Quảng bá đường xuống mới
    else Không còn parent
        N->>N: Rank vô hạn, bắt đầu hold-down
        N->>B: DIO poison theo Trickle nếu B còn reachable
        N->>N: Hết hold-down, tìm parent qua DIS và DIO
    end
```

Nếu parent cũ vẫn reachable lúc đổi đường, Node gửi No-Path về parent
đó để thu hồi nhánh trước. Nếu cạnh bị cắt hẳn, router đầu bên kia nhận
tín hiệu NUD mô phỏng và dọn route qua link lỗi. Root chỉ tăng Version khi
chạy global repair. Local repair nằm trong cùng Version.

## Activity · Request đồng thời và engine tuần tự

```mermaid
flowchart TD
    UI["Browser gửi GET state hoặc POST command"]
    Worker["HTTP worker kiểm tra origin và payload"]
    Lock["Lấy khóa Engine"]
    Write["Gửi một dòng lệnh qua stdin"]
    Run["C++ cập nhật state hoặc tiến đồng hồ"]
    Read["Đọc hết một JSON snapshot"]
    Unlock["Nhả khóa"]
    Render["Browser cập nhật topology và timeline"]

    UI --> Worker --> Lock --> Write --> Run --> Read --> Unlock --> Render
```

Python có thể xử lý nhiều HTTP request trên các worker khác nhau. Khóa
bao trọn cặp lệnh và response để một request không đọc nhầm snapshot
của request khác. Engine C++ xử lý sự kiện trên một luồng và một đồng hồ
mô phỏng. JavaScript giữ queue lệnh ở trình duyệt để các click, bước chạy
và thao tác reset được gửi cùng thứ tự.

## Đọc code theo đường đi

| Việc cần tìm | File |
| --- | --- |
| Layout, link, event heap, loss và probe | `src/simulator.cpp` |
| Học DIO, chọn parent, lịch DAO và route hết hạn | `src/node.cpp` |
| ICMPv6 base, TLV và checksum | `src/wire.cpp` |
| Sequence window và Trickle | `include/rpl/timers.hpp` |
| CLI, JSON snapshot | `src/main.cpp` |
| Local HTTP và render | `ui/serve.py`, `ui/app.js` |
