/*
 * ============================================================================
 * TỆP: ce224_hmac.c
 * VAI TRÒ: Cài đặt thuần ISO C11 (Zero-Allocation, không phụ thuộc thư viện
 *          mật mã ngoài) cho thuật toán băm SHA-256 (FIPS 180-4), chữ ký
 *          HMAC-SHA256 (FIPS 198-1 / RFC 4231) và so sánh thời gian hằng.
 *
 * INPUT / OUTPUT:
 *   - Input : Khóa bí mật PSK, dữ liệu nhị phân / thông số cảm biến ESP32 và
 *             chữ ký hex cần kiểm chứng.
 *   - Output: Mã băm 32 byte, chuỗi hex 64 ký tự hoặc kết quả bool hợp lệ.
 *
 * QUAN HỆ VỚI CÁC TỆP KHÁC:
 *   - Cài đặt các hàm đã khai báo trong ce224_hmac.h.
 *   - Liên kết với server_tcp.c để xác thực gói tin telemetry TCP từ ESP32.
 *   - Liên kết với test_tcp_unit.c để kiểm chứng vector chuẩn RFC 4231.
 *
 * LƯU Ý BẢO MẬT & NHÚNG (ARM64 / ZERO-ALLOC):
 *   - 100% cấp phát trên stack (không dùng malloc/free), kích thước stack rất
 *     nhỏ (~350 byte cho HMAC-SHA256), phù hợp cả Linux nhúng lẫn vi điều khiển.
 *   - Mọi phép tính đều dùng số nguyên không dấu cố định độ rộng (uint32_t,
 *     uint64_t) để phép cộng tràn tự nhiên theo modulo 2^32 (chuẩn C11 không UB).
 *   - Xóa sạch mảng chứa khóa tạm (k_block, ipad, opad, inner_hash) sau khi
 *     tính HMAC để giảm thiểu nguy cơ rò rỉ khóa bí mật trên vùng nhớ stack.
 * ============================================================================
 */
#include "ce224_hmac.h"

/* <stdio.h>: Cung cấp snprintf() để dựng chuỗi chuẩn hóa canonical cho gói cảm biến */
#include <stdio.h>
/* <string.h>: Cung cấp memset(), memcpy(), strlen() cho thao tác bộ đệm an toàn */
#include <string.h>

/* --------------------------------------------------------------------------
 * STRUCT: sha256_ctx_t (Nội bộ — không lộ ra file header)
 * Mục đích: Lưu trạng thái làm việc trung gian của thuật toán băm SHA-256 theo
 *           kiểu luồng (init -> update nhiều lần -> final).
 * -------------------------------------------------------------------------- */
typedef struct {
    uint32_t state[8]; /* 8 thanh ghi trạng thái H0..H7 (8 x 32 bit = 256 bit đầu ra SHA-256) */
    uint64_t bitlen;   /* Tổng số bit dữ liệu ĐÃ NÉN qua các khối 64 byte (dùng ghi vào cuối padding) */
    uint8_t  data[64]; /* Bộ đệm tích lũy 1 khối đầu vào SHA-256 (đúng 64 byte = 512 bit) */
    size_t   datalen;  /* Số byte hiện đang nằm chờ trong bộ đệm data[] (0 .. 63) */
} sha256_ctx_t;

/* --------------------------------------------------------------------------
 * BẢNG HẰNG SỐ: g_k256[64] (FIPS 180-4 Mục 4.2.2)
 * Mục đích: 64 hằng số vòng lặp (round constants) chuẩn của SHA-256.
 * Nguồn gốc toán học: 32 bit đầu tiên phần thập phân của căn bậc ba 64 số
 *                     nguyên tố đầu tiên (2, 3, 5, 7, ..., 311), dùng để phá
 *                     tính đối xứng giữa các vòng nén.
 * Lưu ý nhúng: Khai báo static const để trình biên dịch đặt vào vùng nhớ chỉ
 *              đọc (.rodata), không tốn RAM động và không lộ ra ngoài file.
 * -------------------------------------------------------------------------- */
static const uint32_t g_k256[64] = {
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U,
    0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
    0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
    0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
    0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
    0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
    0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
    0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
    0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
    0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
    0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U,
    0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
    0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U,
    0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
    0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
    0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U
};

/* --------------------------------------------------------------------------
 * HÀM NỘI BỘ: rotr32
 * Mục đích: Xoay phải vòng tròn (Rotate Right) giá trị 32-bit x đi n bit.
 *           Các bit bị đẩy ra bên phải sẽ vòng ngược lại điền vào bên trái.
 * Tham số:
 *   - x: Từ 32-bit không dấu cần xoay.
 *   - n: Số bit xoay phải (phải thỏa 1 <= n <= 31).
 * Trả về: Kết quả 32-bit sau khi xoay vòng phải n bit.
 * Lưu ý ARM64: GCC ở mức -O2 sẽ tự tối ưu phép toán này thành đúng 1 lệnh
 *              phần cứng ROR (Rotate Right) trong 1 chu kỳ xung nhịp!
 * -------------------------------------------------------------------------- */
static inline uint32_t rotr32(uint32_t x, uint32_t n)
{
    /* (x >> n) đẩy n bit thấp ra ngoài; (x << (32 - n)) đưa đúng n bit đó lên đầu trái */
    return (x >> n) | (x << (32U - n));
}

/* --------------------------------------------------------------------------
 * HÀM NỘI BỘ: sha256_transform
 * Mục đích: Hàm nén lõi (Compression Function) của SHA-256 theo FIPS 180-4.
 *           Nhận 1 khối dữ liệu đầy đủ 64 byte (512 bit), mở rộng thành 64 từ
 *           lịch trình thông điệp w[0..63], chạy 64 vòng trộn phi tuyến và cộng
 *           dồn kết quả vào 8 thanh ghi trạng thái ctx->state[0..7].
 * Tham số:
 *   - ctx  : Con trỏ tới ngữ cảnh SHA-256 đang cập nhật.
 *   - block: Mảng đúng 64 byte đầu vào cần nén.
 * Trả về: Không có (cập nhật trực tiếp ctx->state[0..7]).
 * Lưu ý: Zero-alloc (mảng w[64] = 256 byte nằm trên stack), độc lập Endian
 *        của CPU nhờ tự ghép byte theo thứ tự Big-Endian chuẩn SHA-256.
 * -------------------------------------------------------------------------- */
static void sha256_transform(sha256_ctx_t *ctx, const uint8_t block[64])
{
    uint32_t w[64]; /* Mảng lịch trình thông điệp (Message Schedule) gồm 64 từ 32-bit */
    uint32_t a, b, c, d, e, f, g, h; /* 8 biến làm việc tạm đại diện cho trạng thái trong 64 vòng */
    uint32_t i;

    /*
     * Giai đoạn 1: Đóng gói 64 byte đầu vào thành 16 từ 32-bit đầu tiên w[0..15]
     * theo thứ tự Big-Endian (byte đầu là byte cao nhất 24..31), đảm bảo kết
     * quả giống hệt nhau trên cả CPU Little-Endian (ARM64/x86) lẫn Big-Endian.
     */
    for (i = 0U; i < 16U; i++) {
        size_t j = (size_t)i * 4U;
        w[i] = ((uint32_t)block[j] << 24U) |
               ((uint32_t)block[j + 1U] << 16U) |
               ((uint32_t)block[j + 2U] << 8U) |
               ((uint32_t)block[j + 3U]);
    }

    /*
     * Giai đoạn 2: Mở rộng lịch trình thông điệp từ 16 từ lên 64 từ (w[16..63])
     * bằng 2 hàm khuếch tán bit sigma0 (s0) và sigma1 (s1) chuẩn FIPS 180-4:
     *   s0(x) = ROTR7(x) ^ ROTR18(x) ^ SHR3(x)
     *   s1(x) = ROTR17(x) ^ ROTR19(x) ^ SHR10(x)
     *   w[i]  = (w[i-16] + s0(w[i-15]) + w[i-7] + s1(w[i-2])) mod 2^32
     */
    for (i = 16U; i < 64U; i++) {
        uint32_t s0 = rotr32(w[i - 15U], 7U) ^ rotr32(w[i - 15U], 18U) ^ (w[i - 15U] >> 3U);
        uint32_t s1 = rotr32(w[i - 2U], 17U) ^ rotr32(w[i - 2U], 19U) ^ (w[i - 2U] >> 10U);
        w[i] = w[i - 16U] + s0 + w[i - 7U] + s1;
    }

    /* Giai đoạn 3: Nạp 8 thanh ghi trạng thái hiện tại vào 8 biến làm việc a..h */
    a = ctx->state[0];
    b = ctx->state[1];
    c = ctx->state[2];
    d = ctx->state[3];
    e = ctx->state[4];
    f = ctx->state[5];
    g = ctx->state[6];
    h = ctx->state[7];

    /*
     * Giai đoạn 4: Vòng lặp nén chính gồm đúng 64 vòng lặp (i = 0..63).
     * Mỗi vòng trộn mạnh các bit bằng 4 hàm chuẩn FIPS 180-4:
     *   - s1 (Sigma1): Xoay & XOR biến e ở các bước 6, 11, 25 bit.
     *   - ch (Choose): Bộ chọn theo từng bit — nếu bit e = 1 chọn bit f, ngược lại chọn bit g.
     *   - s0 (Sigma0): Xoay & XOR biến a ở các bước 2, 13, 22 bit.
     *   - maj (Majority): Bỏ phiếu đa số theo từng bit — trả về 1 nếu >= 2 trong 3 bit (a,b,c) bằng 1.
     */
    for (i = 0U; i < 64U; i++) {
        uint32_t s1    = rotr32(e, 6U) ^ rotr32(e, 11U) ^ rotr32(e, 25U);
        uint32_t ch    = (e & f) ^ ((~e) & g);
        /* temp1 kết hợp thanh ghi cuối h, nhiễu phi tuyến từ e/f/g, hằng g_k256[i] và từ w[i] */
        uint32_t temp1 = h + s1 + ch + g_k256[i] + w[i];
        uint32_t s0    = rotr32(a, 2U) ^ rotr32(a, 13U) ^ rotr32(a, 22U);
        uint32_t maj   = (a & b) ^ (a & c) ^ (b & c);
        /* temp2 kết hợp nhiễu phi tuyến từ 3 biến đầu a, b, c */
        uint32_t temp2 = s0 + maj;

        /* Dịch chuyển 8 thanh ghi giống thanh ghi dịch (shift register) và bơm temp1, temp2 vào e, a */
        h = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
    }

    /*
     * Giai đoạn 5 (Davies-Meyer feed-forward): Cộng dồn (modulo 2^32) các biến
     * làm việc sau 64 vòng ngược trở lại trạng thái ban đầu của khối này.
     * Nhờ bước cộng ngược này, hàm nén trở thành hàm một chiều không thể đảo ngược.
     */
    ctx->state[0] += a;
    ctx->state[1] += b;
    ctx->state[2] += c;
    ctx->state[3] += d;
    ctx->state[4] += e;
    ctx->state[5] += f;
    ctx->state[6] += g;
    ctx->state[7] += h;
}

/* --------------------------------------------------------------------------
 * HÀM NỘI BỘ: sha256_init
 * Mục đích: Khởi tạo ngữ cảnh SHA-256 về trạng thái ban đầu (IV — Initial
 *           Vector) quy định trong chuẩn FIPS 180-4 Mục 5.3.3.
 * Nguồn gốc toán học: 8 hằng số là 32 bit đầu phần thập phân của căn bậc hai
 *                     8 số nguyên tố đầu tiên (2, 3, 5, 7, 11, 13, 17, 19).
 * Tham số:
 *   - ctx: Con trỏ tới struct ngữ cảnh SHA-256 cần đặt lại.
 * Trả về: Không có.
 * -------------------------------------------------------------------------- */
static void sha256_init(sha256_ctx_t *ctx)
{
    ctx->datalen  = 0U;          /* Bộ đệm 64 byte đang trống */
    ctx->bitlen   = 0ULL;        /* Tổng số bit đã nén = 0 */
    ctx->state[0] = 0x6a09e667U; /* H0 = frac(sqrt(2))  */
    ctx->state[1] = 0xbb67ae85U; /* H1 = frac(sqrt(3))  */
    ctx->state[2] = 0x3c6ef372U; /* H2 = frac(sqrt(5))  */
    ctx->state[3] = 0xa54ff53aU; /* H3 = frac(sqrt(7))  */
    ctx->state[4] = 0x510e527fU; /* H4 = frac(sqrt(11)) */
    ctx->state[5] = 0x9b05688cU; /* H5 = frac(sqrt(13)) */
    ctx->state[6] = 0x1f83d9abU; /* H6 = frac(sqrt(17)) */
    ctx->state[7] = 0x5be0cd19U; /* H7 = frac(sqrt(19)) */
}

/* --------------------------------------------------------------------------
 * HÀM NỘI BỘ: sha256_update
 * Mục đích: Nạp thêm một đoạn dữ liệu đầu vào bất kỳ vào ngữ cảnh SHA-256.
 *           Có thể gọi nhiều lần liên tiếp (VD: nạp ipad trước rồi nạp msg).
 *           Mỗi khi gom đủ 64 byte (512 bit), tự động gọi sha256_transform().
 * Tham số:
 *   - ctx : Con trỏ tới ngữ cảnh SHA-256.
 *   - data: Mảng byte dữ liệu cần nạp thêm.
 *   - len : Số byte dữ liệu.
 * Trả về: Không có.
 * -------------------------------------------------------------------------- */
static void sha256_update(sha256_ctx_t *ctx, const uint8_t *data, size_t len)
{
    size_t i;
    /* Đưa từng byte vào bộ đệm tích lũy 64 byte */
    for (i = 0U; i < len; i++) {
        ctx->data[ctx->datalen] = data[i];
        ctx->datalen++;
        /* Khi bộ đệm chạm đúng 64 byte (512 bit): nén ngay khối này và đặt lại chỉ số */
        if (ctx->datalen == 64U) {
            sha256_transform(ctx, ctx->data);
            ctx->bitlen += 512ULL; /* Cộng dồn 512 bit vào tổng độ dài thông điệp */
            ctx->datalen = 0U;     /* Sẵn sàng tích lũy khối 64 byte tiếp theo */
        }
    }
}

/* --------------------------------------------------------------------------
 * HÀM NỘI BỘ: sha256_final
 * Mục đích: Kết thúc quá trình băm SHA-256 theo quy tắc đệm Merkle-Damgård
 *           của FIPS 180-4 và xuất kết quả 32 byte Big-Endian ra mảng hash[].
 * Quy tắc đệm (Padding):
 *   1. Gắn thêm đúng 1 bit '1' (byte 0x80) ngay sau byte dữ liệu cuối.
 *   2. Điền các byte 0x00 cho đến vị trí byte thứ 56 (còn lại 8 byte cuối).
 *      - Nếu khối hiện tại đã có >= 56 byte (không đủ chỗ cho 0x80 + 8 B độ dài),
 *        đệm 0x00 hết 64 byte, nén khối này, rồi tạo khối mới với 56 byte 0x00.
 *   3. Ghi tổng độ dài toàn thông điệp (tính bằng bit, 64-bit Big-Endian) vào
 *      8 byte cuối cùng (data[56..63]) rồi nén khối cuối.
 * Tham số:
 *   - ctx : Con trỏ ngữ cảnh SHA-256 (bị thay đổi trong quá trình đệm).
 *   - hash: Mảng đầu ra 32 byte nhận mã băm SHA-256 hoàn chỉnh.
 * Trả về: Không có.
 * -------------------------------------------------------------------------- */
static void sha256_final(sha256_ctx_t *ctx, uint8_t hash[CE224_SHA256_DIGEST_LEN])
{
    size_t   i = ctx->datalen;
    uint32_t w;

    /* Trường hợp 1: Còn ít nhất 9 byte trống (< 56) -> đủ chỗ cho 0x80 + 8 byte bitlen trong cùng 1 khối */
    if (ctx->datalen < 56U) {
        ctx->data[i++] = 0x80U; /* Byte đánh dấu kết thúc thông điệp (nhị phân 1000_0000) */
        while (i < 56U) {
            ctx->data[i++] = 0x00U; /* Đệm 0x00 cho tới đúng vị trí 56 */
        }
    } else {
        /* Trường hợp 2: Đã dùng >= 56 byte -> không đủ chỗ cho 8 byte bitlen, phải tách thành 2 khối */
        ctx->data[i++] = 0x80U;
        while (i < 64U) {
            ctx->data[i++] = 0x00U; /* Đệm đầy nốt khối hiện tại */
        }
        sha256_transform(ctx, ctx->data); /* Nén khối áp chót */
        memset(ctx->data, 0, 56U);        /* Xóa 56 byte đầu của khối cuối về 0x00 */
    }

    /* Cộng nốt số bit còn dư trong khối cuối vào tổng độ dài bitlen (nhân 8 bit/byte) */
    ctx->bitlen += (uint64_t)ctx->datalen * 8ULL;
    /* Ghi tổng độ dài 64-bit theo thứ tự Big-Endian vào 8 byte cuối cùng data[56..63] */
    ctx->data[63] = (uint8_t)(ctx->bitlen);         /* Byte thấp nhất (bit 0..7)   */
    ctx->data[62] = (uint8_t)(ctx->bitlen >> 8U);   /* Bit 8..15                   */
    ctx->data[61] = (uint8_t)(ctx->bitlen >> 16U);  /* Bit 16..23                  */
    ctx->data[60] = (uint8_t)(ctx->bitlen >> 24U);  /* Bit 24..31                  */
    ctx->data[59] = (uint8_t)(ctx->bitlen >> 32U);  /* Bit 32..39                  */
    ctx->data[58] = (uint8_t)(ctx->bitlen >> 40U);  /* Bit 40..47                  */
    ctx->data[57] = (uint8_t)(ctx->bitlen >> 48U);  /* Bit 48..55                  */
    ctx->data[56] = (uint8_t)(ctx->bitlen >> 56U);  /* Byte cao nhất (bit 56..63)  */
    /* Nén khối cuối cùng chứa phần đệm và độ dài bit */
    sha256_transform(ctx, ctx->data);

    /* Tuần tự hóa 8 thanh ghi trạng thái 32-bit ra 32 byte Big-Endian chuẩn SHA-256 */
    for (w = 0U; w < 8U; w++) {
        hash[(w * 4U) + 0U] = (uint8_t)((ctx->state[w] >> 24U) & 0xFFU);
        hash[(w * 4U) + 1U] = (uint8_t)((ctx->state[w] >> 16U) & 0xFFU);
        hash[(w * 4U) + 2U] = (uint8_t)((ctx->state[w] >> 8U) & 0xFFU);
        hash[(w * 4U) + 3U] = (uint8_t)(ctx->state[w] & 0xFFU);
    }
}

/* --------------------------------------------------------------------------
 * HÀM CÔNG KHAI: ce224_sha256
 * Mục đích: Tính mã băm SHA-256 một lượt (one-shot) cho bộ đệm bất kỳ.
 * Tham số:
 *   - data: Con trỏ dữ liệu nguồn (an toàn nếu NULL khi len == 0).
 *   - len : Độ dài dữ liệu (byte).
 *   - out : Mảng đầu ra 32 byte nhận mã băm.
 * Trả về: Không có.
 * Lưu ý: Cấp phát ctx hoàn toàn trên stack (zero-alloc).
 * -------------------------------------------------------------------------- */
void ce224_sha256(const uint8_t *data, size_t len, uint8_t out[CE224_SHA256_DIGEST_LEN])
{
    sha256_ctx_t ctx;
    sha256_init(&ctx);
    /* Chỉ gọi update nếu có dữ liệu thực sự; trường hợp rỗng vẫn ra đúng SHA256("") */
    if (data && len > 0U) {
        sha256_update(&ctx, data, len);
    }
    sha256_final(&ctx, out);
}

/* --------------------------------------------------------------------------
 * HÀM CÔNG KHAI: ce224_hmac_sha256
 * Mục đích: Tính mã xác thực thông điệp HMAC-SHA256 theo đúng chuẩn FIPS 198-1
 *           và RFC 4231 (đã kiểm chứng Test Case 2 trong test_tcp_unit.c).
 * Công thức:
 *   HMAC(K, msg) = SHA256( (K' XOR 0x5C..5C) || SHA256( (K' XOR 0x36..36) || msg ) )
 *   trong đó K' là khóa K được chuẩn hóa đúng bằng kích thước khối B = 64 byte.
 * Tham số:
 *   - key, key_len: Khóa bí mật PSK và độ dài byte.
 *   - msg, msg_len: Thông điệp cần tạo chữ ký và độ dài byte.
 *   - out         : Mảng 32 byte nhận kết quả chữ ký HMAC-SHA256.
 * Trả về: Không có.
 * Lưu ý bảo mật: Zero-alloc; tự động xóa sạch các bộ đệm tạm chứa khóa bí mật
 *                (k_block, ipad, opad, inner_hash) trên stack trước khi return.
 * -------------------------------------------------------------------------- */
void ce224_hmac_sha256(const uint8_t *key, size_t key_len,
                       const uint8_t *msg, size_t msg_len,
                       uint8_t out[CE224_SHA256_DIGEST_LEN])
{
    uint8_t      k_block[64]; /* Khóa K' đã chuẩn hóa về đúng kích thước khối 64 byte của SHA-256 */
    uint8_t      ipad[64];    /* Khối đệm trong (Inner Pad): k_block XOR với hằng 0x36 */
    uint8_t      opad[64];    /* Khối đệm ngoài (Outer Pad): k_block XOR với hằng 0x5C */
    uint8_t      inner_hash[CE224_SHA256_DIGEST_LEN]; /* Kết quả băm vòng trong 32 byte */
    sha256_ctx_t ctx;
    size_t       i;

    /* Bước 1: Chuẩn hóa khóa về đúng 64 byte (điền 0x00 phần thừa ở phía sau) */
    memset(k_block, 0, sizeof(k_block));
    if (key && key_len > 0U) {
        if (key_len > 64U) {
            /* Theo FIPS 198-1: nếu khóa dài hơn kích thước khối (64 B), băm rút gọn về 32 B đầu */
            ce224_sha256(key, key_len, k_block);
        } else {
            /* Nếu khóa <= 64 B: sao chép trực tiếp, các byte còn lại tự giữ giá trị 0x00 */
            memcpy(k_block, key, key_len);
        }
    }

    /* Bước 2: Sinh hai khối khóa dẫn xuất ipad và opad bằng phép XOR hằng số chuẩn RFC 2104 */
    for (i = 0U; i < 64U; i++) {
        ipad[i] = (uint8_t)(k_block[i] ^ 0x36U);
        opad[i] = (uint8_t)(k_block[i] ^ 0x5CU);
    }

    /* Bước 3 (Vòng trong — Inner Hash): tính inner_hash = SHA256(ipad || msg) */
    sha256_init(&ctx);
    sha256_update(&ctx, ipad, sizeof(ipad));
    if (msg && msg_len > 0U) {
        sha256_update(&ctx, msg, msg_len);
    }
    sha256_final(&ctx, inner_hash);

    /* Bước 4 (Vòng ngoài — Outer Hash): tính out = SHA256(opad || inner_hash) */
    sha256_init(&ctx);
    sha256_update(&ctx, opad, sizeof(opad));
    sha256_update(&ctx, inner_hash, sizeof(inner_hash));
    sha256_final(&ctx, out);

    /* Bước 5: Xóa vùng nhớ khóa và bản băm trung gian trên stack trước khi thoát hàm */
    memset(k_block, 0, sizeof(k_block));
    memset(ipad, 0, sizeof(ipad));
    memset(opad, 0, sizeof(opad));
    memset(inner_hash, 0, sizeof(inner_hash));
}

/* --------------------------------------------------------------------------
 * HÀM CÔNG KHAI: ce224_bytes_to_hex
 * Mục đích: Đổi mảng byte nhị phân sang chuỗi hex chữ thường có kết thúc '\0'.
 *           Mỗi byte (8 bit) được tách thành 2 nửa (nibble 4 bit):
 *             - 4 bit cao: (in[i] >> 4) & 0x0F -> ký tự đầu tiên
 *             - 4 bit thấp: in[i] & 0x0F       -> ký tự thứ hai
 * Tham số:
 *   - in     : Mảng byte nguồn.
 *   - len    : Số byte cần chuyển.
 *   - out_hex: Bộ đệm chuỗi đích.
 *   - out_cap: Sức chứa bộ đệm đích (bắt buộc >= len * 2 + 1).
 * Trả về: Không có.
 * Lưu ý an toàn: Kiểm tra tràn bộ đệm chặt chẽ trước khi ghi; không dùng sprintf
 *                trong vòng lặp nên tốc độ nhanh gấp nhiều lần và zero-alloc.
 * -------------------------------------------------------------------------- */
void ce224_bytes_to_hex(const uint8_t *in, size_t len, char *out_hex, size_t out_cap)
{
    /* Bảng tra 16 ký tự thập lục phân chữ thường đặt trong bộ nhớ chỉ đọc .rodata */
    static const char hex_tbl[] = "0123456789abcdef";
    size_t            i;

    /* Nếu bộ đệm đích không hợp lệ thì thoát ngay tránh ghi ra địa chỉ NULL */
    if (!out_hex || out_cap == 0U) {
        return;
    }
    /* Bảo vệ chống tràn mảng: cần đúng (2 * len) ký tự hex + 1 byte cho ký tự kết thúc '\0' */
    if (!in || out_cap < ((len * 2U) + 1U)) {
        out_hex[0] = '\0';
        return;
    }
    /* Tách từng byte thành 2 nibble 4-bit và tra bảng chuyển thành ký tự ASCII */
    for (i = 0U; i < len; i++) {
        out_hex[i * 2U]        = hex_tbl[(in[i] >> 4U) & 0x0FU]; /* Nibble cao (bit 7..4) */
        out_hex[(i * 2U) + 1U] = hex_tbl[in[i] & 0x0FU];         /* Nibble thấp (bit 3..0) */
    }
    /* Đặt ký tự kết thúc chuỗi C ở đúng cuối chuỗi hex */
    out_hex[len * 2U] = '\0';
}

/* --------------------------------------------------------------------------
 * HÀM NỘI BỘ: ascii_tolower
 * Mục đích: Đưa ký tự ASCII in hoa ('A'..'Z') về chữ thường ('a'..'z') mà
 *           KHÔNG phụ thuộc thiết lập locale của thư viện chuẩn <ctype.h> và
 *           tránh UB khi truyền char có dấu âm vào tolower().
 * Tham số:
 *   - c: Mã byte ASCII không dấu (0..255).
 * Trả về: Mã ASCII tương ứng ở dạng chữ thường (khoảng cách 'a' - 'A' = 32).
 * -------------------------------------------------------------------------- */
static inline uint8_t ascii_tolower(uint8_t c)
{
    return (c >= (uint8_t)'A' && c <= (uint8_t)'Z') ? (uint8_t)(c + 32U) : c;
}

/* --------------------------------------------------------------------------
 * HÀM CÔNG KHAI: ce224_ct_hex_equal
 * Mục đích: So sánh hai chuỗi hex (không phân biệt hoa/thường) với THỜI GIAN
 *           THỰC THI HẰNG ĐỊNH (Constant-Time Comparison) để ngăn chặn tấn
 *           công kênh kề thời gian (Timing Side-Channel Attack).
 *
 * GIẢI THÍCH CHO NGƯỜI MỚI HỌC C:
 *   - Nếu dùng strcmp()/memcmp(), vòng lặp sẽ thoát ngay tại byte đầu tiên khác
 *     nhau -> kẻ tấn công có thể đo chênh lệch nano-giây để dò từng ký tự HMAC.
 *   - Ở đây ta khởi tạo diff = 0, luôn chạy HẾT đủ len vòng lặp:
 *       + Nếu ca == cb -> (ca ^ cb) == 0.
 *       + Nếu ca != cb -> (ca ^ cb) != 0 -> phép OR tích lũy (diff |= ...) làm
 *         diff khác 0 vĩnh viễn mà KHÔNG hề nhảy ra khỏi vòng lặp sớm!
 * Tham số:
 *   - a, b: Hai chuỗi hex cần đối chiếu (bên gọi phải đảm bảo đủ độ dài >= len).
 *   - len : Số ký tự so sánh.
 * Trả về: true nếu mọi ký tự đều khớp (diff == 0U), ngược lại false.
 * -------------------------------------------------------------------------- */
bool ce224_ct_hex_equal(const char *a, const char *b, size_t len)
{
    uint8_t diff = 0U; /* Biến tích lũy sai khác theo từng bit: chỉ bằng 0 khi TẤT CẢ byte khớp */
    size_t  i;

    /* Chặn con trỏ NULL */
    if (!a || !b) {
        return false;
    }
    /* Duyệt trọn vẹn len ký tự — TUYỆT ĐỐI không break/return sớm bên trong vòng lặp */
    for (i = 0U; i < len; i++) {
        uint8_t ca = ascii_tolower((uint8_t)a[i]);
        uint8_t cb = ascii_tolower((uint8_t)b[i]);
        /* Phép XOR cho ra 0 nếu 2 ký tự giống nhau, khác 0 nếu khác; OR dồn vào diff */
        diff |= (uint8_t)(ca ^ cb);
    }
    /* Kết quả cuối cùng chỉ true khi không có bất kỳ bit sai lệch nào ở cả len vị trí */
    return (diff == 0U);
}

/* --------------------------------------------------------------------------
 * HÀM CÔNG KHAI: ce224_verify_sensor_hmac
 * Mục đích: Xác thực chữ ký HMAC-SHA256 của một gói telemetry cảm biến gửi từ
 *           ESP32 lên Orange Pi.
 * Quy trình 4 bước:
 *   1. Kiểm tra đầu vào hợp lệ và độ dài chữ ký cung cấp phải ĐÚNG 64 ký tự hex
 *      (để bước so sánh constant-time bên dưới không đọc vượt biên chuỗi).
 *   2. Dựng chuỗi chuẩn hóa (canonical) theo đúng quy ước hai đầu ESP32 <-> Pi:
 *        "<device>|<temp:.2f>|<hum:.2f>|<soil:.2f>|<timestamp>"
 *   3. Tính HMAC-SHA256(psk, canonical) và đổi 32 byte kết quả ra 64 ký tự hex.
 *   4. So sánh thời gian hằng (ce224_ct_hex_equal) giữa expected_hex và provided_hex.
 * Tham số:
 *   - psk, psk_len: Khóa bí mật Pre-Shared Key và độ dài (byte).
 *   - device      : Tên thiết bị (mặc định "esp32" nếu NULL hoặc rỗng).
 *   - temp, hum, soil: 3 giá trị đo dạng float (định dạng chính xác 2 chữ số sau dấu phẩy).
 *   - ts_val      : Giá trị timestamp nguyên 64-bit đi kèm gói tin.
 *   - provided_hex: Chuỗi chữ ký hex 64 ký tự trích từ trường "hmac" của JSON.
 * Trả về: true nếu chữ ký khớp 100%, false nếu thiếu khóa/sai định dạng/sai chữ ký.
 * Lưu ý: 100% zero-alloc trên stack.
 * -------------------------------------------------------------------------- */
bool ce224_verify_sensor_hmac(const uint8_t *psk, size_t psk_len,
                              const char *device, float temp, float hum, float soil,
                              int64_t ts_val, const char *provided_hex)
{
    char    canonical[160];                     /* Bộ đệm chứa chuỗi chuẩn hóa để đem đi ký */
    uint8_t digest[CE224_SHA256_DIGEST_LEN];    /* Mã băm HMAC-SHA256 nhị phân (32 byte) */
    char    expected_hex[CE224_SHA256_HEX_LEN + 1U]; /* Chữ ký kỳ vọng dạng chuỗi hex (64 ký tự + '\0') */
    int     n;

    /* Chặn trường hợp chưa nạp khóa bí mật hoặc không có chữ ký đầu vào */
    if (!psk || psk_len == 0U || !provided_hex) {
        return false;
    }
    /* Bắt buộc độ dài chữ ký nhận vào phải đúng 64 ký tự hex (tránh đọc quá biên trong vòng lặp) */
    if (strlen(provided_hex) != CE224_SHA256_HEX_LEN) {
        return false;
    }

    /*
     * Dựng chuỗi chuẩn hóa canonical:
     *   - "%.32s" giới hạn tên thiết bị tối đa 32 ký tự chống tràn bộ đệm.
     *   - Ép (double) cho float vì hàm variadic snprintf tự nâng float lên double theo chuẩn C.
     *   - Ép (long long) khớp chính xác đặc tả "%lld" tránh sai kiểu giữa ARM64 (LP64) và Windows (LLP64).
     */
    n = snprintf(canonical, sizeof(canonical), "%.32s|%.2f|%.2f|%.2f|%lld",
                 (device && device[0] != '\0') ? device : "esp32",
                 (double)temp, (double)hum, (double)soil, (long long)ts_val);
    /* Nếu định dạng lỗi (n <= 0) hoặc chuỗi bị cắt cụt (n >= sizeof(canonical)) thì từ chối */
    if (n <= 0 || (size_t)n >= sizeof(canonical)) {
        return false;
    }

    /* Tính HMAC-SHA256 trên đúng n byte chuỗi chuẩn hóa */
    ce224_hmac_sha256(psk, psk_len, (const uint8_t *)canonical, (size_t)n, digest);
    /* Chuyển 32 byte chữ ký nhị phân thành chuỗi 64 ký tự hex chữ thường */
    ce224_bytes_to_hex(digest, sizeof(digest), expected_hex, sizeof(expected_hex));
    /* Đối chiếu thời gian hằng với chữ ký ESP32 gửi lên */
    return ce224_ct_hex_equal(expected_hex, provided_hex, CE224_SHA256_HEX_LEN);
}
