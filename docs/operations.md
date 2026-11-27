# Vận hành lab nhiều phiên

## Demo trên Ubuntu

Chạy build theo [README](../README.md), sau đó mở profile `dual`.
Profile này dùng hai TUN cho mỗi endpoint và một socket UDP N3 cho
mỗi tiến trình tunnel.

```bash
sudo scripts/lab.sh up cpp dual
sudo scripts/lab.sh exec access curl --noproxy '*' --max-time 3 http://10.24.0.2:8080/health
sudo scripts/lab.sh exec access curl --noproxy '*' --max-time 3 --interface 10.23.0.3 http://10.24.0.2:8080/health

sudo scripts/lab.sh fault teid
# Lệnh đầu tiên phải timeout. Rover 2 vẫn trả HTTP 200.
sudo scripts/lab.sh exec access curl --noproxy '*' --max-time 3 http://10.24.0.2:8080/health
sudo scripts/lab.sh exec access curl --noproxy '*' --max-time 3 --interface 10.23.0.3 http://10.24.0.2:8080/health

sudo scripts/lab.sh fault clear
sudo kill -USR1 "$(cat build/lab-state/gnb.pid)"
sudo tail -n 15 build/lab-state/gnb.log
sudo scripts/lab.sh down
```

| Phiên | UE IPv4 | TUN gNB | TUN UPF | TEID uplink | TEID downlink |
| --- | --- | --- | --- | --- | --- |
| Rover 1 | 10.23.0.2 | tun-rover | tun-upf | 1001 | 1002 |
| Rover 2 | 10.23.0.3 | tun-rover2 | tun-upf2 | 2001 | 2002 |

Luồng bind nguồn `10.23.0.3` đi theo rule và routing table `10200`
trong namespace `access`. Luồng mặc định dùng `tun-rover`. Trên UPF,
mỗi đích UE có route `/32` về đúng TUN. Hai TUN ở gNB cùng một namespace
để tiện debug, nên bài demo kiểm tra phân luồng GTP-U và IP policy.
Cô lập thiết bị ở cấp OS có thể được thêm bằng một namespace riêng
cho từng rover.

## Cấu hình và kiểm tra trước khi chạy

```text
listen 192.0.2.2:2152
session tun-rover  198.51.100.2:2152 1001 1002 10.23.0.2 gnb
session tun-rover2 198.51.100.2:2152 2001 2002 10.23.0.3 gnb
```

Thứ tự trên dòng `session` là `TUN PEER TX_TEID RX_TEID UE_IP ROLE`.
Dấu `#` bắt đầu comment. Số TEID có thể viết dạng thập phân hoặc hexa
có tiền tố `0x`. Tên TUN và RX TEID phải duy nhất trong tiến trình, còn
TX TEID phải duy nhất cho từng peer. Cả địa chỉ và cổng nguồn UDP được
kiểm tra khi nhận. UE IP được kiểm tra theo vai trò và chiều truyền.

```sh
./build/gtp_tunnel --check-config /path/to/gnb.conf
./build/gtp_tunnel --config /path/to/gnb.conf
```

Dùng `--check-config` để kiểm tra cú pháp và bảng phiên khi chưa có TUN.
`--config` yêu cầu các interface TUN đã được tạo và cấu hình. Entry point
cũ `gtp_tunnel TUN LOCAL PEER TX_TEID RX_TEID` dành cho profile `single`.
Nó vẫn kiểm tra peer và TEID. Lọc theo UE và reload có trong chế độ file.

## Reload và đọc log

Cập nhật file bằng cách viết vào một file tạm cùng thư mục, chạy
`--check-config`, rồi rename đè file đang dùng trước khi gửi `SIGHUP`.
Giữ nguyên endpoint bind và danh sách TUN theo đúng thứ tự. Có thể thay
peer, TEID, địa chỉ UE và role với một lần reload. Áp dụng cấu hình ở
từng đầu theo kế hoạch để tránh hai đầu hiểu khác nhau về TEID.

- `gtp_tunnel_reloaded generation=N` xác nhận bảng mới đã có hiệu lực.
- `gtp_tunnel_reload_rejected generation=N` kèm lý do. Tiến trình tiếp tục dùng bảng cũ.
- `SIGUSR1` in snapshot. `gtp_session_stats` có số gói, số byte inner IP, `unexpected_peer` và `unexpected_ue` của từng TUN. `gtp_tunnel_stats` in tổng, gồm `unknown_teid`, `invalid` và `io_errors`.
- `SIGTERM` hay `SIGINT` in snapshot cuối rồi giải phóng socket và device FD. Stats là bộ đếm cộng dồn từ khi tiến trình chạy, qua cả những lần reload.

Chẩn đoán theo thứ tự: ping N3 kiểm tra mạng bên dưới, bắt gói UDP 2152
để đọc GTP-U, rồi so log của từng phiên với các byte inner IP. Xem
[các bước capture cụ thể](testing.md).
