# Kiểm thử RPL Lab

```sh
cmake -S rpl -B rpl/build -DCMAKE_BUILD_TYPE=Release
cmake --build rpl/build -j
ctest --test-dir rpl/build --output-on-failure
```

| CTest | Tiêu chí |
| --- | --- |
| `rpl_wire` | Golden bytes và checksum cho bốn message. DIO config, DIS predicates, prefix không tròn byte, bỏ qua TLV lạ, phát hiện truncation và sai checksum. |
| `rpl_timers` | Wrap tuyến tính/vòng tròn, cửa sổ lollipop, Trickle suppression và Imax, cờ Rank-Error qua hai inconsistent hop. |
| `rpl_discovery` | Root Rank, parent có DAGRank thấp hơn, unicast DIS không reset interval, đi lên được ở MOP 0 và không phát DAO. |
| `rpl_storing` | Cài route xuống, probe qua common ancestor, refresh từ DTSN và No-Path khi đổi parent. |
| `rpl_repair` | Cắt mạng Line, poison, mất đường xuống, reconnect, lan Version mới sau global repair. |
| `rpl_lifetime` | DAO trùng không kéo dài route, loại sequence cũ, No-Path từ đúng next hop, lifetime vô hạn và route expiry. |
| `rpl_lossy` | Link rớt gói làm DAO retry. Hai lần chạy cùng seed và cùng lệnh tạo cùng timeline. |
| `rpl_ui_api` | Chạy HTTP loopback thật qua engine C++. Probe trước/sau lỗi, reset mode, bước sự kiện và validate request. |

## Checklist trên trình duyệt

1. Mở Diamond với seed mặc định, probe N1 đến N4. Ngắt link N2–N4,
   tiến một giây và probe lại. Path phải chuyển sang N3.
2. Trong nhật ký, lọc **DIO** rồi chọn một dòng. Pane chi tiết phải có
   ICMPv6 Type 155, Code 1, checksum và bytes bắt đầu bằng `9b 01`.
3. Đặt lại Diamond ở MOP 0 và chạy đến khi đủ node. Probe N1 đến N4
   thất bại. Đổi chiều probe thì thành công.
4. Thu nhỏ viewport xuống 390 px, chọn Mesh và đặt lại. Topology,
   inspector, metric và timeline xếp dọc. Chọn được cả node và link.

Các lần thử cố định seed trong cùng bản build cho kết quả tái lập.
Để kiểm chứng trên phần cứng, cần tích hợp network adapter và so capture
với một implementation RPL ngoài simulator.
