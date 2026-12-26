/*
 * ============================================================================
 * TỆP: jsmn.h
 * VAI TRÒ: Bộ tách từ vựng JSON siêu gọn nhẹ, 100% Zero-Allocation (header-only)
 *          dựa trên thư viện nguồn mở jsmn của Serge Zaitsev (giấy phép MIT),
 *          được chuẩn hóa sạch sẽ cho ISO C11 nghiêm ngặt:
 *          (-std=c11 -Wall -Wextra -Werror -Wconversion -Wshadow).
 *
 * TRIẾT LÝ HOẠT ĐỘNG CHO NGƯỜI MỚI HỌC C (TẠI SAO KHÔNG DÙNG cJSON?):
 *   - Các thư viện JSON thông thường (như cJSON) gọi malloc() hàng chục lần
 *     cho mỗi gói tin để dựng cây DOM, dễ gây phân mảnh bộ nhớ Heap và rò rỉ
 *     RAM trên hệ thống nhúng chạy liên tục 24/7.
 *   - Ngược lại, jsmn KHÔNG sao chép chuỗi và KHÔNG cấp phát bộ nhớ động!
 *     Bên gọi chỉ cần truyền vào một mảng tĩnh `jsmntok_t toks[64]` trên stack.
 *     jsmn quét chuỗi JSON đúng 1 lượt (O(n)) và ghi vào mỗi token 2 chỉ số
 *     [start, end) trỏ thẳng về vị trí lát cắt trong chuỗi JSON gốc.
 *
 * INPUT / OUTPUT:
 *   - Input : Chuỗi JSON thô (`js`, độ dài `len`) và mảng `tokens[num_tokens]`
 *             do bên gọi cấp phát tĩnh trên stack.
 *   - Output: Số lượng token đã tách (> 0) điền vào `tokens[]`, hoặc mã lỗi
 *             âm (`JSMN_ERROR_NOMEM`, `JSMN_ERROR_INVAL`, `JSMN_ERROR_PART`).
 *
 * QUAN HỆ VỚI CÁC TỆP KHÁC:
 *   - Được include trực tiếp bởi server_tcp.c (giải mã gói telemetry từ ESP32
 *     và gói lệnh điều khiển từ /run/ce224/ctrl.sock).
 *   - Được kiểm thử tự động các trường hợp JSON phẳng/lồng/hỏng ở test_tcp_unit.c.
 *
 * Tham khảo gốc: https://github.com/zserge/jsmn
 * ============================================================================
 */
#ifndef JSMN_H
#define JSMN_H

/* <stddef.h>: Cung cấp size_t và hằng con trỏ rỗng NULL */
#include <stddef.h>
/* <stdint.h>: Cung cấp kiểu cố định độ rộng int32_t, uint32_t tránh cảnh báo -Wconversion */
#include <stdint.h>

/* Tương thích khi include từ mã nguồn C++ */
#ifdef __cplusplus
extern "C" {
#endif

/* --------------------------------------------------------------------------
 * ENUM: jsmntype_t
 * Mục đích: Phân loại kiểu cú pháp của từng token trong văn bản JSON.
 *           Giá trị được mã hóa dạng bitflag (1 << n) để dễ kiểm tra tổ hợp.
 * -------------------------------------------------------------------------- */
typedef enum {
    JSMN_UNDEFINED = 0,      /* Chưa xác định / token chưa được sử dụng */
    JSMN_OBJECT    = 1 << 0, /* Đối tượng JSON bọc trong ngoặc nhọn: { "key": value, ... } */
    JSMN_ARRAY     = 1 << 1, /* Mảng JSON bọc trong ngoặc vuông: [ elem1, elem2, ... ] */
    JSMN_STRING    = 1 << 2, /* Chuỗi JSON bọc trong ngoặc kép: "text" (bao gồm cả tên khóa key) */
    JSMN_PRIMITIVE = 1 << 3  /* Giá trị nguyên thủy không có ngoặc kép: số (25.5, -1), true, false, null */
} jsmntype_t;

/* --------------------------------------------------------------------------
 * ENUM: jsmnerr
 * Mục đích: Các mã lỗi âm trả về bởi jsmn_parse() khi phân tích thất bại.
 * -------------------------------------------------------------------------- */
enum jsmnerr {
    JSMN_ERROR_NOMEM = -1, /* Không đủ phần tử trong mảng tokens[] mà bên gọi cung cấp */
    JSMN_ERROR_INVAL = -2, /* Ký tự không hợp lệ hoặc sai cú pháp JSON (lệch ngoặc, escape sai...) */
    JSMN_ERROR_PART  = -3  /* Chuỗi JSON chưa hoàn chỉnh (thiếu dấu đóng ", } hoặc ]), cần chờ thêm byte */
};

/* --------------------------------------------------------------------------
 * STRUCT: jsmntok_t
 * Mục đích: Mô tả một token JSON mà KHÔNG sao chép dữ liệu chuỗi.
 *           Nội dung thực của token nằm trong đoạn nửa mở js[start .. end - 1],
 *           độ dài = (end - start).
 * Lưu ý quan hệ cha-con trong jsmn:
 *   - Trong JSON { "temp": 25.5 }:
 *       + tokens[0]: JSMN_OBJECT, parent = -1, size = 1 (chứa 1 khóa con "temp")
 *       + tokens[1]: JSMN_STRING ("temp"), parent = 0, size = 1 (chứa 1 giá trị con 25.5)
 *       + tokens[2]: JSMN_PRIMITIVE (25.5), parent = 1, size = 0
 *   - Nhờ trường `parent`, hàm jsmn_find_in_object() trong server_tcp.c tìm
 *     được đúng khóa ở cấp mong muốn mà không nhầm với object lồng bên trong.
 * -------------------------------------------------------------------------- */
typedef struct {
    jsmntype_t type;   /* Loại token: OBJECT, ARRAY, STRING hoặc PRIMITIVE */
    int32_t    start;  /* Vị trí byte bắt đầu trong chuỗi JSON gốc (-1 nếu chưa gán) */
    int32_t    end;    /* Vị trí byte kết thúc (độc quyền) trong chuỗi JSON gốc (-1 nếu chưa đóng) */
    int32_t    size;   /* Số token con trực tiếp thuộc token này */
    int32_t    parent; /* Chỉ số của token cha trong mảng tokens[] (-1 nếu là gốc root) */
} jsmntok_t;

/* --------------------------------------------------------------------------
 * STRUCT: jsmn_parser
 * Mục đích: Lưu trạng thái con trỏ quét của bộ phân tích JSON để có thể chạy
 *           hàm jsmn_parse() một lượt (hoặc tiếp tục nếu dữ liệu về từng mảnh).
 * -------------------------------------------------------------------------- */
typedef struct {
    uint32_t pos;      /* Chỉ số byte hiện tại đang đọc trong chuỗi JSON đầu vào */
    uint32_t toknext;  /* Chỉ số ô trống tiếp theo sẽ được cấp trong mảng tokens[] */
    int32_t  toksuper; /* Chỉ số token cha hiện hành đang mở (object, array hoặc key), -1 nếu ở gốc */
} jsmn_parser;

/* --------------------------------------------------------------------------
 * HÀM: jsmn_init
 * Mục đích: Khởi tạo / đặt lại trạng thái của bộ phân tích jsmn_parser về ban
 *           đầu trước khi phân tích một chuỗi JSON mới.
 * Tham số:
 *   - parser: Con trỏ tới struct jsmn_parser cần khởi tạo.
 * Trả về: Không có.
 * -------------------------------------------------------------------------- */
static inline void jsmn_init(jsmn_parser *parser)
{
    parser->pos      = 0U; /* Bắt đầu đọc từ byte đầu tiên (chỉ số 0) */
    parser->toknext  = 0U; /* Chưa cấp phát token nào trong mảng */
    parser->toksuper = -1; /* Chưa nằm trong object/array/key cha nào */
}

/* --------------------------------------------------------------------------
 * HÀM NỘI BỘ: jsmn_alloc_token
 * Mục đích: Lấy ra 1 ô trống tiếp theo từ mảng `tokens[]` do người dùng cấp
 *           sẵn trên stack (KHÔNG gọi malloc), rồi khởi tạo các trường về mặc định.
 * Tham số:
 *   - parser    : Trạng thái parser hiện tại (sẽ tăng parser->toknext lên 1).
 *   - tokens    : Mảng token tĩnh của bên gọi.
 *   - num_tokens: Tổng sức chứa tối đa của mảng tokens[].
 * Trả về: Con trỏ tới token mới được cấp, hoặc NULL nếu mảng đã đầy.
 * -------------------------------------------------------------------------- */
static inline jsmntok_t *jsmn_alloc_token(jsmn_parser *parser, jsmntok_t *tokens,
                                          size_t num_tokens)
{
    jsmntok_t *tok;
    /* Kiểm tra biên mảng: nếu đã dùng hết số token cho phép thì báo hết chỗ */
    if ((size_t)parser->toknext >= num_tokens) {
        return NULL;
    }
    /* Lấy địa chỉ phần tử hiện tại rồi tăng chỉ số toknext sang ô kế tiếp */
    tok = &tokens[parser->toknext++];
    tok->start  = -1; /* Đánh dấu chưa xác định điểm đầu */
    tok->end    = -1; /* Đánh dấu chưa đóng token (rất quan trọng để kiểm tra thiếu ngoặc đóng) */
    tok->size   = 0;  /* Ban đầu chưa có token con nào */
    tok->parent = -1; /* Mặc định chưa gắn vào cha nào */
    return tok;
}

/* --------------------------------------------------------------------------
 * HÀM NỘI BỘ: jsmn_fill_token
 * Mục đích: Điền loại token và cặp biên vị trí [start, end) cho 1 token lá
 *           (STRING hoặc PRIMITIVE).
 * Tham số:
 *   - token: Con trỏ tới token cần điền thông tin.
 *   - type : Kiểu token (JSMN_STRING hoặc JSMN_PRIMITIVE).
 *   - start: Chỉ số byte bắt đầu nội dung token.
 *   - end  : Chỉ số byte ngay sau ký tự cuối cùng của token.
 * Trả về: Không có.
 * -------------------------------------------------------------------------- */
static inline void jsmn_fill_token(jsmntok_t *token, jsmntype_t type,
                                   int32_t start, int32_t end)
{
    token->type  = type;
    token->start = start;
    token->end   = end;
    token->size  = 0;
}

/* --------------------------------------------------------------------------
 * HÀM NỘI BỘ: jsmn_parse_primitive
 * Mục đích: Tách một giá trị nguyên thủy JSON (số nguyên/thực, true, false,
 *           null) bắt đầu từ vị trí parser->pos cho tới khi gặp ký tự phân tách
 *           (khoảng trắng, dấu phẩy, ngoặc đóng `]` hoặc `}`).
 * Tham số:
 *   - parser    : Trạng thái parser (pos đang đứng ở ký tự đầu của primitive).
 *   - js, len   : Chuỗi JSON gốc và độ dài tối đa tính bằng byte.
 *   - tokens    : Mảng đích lưu token (nếu NULL -> chế độ chỉ đếm số token).
 *   - num_tokens: Sức chứa mảng tokens[].
 * Trả về: 0 nếu tách thành công, JSMN_ERROR_INVAL nếu gặp ký tự không phải
 *         ASCII in được, hoặc JSMN_ERROR_NOMEM nếu hết ô trong mảng tokens[].
 * -------------------------------------------------------------------------- */
static inline int32_t jsmn_parse_primitive(jsmn_parser *parser, const char *js,
                                           size_t len, jsmntok_t *tokens,
                                           size_t num_tokens)
{
    jsmntok_t *token;
    /* Lưu lại vị trí mở đầu để ghi token->start và khôi phục nếu gặp lỗi */
    int32_t    start = (int32_t)parser->pos;

    /* Quét tiến từng ký tự cho đến hết chuỗi hoặc gặp ký tự phân cách JSON */
    for (; (size_t)parser->pos < len && js[parser->pos] != '\0'; parser->pos++) {
        switch (js[parser->pos]) {
        /* Gặp khoảng trắng hoặc ký tự kết thúc phần tử/container -> kết thúc primitive */
        case '\t':
        case '\r':
        case '\n':
        case ' ':
        case ',':
        case ']':
        case '}':
            goto found;
        default:
            break;
        }
        /* Giá trị nguyên thủy JSON chỉ được chứa ký tự ASCII in được (mã 32..126) */
        if ((unsigned char)js[parser->pos] < 32U || (unsigned char)js[parser->pos] >= 127U) {
            parser->pos = (uint32_t)start; /* Phục hồi con trỏ về vị trí ban đầu trước khi báo lỗi */
            return JSMN_ERROR_INVAL;
        }
    }

found:
    /* Nếu bên gọi truyền tokens == NULL (chế độ dry-run đếm token), không cần ghi struct */
    if (tokens == NULL) {
        /* Lùi lại 1 vị trí để vòng for ngoài cùng (parser->pos++) xử lý đúng dấu phân cách (vd ',' hay '}') */
        parser->pos--;
        return 0;
    }
    /* Cấp phát 1 ô token tĩnh cho giá trị nguyên thủy vừa quét */
    token = jsmn_alloc_token(parser, tokens, num_tokens);
    if (token == NULL) {
        parser->pos = (uint32_t)start;
        return JSMN_ERROR_NOMEM;
    }
    /* Ghi [start, pos) và liên kết token này với cha hiện tại (key hoặc array) */
    jsmn_fill_token(token, JSMN_PRIMITIVE, start, (int32_t)parser->pos);
    token->parent = parser->toksuper;
    /* Lùi lại 1 byte vì vòng lặp for trong jsmn_parse() sẽ tự cộng parser->pos++ ngay sau đó */
    parser->pos--;
    return 0;
}

/* --------------------------------------------------------------------------
 * HÀM NỘI BỘ: jsmn_parse_string
 * Mục đích: Tách một chuỗi JSON nằm giữa hai dấu ngoặc kép `"..."`, đồng thời
 *           kiểm tra tính hợp lệ của mọi chuỗi thoát escape chuẩn RFC 8259
 *           (bao gồm \", \\, \/, \b, \f, \r, \n, \t và chuỗi Unicode \uXXXX).
 * Tham số:
 *   - parser    : Trạng thái parser (pos đang đứng ngay tại dấu `"` mở chuỗi).
 *   - js, len   : Chuỗi JSON gốc và độ dài tối đa.
 *   - tokens    : Mảng lưu token (hoặc NULL để chỉ đếm).
 *   - num_tokens: Sức chứa mảng tokens[].
 * Trả về: 0 nếu tìm thấy dấu `"` đóng hợp lệ; JSMN_ERROR_NOMEM nếu đầy mảng;
 *         JSMN_ERROR_INVAL nếu gặp ký tự escape sai; JSMN_ERROR_PART nếu chuỗi
 *         bị cụt (hết buffer mà chưa thấy dấu `"` đóng).
 * Lưu ý: token->start được ghi là (start + 1) và token->end là vị trí dấu `"`
 *        đóng, tức là nội dung lát cắt KHÔNG bao gồm hai dấu ngoặc kép!
 * -------------------------------------------------------------------------- */
static inline int32_t jsmn_parse_string(jsmn_parser *parser, const char *js,
                                        size_t len, jsmntok_t *tokens,
                                        size_t num_tokens)
{
    jsmntok_t *token;
    /* Ghi nhớ vị trí dấu ngoặc kép mở đầu */
    int32_t    start = (int32_t)parser->pos;

    /* Bỏ qua ký tự dấu ngoặc kép mở `"` để bắt đầu quét nội dung bên trong */
    parser->pos++;
    for (; (size_t)parser->pos < len && js[parser->pos] != '\0'; parser->pos++) {
        char c = js[parser->pos];

        /* Gặp dấu ngoặc kép đóng `"` (không bị escape): kết thúc chuỗi thành công */
        if (c == '\"') {
            if (tokens == NULL) {
                return 0;
            }
            token = jsmn_alloc_token(parser, tokens, num_tokens);
            if (token == NULL) {
                parser->pos = (uint32_t)start;
                return JSMN_ERROR_NOMEM;
            }
            /* Lưu lát cắt [start + 1, pos) — bỏ hai dấu `"` ở hai đầu để tiện so sánh chuỗi */
            jsmn_fill_token(token, JSMN_STRING, start + 1, (int32_t)parser->pos);
            token->parent = parser->toksuper;
            return 0;
        }

        /* Gặp dấu gạch chéo ngược `\`: kiểm tra ký tự escape theo chuẩn JSON RFC 8259 */
        if (c == '\\' && ((size_t)parser->pos + 1U) < len) {
            parser->pos++; /* Nhảy sang ký tự ngay sau dấu `\` */
            switch (js[parser->pos]) {
            /* 8 ký tự escape đơn hợp lệ theo chuẩn JSON */
            case '\"':
            case '/':
            case '\\':
            case 'b':
            case 'f':
            case 'r':
            case 'n':
            case 't':
                break;
            /* Escape Unicode dạng \uXXXX: bắt buộc 4 ký tự tiếp theo đều là chữ số hex */
            case 'u': {
                uint32_t k;
                parser->pos++;
                for (k = 0U; k < 4U && (size_t)parser->pos < len && js[parser->pos] != '\0'; k++) {
                    char hc = js[parser->pos];
                    if (!((hc >= '0' && hc <= '9') ||
                          (hc >= 'A' && hc <= 'F') ||
                          (hc >= 'a' && hc <= 'f'))) {
                        parser->pos = (uint32_t)start;
                        return JSMN_ERROR_INVAL; /* Ký tự không phải hex 0-9 / A-F / a-f */
                    }
                    parser->pos++;
                }
                /* Lùi lại 1 bước để vòng lặp for bên ngoài tiến đúng vào ký tự sau \uXXXX */
                parser->pos--;
                break;
            }
            /* Bất kỳ ký tự escape nào khác đều vi phạm cú pháp JSON */
            default:
                parser->pos = (uint32_t)start;
                return JSMN_ERROR_INVAL;
            }
        }
    }
    /* Hết chuỗi đầu vào mà vẫn chưa gặp dấu ngoặc kép đóng -> gói JSON bị cắt dở */
    parser->pos = (uint32_t)start;
    return JSMN_ERROR_PART;
}

/* --------------------------------------------------------------------------
 * HÀM CÔNG KHAI: jsmn_parse
 * Mục đích: Quét toàn bộ văn bản JSON một lượt (single-pass FSM) để tách thành
 *           danh sách phẳng các token `tokens[]` có liên kết cây qua `parent`.
 * Tham số:
 *   - parser    : Con trỏ tới jsmn_parser (đã gọi jsmn_init() trước đó).
 *   - js        : Chuỗi văn bản JSON cần phân tích (chỉ đọc).
 *   - len       : Độ dài chuỗi `js` tính bằng byte.
 *   - tokens    : Mảng đích lưu kết quả token (truyền NULL nếu chỉ muốn đếm số token).
 *   - num_tokens: Số lượng phần tử tối đa của mảng `tokens`.
 * Trả về:
 *   - >= 0            : Tổng số token đã tách thành công.
 *   - JSMN_ERROR_NOMEM: Mảng tokens[] không đủ chỗ.
 *   - JSMN_ERROR_INVAL: Sai cú pháp JSON.
 *   - JSMN_ERROR_PART : Chuỗi JSON chưa hoàn chỉnh (còn ngoặc `{`, `[` hoặc `"` chưa đóng).
 * Lưu ý nhúng / An toàn:
 *   - Không đệ quy (non-recursive -> không bao giờ bị tràn stack do JSON lồng sâu).
 *   - Không cấp phát bộ nhớ động (zero-alloc), độ phức tạp thời gian O(len).
 * -------------------------------------------------------------------------- */
static inline int32_t jsmn_parse(jsmn_parser *parser, const char *js, size_t len,
                                 jsmntok_t *tokens, size_t num_tokens)
{
    int32_t    r;
    int32_t    i;
    jsmntok_t *token;
    /* Số lượng token đã tách được (bắt đầu từ toknext phòng trường hợp gọi nối tiếp) */
    int32_t    count = (int32_t)parser->toknext;

    /* Vòng lặp chính: duyệt tuần tự từng byte trong văn bản JSON */
    for (; (size_t)parser->pos < len && js[parser->pos] != '\0'; parser->pos++) {
        char       c = js[parser->pos];
        jsmntype_t type;

        switch (c) {
        /* ---- Mở một Object `{` hoặc Array `[` mới ---- */
        case '{':
        case '[':
            count++;
            if (tokens == NULL) {
                break;
            }
            token = jsmn_alloc_token(parser, tokens, num_tokens);
            if (token == NULL) {
                return JSMN_ERROR_NOMEM;
            }
            /* Nếu đang nằm bên trong một token cha hợp lệ */
            if (parser->toksuper != -1) {
                jsmntok_t *t = &tokens[parser->toksuper];
                /* Trong JSON, con trực tiếp của Object bắt buộc là khóa STRING, không thể là { hoặc [ trần */
                if (t->type == JSMN_OBJECT) {
                    return JSMN_ERROR_INVAL;
                }
                t->size++; /* Tăng bộ đếm con của cha (Array hoặc khóa STRING đứng trước dấu ':') */
                token->parent = parser->toksuper;
            }
            token->type  = (c == '{') ? JSMN_OBJECT : JSMN_ARRAY;
            token->start = (int32_t)parser->pos;
            /* Đưa container vừa mở trở thành cha hiện hành (toksuper) cho các phần tử bên trong */
            parser->toksuper = (int32_t)(parser->toknext - 1U);
            break;

        /* ---- Đóng một Object `}` hoặc Array `]` ---- */
        case '}':
        case ']':
            if (tokens == NULL) {
                break;
            }
            type = (c == '}') ? JSMN_OBJECT : JSMN_ARRAY;
            /* Gặp dấu đóng khi chưa hề mở token nào -> sai cú pháp */
            if (parser->toknext < 1U) {
                return JSMN_ERROR_INVAL;
            }
            /*
             * Leo ngược lên theo chuỗi liên kết `parent` bắt đầu từ token mới nhất
             * để tìm đúng container đang mở (có start != -1 nhưng end == -1).
             */
            token = &tokens[parser->toknext - 1U];
            for (;;) {
                if (token->start != -1 && token->end == -1) {
                    /* Kiểm tra khớp cặp ngoặc: `{` phải đóng bằng `}`, `[` phải đóng bằng `]` */
                    if (token->type != type) {
                        return JSMN_ERROR_INVAL;
                    }
                    /* Ghi vị trí kết thúc (bao gồm cả dấu đóng) và trả toksuper về cha cấp ngoài */
                    token->end = (int32_t)parser->pos + 1;
                    parser->toksuper = token->parent;
                    break;
                }
                /* Đã leo tới tận gốc root (parent == -1) */
                if (token->parent == -1) {
                    if (token->type != type || parser->toksuper == -1) {
                        return JSMN_ERROR_INVAL; /* Dư dấu đóng ngoặc không có cặp mở tương ứng */
                    }
                    break;
                }
                /* Tiếp tục nhảy lên token cha cấp trên */
                token = &tokens[token->parent];
            }
            break;

        /* ---- Bắt đầu một chuỗi JSON `"..."` (có thể là key hoặc string value) ---- */
        case '\"':
            r = jsmn_parse_string(parser, js, len, tokens, num_tokens);
            if (r < 0) {
                return r;
            }
            count++;
            /* Nếu chuỗi này nằm trong Object/Array/Key cha -> tăng số lượng con của cha */
            if (parser->toksuper != -1 && tokens != NULL) {
                tokens[parser->toksuper].size++;
            }
            break;

        /* ---- Các ký tự khoảng trắng JSON hợp lệ: bỏ qua ---- */
        case '\t':
        case '\r':
        case '\n':
        case ' ':
            break;

        /* ---- Dấu hai chấm `:` phân tách cặp "key": value trong Object ---- */
        case ':':
            /* Biến chính token khóa vừa đọc ngay trước đó (toknext - 1) thành cha tạm thời của value sắp tới */
            parser->toksuper = (int32_t)(parser->toknext - 1U);
            break;

        /* ---- Dấu phẩy `,` ngăn cách giữa các phần tử ---- */
        case ',':
            /*
             * Nếu toksuper đang trỏ vào 1 token khóa STRING (tức là vừa kết thúc phần value
             * của cặp "key": value), ta bật toksuper lùi ra 1 cấp để quay về Object cha
             * chứa cặp khóa-giá trị tiếp theo.
             */
            if (tokens != NULL && parser->toksuper != -1 &&
                tokens[parser->toksuper].type != JSMN_ARRAY &&
                tokens[parser->toksuper].type != JSMN_OBJECT) {
                parser->toksuper = tokens[parser->toksuper].parent;
            }
            break;

        /* ---- Bắt đầu một giá trị nguyên thủy: số (-, 0..9), true ('t'), false ('f'), null ('n') ---- */
        case '-':
        case '0':
        case '1':
        case '2':
        case '3':
        case '4':
        case '5':
        case '6':
        case '7':
        case '8':
        case '9':
        case 't':
        case 'f':
        case 'n':
            if (tokens != NULL && parser->toksuper != -1) {
                const jsmntok_t *t = &tokens[parser->toksuper];
                /*
                 * Chặn 2 lỗi cú pháp phổ biến:
                 *   1. Primitive không được đứng trực tiếp làm khóa của Object (VD: {123: 4}).
                 *   2. Một khóa STRING đã có 1 giá trị (size != 0) không được nhận thêm primitive thứ hai.
                 */
                if (t->type == JSMN_OBJECT ||
                    (t->type == JSMN_STRING && t->size != 0)) {
                    return JSMN_ERROR_INVAL;
                }
            }
            r = jsmn_parse_primitive(parser, js, len, tokens, num_tokens);
            if (r < 0) {
                return r;
            }
            count++;
            /* Ghi nhận thêm 1 token con vào cha hiện tại (key hoặc array) */
            if (parser->toksuper != -1 && tokens != NULL) {
                tokens[parser->toksuper].size++;
            }
            break;

        /* ---- Mọi ký tự lạ khác ngoài đặc tả JSON đều bị từ chối ngay ---- */
        default:
            return JSMN_ERROR_INVAL;
        }
    }

    /*
     * Hậu kiểm sau khi quét hết chuỗi: duyệt ngược toàn bộ token đã tạo để chắc
     * chắn không còn Object `{` hay Array `[` nào bị bỏ ngỏ chưa có dấu đóng.
     */
    if (tokens != NULL) {
        for (i = (int32_t)parser->toknext - 1; i >= 0; i--) {
            if (tokens[i].start != -1 && tokens[i].end == -1) {
                return JSMN_ERROR_PART; /* Chuỗi JSON bị cắt dở, thiếu ngoặc đóng */
            }
        }
    }
    return count;
}

#ifdef __cplusplus
}
#endif

#endif /* JSMN_H */
