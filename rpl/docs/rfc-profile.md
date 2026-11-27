# Profile giao thức và phạm vi RFC

Lab dùng một interface ảo trên mỗi node, một **global RPL Instance ID 0**,
một grounded DODAG với preference 0 và một root được cấu hình trước. Địa chỉ link-local là
`fe80::N` và địa chỉ ULA là `fd00:1::N` với N là ID node. Control message
dùng link-local unicast hoặc multicast `ff02::1a`. Chọn **MOP 0** để chỉ
cài default route lên root hoặc **MOP 2** để cài thêm route unicast
storing. RFC 6550 §16 mô tả các nhóm năng lực theo mode. [RFC 6550 §5](https://www.rfc-editor.org/rfc/rfc6550.html#section-5) · [§6](https://www.rfc-editor.org/rfc/rfc6550.html#section-6) · [§16](https://www.rfc-editor.org/rfc/rfc6550.html#section-16)

| Hành vi | Code | Cách kiểm chứng |
| --- | --- | --- |
| RPL ICMPv6 Type 155, Codes 0–3, trường base và checksum | `wire.cpp` lưu field theo network byte order. Checksum dùng IPv6 pseudo-header có cả địa chỉ nguồn và đích. Parser kiểm tra kích thước các TLV, bỏ qua padding và TLV lạ hợp lệ. | Test `rpl_wire` đối chiếu octet cố định và checksum tính độc lập. |
| DIS multicast, unicast và Solicited Information | `Node::on(Dis)` kiểm predicate. Multicast hợp lệ là inconsistency của Trickle. Unicast phù hợp gọi DIO unicast kèm DODAG Configuration. | `rpl_discovery` và `rpl_wire`. |
| DIO, Version, Rank và Objective Function Zero | `Node::candidate`, `best_parent`, `set_parent` dùng DIO láng giềng và dấu hiệu reachability một hop. Root Rank bằng MinHopRankIncrease. | `rpl_discovery`, `rpl_repair`. |
| Trickle | `Trickle` chọn thời điểm gửi trong nửa sau của interval, suppress khi `c >= k` và tăng interval tới Imax. RPL coi `k=0` là không suppress. | `rpl_timers` và counter DIO. |
| DAO storing, route lifetime và DAO-ACK | `Node::advertise` gửi Target /128 với Transit không có Parent Address. `install_target` dùng Path Sequence và Path Lifetime, rồi lên lịch DAO chuyển tiếp. ACK ghép theo peer và DAOSequence. | `rpl_storing`, `rpl_lifetime`, `rpl_lossy`. |
| No-Path, local repair và global repair | `withdraw_from` gửi lifetime 0 về parent cũ nếu link còn up. Link-down báo NUD cho hai đầu. Poison DIO mang INFINITE_RANK khi mất hết parent. Root tăng Version cho global repair. | `rpl_storing`, `rpl_repair`. |
| RPL Packet Information trong đường đi mô phỏng | `Simulator::probe` đi bằng default route hoặc route storing. Một gói đi xuống giữ chiều down. `check_rank` mang cờ R và loại gói khi gặp inconsistency thứ hai. Storing có thể xóa route stale khi nhận Forwarding-Error mô phỏng. | `rpl_timers`, `rpl_repair`, probe trong UI. |

Nguồn cho các hành vi trong bảng. [RFC 6550 §6.2–6.7](https://www.rfc-editor.org/rfc/rfc6550.html#section-6.2) · [§7](https://www.rfc-editor.org/rfc/rfc6550.html#section-7) · [§8](https://www.rfc-editor.org/rfc/rfc6550.html#section-8) · [§9](https://www.rfc-editor.org/rfc/rfc6550.html#section-9) · [§11.2](https://www.rfc-editor.org/rfc/rfc6550.html#section-11.2) · [RFC 6206](https://www.rfc-editor.org/rfc/rfc6206.html#section-4.2) · [RFC 6552](https://www.rfc-editor.org/rfc/rfc6552.html#section-4)

## Các lựa chọn triển khai

### Parent và timer

OF0 của lab dùng `Rank = ParentRank + step_of_rank × MinHopRankIncrease`
với factor 1 và stretch 0. Mỗi link có *step* cấu hình được, từ 1 đến 9.
Phần trăm mất gói là một biến độc lập của mô hình link. Khi nhiều parent
hợp lệ, lab ưu tiên Version mới, Rank kết quả thấp, giữ parent hiện tại
nếu hòa, rồi xét thời điểm nghe DIO. Parent phải có DAGRank thấp hơn node.
Lab giữ giới hạn Rank theo Version và có hold-down ba Imin sau khi poison
để giảm nguy cơ chọn lại một node thuộc nhánh cũ. Global repair tái thiết
candidate set theo Version mới mà root phát qua DIO. [RFC 6550 §3.5](https://www.rfc-editor.org/rfc/rfc6550.html#section-3.5) · [§8.2](https://www.rfc-editor.org/rfc/rfc6550.html#section-8.2) · [RFC 6552 §4](https://www.rfc-editor.org/rfc/rfc6552.html#section-4)

Lab đặt Imin 256 ms, thêm tối đa 4 lần doubling và dùng k = 2.
DelayDAO là 180 ms. DAO có tối đa ba lần gửi tính cả lần đầu, mỗi lần
chờ ACK 360 ms. DAO cùng bước còn chờ có thể gom vào một bản tin.
Nếu route có lifetime hữu hạn, node sở hữu Target làm mới ở 75% thời
hạn. Những con số này là tham số thí nghiệm. DODAG Configuration mang
các tham số Trickle, Rank và lifetime. DelayDAO, retry và nhịp refresh
là policy cục bộ của lab. [RFC 6550 §6.7.6](https://www.rfc-editor.org/rfc/rfc6550.html#section-6.7.6) · [§9.5](https://www.rfc-editor.org/rfc/rfc6550.html#section-9.5) · [§17](https://www.rfc-editor.org/rfc/rfc6550.html#section-17)

### Sequence, expiry và trạng thái

DODAG Version, DTSN, DAOSequence và Path Sequence dùng vùng tuyến tính
ban đầu từ 240. `255 → 0` khởi đầu vùng vòng tròn 0..127. Trong vùng
vòng tròn, lab đo cửa sổ 16 theo khoảng cách serial qua cả điểm wrap
`127 → 0`. Với giá trị ngoài cửa sổ mà node không xác định được thứ tự,
lab giữ trạng thái đã biết. DAO trùng sequence có thể được ACK lại sau
khi mất ACK, và route giữ nguyên thời hạn đã cài. [RFC 6550 §7.2](https://www.rfc-editor.org/rfc/rfc6550.html#section-7.2) · [§9.3](https://www.rfc-editor.org/rfc/rfc6550.html#section-9.3) · [RFC 1982](https://www.rfc-editor.org/rfc/rfc1982.html)

Storing giữ một đường xuống được chọn cho mỗi `/128`. Khi Path Sequence
mới xuất hiện, route có thời hạn `PathLifetime × LifetimeUnit` theo
giây. Lifetime 255 biểu thị vô hạn và 0 thu hồi một đường qua neighbor
đã quảng bá nó. Router có thể giữ dấu thu hồi để tránh cài lại DAO stale.
Lần refresh do DTSN tăng có thể lan xuống cây trong profile storing
này. Các router truyền nguyên Path Sequence của Target do node khác sở
hữu. [RFC 6550 §6.7.8](https://www.rfc-editor.org/rfc/rfc6550.html#section-6.7.8) · [§9.2](https://www.rfc-editor.org/rfc/rfc6550.html#section-9.2) · [§9.6–9.9](https://www.rfc-editor.org/rfc/rfc6550.html#section-9.6)

### Ranh giới của lab

Control plane chạy giữa các node trong mô phỏng sự kiện rời rạc. UI
hiện byte của ICMPv6 control message, địa chỉ IPv6 và checksum. Probe
kiểm tra quyết định forwarding và ý nghĩa cờ R/F theo mô hình §11.2.
Phạm vi chưa gồm raw socket, IPv6 Neighbor Discovery trên interface thật,
encoding Hop-by-Hop RPL Option, traffic của thiết bị bên ngoài hay
kiểm thử tương tác với firmware RPL. Địa chỉ được cấp sẵn. NUD được
mô phỏng bằng trạng thái link. Đặt loss 100% sẽ làm mất gói nhưng chỉ thao
tác **Ngắt link** lập tức báo neighbor unreachable. [RFC 6550 §11.2](https://www.rfc-editor.org/rfc/rfc6550.html#section-11.2) · [§13](https://www.rfc-editor.org/rfc/rfc6550.html#section-13) · [RFC 6553](https://www.rfc-editor.org/rfc/rfc6553.html)

Các phần ngoài profile gồm secure control messages và Consistency
Check, MOP 1 và source routing, MOP 3 và multicast downward, nhiều
Instance hoặc root, địa chỉ cấp từ Prefix Information, route ngoài
DODAG và multipath Path Control. Codec có thể biểu diễn một số field
ngoài profile để đọc format, chẳng hạn DODAGID tùy chọn trong DAO.
Các errata và RFC cập nhật có thể mở rộng yêu cầu cho deployment
thực. [RFC 6550 và errata](https://www.rfc-editor.org/info/rfc6550)
