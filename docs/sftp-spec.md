# SSHv2 và SFTP v3 trong lab 5G GNSS

Rover tải bản ghi RTCM mẫu hoặc gửi một file mới vào data network sau UPF.
Client OpenSSH `sftp` trong namespace `access` kết nối tới `10.24.0.2:2222`
bằng TCP. Gói IPv4 bên trong đi qua TUN, GTP-U trên N3 và UPF trước khi tới
`sftp_server` trong namespace `server`. TCP dùng socket Linux. Các message và
trạng thái của SSHv2 và SFTP v3 do code C++ của lab xử lý. `libcrypto` của
OpenSSL cung cấp sinh số ngẫu nhiên, X25519, SHA-256, Ed25519, AES và HMAC.

## Chạy thử trên Ubuntu

Build theo README với `libssl-dev` (OpenSSL 1.1.1 trở lên), `openssl` và
`openssh-client`. Ví dụ dưới đây dùng thư mục build mặc định và tải file về
một thư mục tạm. Có thể thay `linux` bằng `cpp` để dùng switch và router C++.

```bash
sudo ./scripts/lab.sh up linux
sftp_state="$PWD/build/lab-state/sftp"
download=$(mktemp -d)
sudo ./scripts/lab.sh exec access sftp -F /dev/null -b - -P 2222 \
  -i "$sftp_state/rover_ed25519" -oIdentitiesOnly=yes -oIdentityAgent=none \
  -oStrictHostKeyChecking=yes -oGlobalKnownHostsFile=/dev/null \
  -o "UserKnownHostsFile=\"$sftp_state/known_hosts\"" lab@10.24.0.2 <<EOF
ls
get demo.rtcm3 "$download/demo.rtcm3"
put "$download/demo.rtcm3" rover-$(basename "$download").rtcm3
bye
EOF
sudo cmp -- "$sftp_state/export/demo.rtcm3" "$download/demo.rtcm3"
sudo ./scripts/lab.sh down
```

Lần `up` đầu tiên tạo `$LAB_STATE/sftp` với quyền `0700`. Cấu hình mặc định
dùng user `lab`, khóa riêng của server ở `host.pem`, khóa rover dạng OpenSSH
ở `rover_ed25519` và public key ở `rover_ed25519.pub`. Lệnh
`sftp_server --host-public-key HOST_KEY_PEM` xuất public key để `lab.sh` ghi
trực tiếp vào `known_hosts` cho `[10.24.0.2]:2222`. Đó là giá trị mà OpenSSH
đối chiếu khi xác minh chữ ký trao đổi khóa.

`export/demo.rtcm3` là fixture RTCM tổng hợp dành cho tải file. `LAB_RTCM_FILE`
chọn bản ghi cho tiến trình replay TCP/9000. `down` giữ khóa, log và file export
để lần `up` tiếp theo dùng lại. Dùng `LAB_STATE` mới nếu muốn bộ khóa và export
mới. Mỗi lệnh `put` cần tên đích mới.

## Luồng một phiên

```mermaid
sequenceDiagram
    participant C as OpenSSH sftp client
    participant T as SSH Transport
    participant H as SessionChannel
    participant S as Sftp
    participant F as Export directory
    C->>T: TCP connect, SSH-2.0 identification
    T-->>C: SSH-2.0 identification
    C->>T: KEXINIT
    T-->>C: KEXINIT
    C->>T: ECDH_INIT
    T-->>C: ECDH_REPLY and NEWKEYS
    C->>T: NEWKEYS
    C->>T: Encrypted userauth request with Ed25519 signature
    T-->>C: USERAUTH_SUCCESS
    C->>H: Open session channel, request subsystem sftp
    H-->>C: OPEN_CONFIRMATION, CHANNEL_SUCCESS
    C->>H: CHANNEL_DATA with SFTP INIT
    H->>S: Complete SFTP message
    S-->>H: VERSION 3
    H-->>C: CHANNEL_DATA with VERSION 3
    C->>H: CHANNEL_DATA with OPEN / WRITE / CLOSE
    H->>S: Requests with ID, handle and offset
    S->>F: Stage OPEN and WRITE, publish at CLOSE
    S-->>H: HANDLE or STATUS with request ID
    H-->>C: CHANNEL_DATA within peer window
    C->>H: CHANNEL_EOF
    H-->>C: CHANNEL_EOF and CHANNEL_CLOSE
    C->>H: CHANNEL_CLOSE
```

## Phần SSHv2

### Trao đổi khóa và xác thực

| Phần thương lượng | Giá trị lab hỗ trợ |
|---|---|
| Key exchange | `curve25519-sha256` |
| Host key và khóa rover | `ssh-ed25519` |
| Cipher hai chiều | `aes128-ctr` |
| MAC hai chiều | `hmac-sha2-256` |
| Compression hai chiều | `none` |
| Authentication | `publickey` cho một username và một Ed25519 public key cấu hình lúc khởi động |
| Channel | Một channel `session`, một request `subsystem` tên `sftp` |

1. Hai bên đổi identification line. `KEXINIT` chứa cookie ngẫu nhiên và danh
   sách thuật toán. Kết nối cần có thuật toán chung ở từng danh sách.
2. Client và server đổi X25519 public key tạm thời. Sau khi tính shared secret
   `K`, `Transport` encode `K` dưới dạng `mpint` dương tối giản. Exchange hash
   `H` là SHA-256 của hai identification string, hai payload `KEXINIT`, host
   key, hai public key tạm thời và `K`, theo thứ tự trong RFC 8731. Server ký
   `H` bằng host key. OpenSSH đối chiếu host key với `known_hosts` và kiểm tra
   chữ ký trước khi chấp nhận server.
3. Sau `NEWKEYS`, mỗi chiều có AES context, IV, MAC key và sequence number riêng.
   Session ID chính là `H` của lần trao đổi đầu tiên. Lab sinh IV, khóa AES và
   khóa MAC với các nhãn `A/B`, `C/D` và `E/F` theo RFC 4253. Khi client quảng
   bá `kex-strict-c-v00@openssh.com`, server đặt lại sequence number lúc chuyển
   sang khóa mới theo strict KEX. Các phiên thông thường giữ sequence liên tục.
4. Sau `ssh-userauth`, client có thể thăm dò public key bằng request chưa ký.
   `USERAUTH_PK_OK` xác nhận key khớp cấu hình. `USERAUTH_SUCCESS` chỉ được gửi
   sau khi chữ ký Ed25519 hợp lệ cho SSH string chứa session ID và phần request
   từ message type đến hết public key blob.

### Framing và flow control

```text
SSH binary packet
uint32 packet_length | byte padding_length | payload | padding | MAC

SSH_MSG_CHANNEL_DATA payload
byte type | uint32 recipient_channel | string data

SFTP v3 trong luồng data của channel
uint32 length | byte type | uint32 request_id | fields
```

Số nguyên trên wire dùng big-endian. Một SSH `string` gồm `uint32 length`
rồi đúng số byte của dữ liệu. `packet_length` của SSH tính từ `padding_length`
đến hết padding. Với cipher đã bật, server mã hóa từ `packet_length` đến hết
padding, rồi nối HMAC tính trên `uint32 sequence || plaintext packet`. Khi
nhận, server giải mã block đầu để biết kích thước, kiểm tra giới hạn, đọc đủ
gói và xác minh MAC trước khi chuyển payload lên tầng trên.

ID channel thuộc phía nhận. Ví dụ, server gửi `CHANNEL_DATA` với ID được
client cung cấp trong `CHANNEL_OPEN`. Hai bên công bố receive window và kích
thước DATA tối đa. Khi hết credit, dữ liệu chờ `CHANNEL_WINDOW_ADJUST` trước
khi gửi tiếp. `SessionChannel` dùng độ dài SFTP để ghép request dở dang qua
nhiều `CHANNEL_DATA`, đọc được nhiều request liền nhau và chia response theo
window của client. Khi nhận EOF, server gửi phần output còn lại rồi gửi
`exit-status`, `CHANNEL_EOF` và `CHANNEL_CLOSE`.

## Phần SFTP v3

`length` tính từ `type` đến hết message. Hai message khởi tạo `INIT` và
`VERSION` mang `uint32 version` ngay sau `type`. Client báo version từ 3 trở
lên nhận `VERSION 3`. Mỗi request sau đó mang `request_id` và response lặp lại
ID để client ghép đúng kết quả khi gửi nhiều request liên tiếp.

| Tác vụ | Message | Response |
|---|---|---|
| Chuẩn hóa đường dẫn | `REALPATH` | `NAME` với đường dẫn trong export |
| Tra metadata | `STAT`, `LSTAT`, `FSTAT` | `ATTRS` với size và mode |
| Liệt kê thư mục gốc | `OPENDIR`, `READDIR` | `HANDLE`, sau đó `NAME` theo lô và `STATUS EOF` |
| Tải file | `OPEN` với `READ`, `READ`, `CLOSE` | `HANDLE`, `DATA` hoặc `STATUS EOF`, `STATUS OK` |
| Gửi file mới | `OPEN` với `WRITE/CREAT/TRUNC` và `EXCL` tùy chọn, `WRITE`, `CLOSE` | `HANDLE`, `STATUS OK` khi ghi thành công hoặc hoàn tất publish |

`OPEN` và `OPENDIR` trả handle opaque. Trong lab, đó là SSH string chứa một
số 32-bit do phiên cấp. `READ` và `WRITE` có offset 64-bit. `READ` kèm độ dài
tối đa cần đọc. `WRITE` kèm string dữ liệu. Mỗi handle thuộc riêng phiên đã
mở nó.

Client nhìn thấy export dưới đường dẫn `/`. Chỉ file thường với tên dài tối
đa 128 byte, gồm chữ cái ASCII, chữ số, `.`, `_`, `-` và bắt đầu bằng ký tự
khác `.` được phục vụ. Server mở một directory FD và dùng `openat` với
`O_NOFOLLOW` hoặc `fstatat` với `AT_SYMLINK_NOFOLLOW` để truy cập file. Upload
ghi vào file `.sftp-*` quyền `0600` trong cùng thư mục. `CLOSE` chạy `fsync`
rồi `linkat` để đưa file đầy đủ ra tên đích trong một thao tác. Nếu tên đã
tồn tại, `linkat` thất bại. Lỗi ghi hoặc mất kết nối trước `CLOSE` khiến file
tạm bị loại khi handle được giải phóng.

| SFTP status | Khi trả về |
|---|---|
| `0 OK` | `WRITE` hoặc `CLOSE` thành công |
| `1 EOF` | Hết file hoặc hết mục trong thư mục |
| `2 NO_SUCH_FILE` | File nguồn hoặc đối tượng được tra cứu vắng mặt |
| `3 PERMISSION_DENIED` | Đường dẫn ngoài phạm vi, đọc symlink, sai loại handle hoặc tên upload đã tồn tại |
| `4 FAILURE` | Handle không tồn tại, vượt giới hạn file/response hoặc lỗi I/O |
| `5 BAD_MESSAGE` | Truncated field hoặc metadata sai định dạng trong request có ID |
| `8 OP_UNSUPPORTED` | Opcode ngoài bảng hoặc kiểu `OPEN` ngoài profile |

### Giới hạn vận hành

- Profile học tập xử lý tuần tự một kết nối, một channel và lần KEX đầu tiên.
  Mở lại kết nối để đổi khóa. Các yêu cầu shell, exec và forwarding nhận phản
  hồi từ chối của SSH.
- 10 giây cho một lần đọc hoặc ghi identification line hay SSH packet. Giới
  hạn 128 KiB mỗi SSH packet trước MAC và 64 MiB packet trên wire mỗi chiều
  cho cả kết nối. `SIGTERM` và `SIGINT` đánh thức `poll` để dừng server.
- SFTP message dài tối đa 128 KiB sau trường `length`. Một `DATA` response
  mang tối đa 128 KiB trừ 9 byte dành cho type, ID và string length. Channel
  server quảng bá window 256 KiB và data tối đa 32 KiB mỗi gói, giữ tối đa
  4 MiB response đang chờ credit.
- File tối đa 8 MiB, 16 handle mở mỗi phiên và 512 file thường được liệt kê.
  `READDIR` trả tối đa 16 mục một lần. Server cấp quyền upload `0600` và đọc
  metadata do client gửi để kiểm tra cấu trúc.

## Điểm đọc code

| File | Điểm bắt đầu |
|---|---|
| `src/sftp/main.cpp` | Mở TCP socket, đọc khóa và export, xử lý vòng đời kết nối. |
| `src/sftp/wire.hpp` | `Reader` và `Writer` đọc/ghi kiểu dữ liệu trên wire và kiểm tra độ dài. |
| `src/sftp/ssh_transport.cpp` | `key_exchange`, `Transport::receive` và `Transport::send` thực hiện KEX và SSH packet framing. |
| `src/sftp/ssh_crypto.cpp` | Tách các lời gọi OpenSSL cho khóa, ký, kiểm tra chữ ký, hash và HMAC. |
| `src/sftp/ssh_server.cpp` | `authenticate` kiểm tra public key. `SessionChannel` quản lý channel và khôi phục luồng SFTP. |
| `src/sftp/sftp.cpp` | `Sftp::dispatch` xử lý opcode. `StagedUpload` giữ FD và file tạm theo vòng đời handle. |

```mermaid
classDiagram
    class Transport {
        +exchange_versions()
        +receive()
        +send(payload)
    }
    class SessionChannel {
        +run()
        -receive_data(message)
        -flush_responses()
    }
    class Sftp {
        +handle(message)
        -dispatch(type, id, fields)
        -close_handle(request, number)
    }
    class StagedUpload {
        +write(offset, bytes)
        +publish(target)
    }
    SessionChannel --> Transport : dùng
    SessionChannel *-- Sftp
    Sftp *-- StagedUpload : giữ qua handle upload
    Sftp ..> Reader
    Sftp ..> Writer
```

## Kiểm thử và đọc log

Chạy bài loopback với client OpenSSH thật và một bộ khóa tạo riêng cho test.
Test so byte file tải lên và tải xuống, gửi file vài MiB để qua nhiều cửa sổ
SSH, kiểm tra host key/user key sai, đường dẫn ngoài export, upload vượt giới
hạn và mất kết nối trước `CLOSE`.

```bash
cmake --build build --target sftp_server
ctest --test-dir build -R '^sftp_loopback$' --output-on-failure
```

`sudo ./tests/integration.sh build both` tải fixture qua tunnel ở cả hai chế
độ và dùng source `10.23.0.3` sau khi đổi TEID của rover 1 trong profile
`dual`. [Điều kiện và cách chạy kiểm thử tích hợp](testing.md)

Xem `build/lab-state/sftp.log` để đối chiếu `sftp_server_ready`,
`sftp_ssh_keys_ready`, `sftp_ssh_authenticated` và `sftp_subsystem_started`.
`sftp_upload_closed` báo số byte đã publish. `sftp_session_closed` ghi lý do
khi phiên bị lỗi. Dùng `sftp -vvv` để xem client đang ở bước nào. Capture ở
`access:tun-rover` thấy TCP/2222 và SSH. Capture ở `router:trunk0` thấy gói
giữa hai đầu N3 qua UDP/2152. Sau `NEWKEYS`, payload SFTP nằm trong SSH đã mã hóa.

## Đặc tả tham chiếu

- Kiểu dữ liệu, transport, xác thực và channel SSHv2. [RFC 4251](https://www.rfc-editor.org/rfc/rfc4251) · [RFC 4253](https://www.rfc-editor.org/rfc/rfc4253) · [RFC 4252](https://www.rfc-editor.org/rfc/rfc4252) · [RFC 4254](https://www.rfc-editor.org/rfc/rfc4254)
- AES-CTR, HMAC-SHA2-256, Ed25519 và Curve25519. [RFC 4344](https://www.rfc-editor.org/rfc/rfc4344) · [RFC 6668](https://www.rfc-editor.org/rfc/rfc6668) · [RFC 8709](https://www.rfc-editor.org/rfc/rfc8709) · [RFC 8731](https://www.rfc-editor.org/rfc/rfc8731)
- Wire format và message của SFTP v3. [IETF Internet-Draft `draft-ietf-secsh-filexfer-02`](https://www.ietf.org/archive/id/draft-ietf-secsh-filexfer-02.txt)
