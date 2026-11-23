/*
 * gen_vn_font.c — Công cụ build-time sinh static LVGL v9 bitmap font (.c)
 *                 hỗ trợ đầy đủ ASCII + Tiếng Việt có dấu từ file TTF.
 *
 * Biên dịch trên Orange Pi:
 *   gcc -O2 -Wall -Wextra $(pkg-config --cflags freetype2) \
 *       tools/gen_vn_font.c $(pkg-config --libs freetype2) -o build/gen_vn_font
 *
 * Sử dụng:
 *   ./build/gen_vn_font <ttf_path> <px_size> <symbol_name> <out_c_file>
 */

#include <ft2build.h>
#include FT_FREETYPE_H

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#define MAX_CODEPOINTS  512U
#define MAX_BITMAP_BYTES (256U * 1024U)

typedef struct {
    uint32_t cp;
    uint32_t bitmap_index;
    uint32_t adv_w;
    uint16_t box_w;
    uint16_t box_h;
    int16_t  ofs_x;
    int16_t  ofs_y;
} glyph_rec_t;

static uint32_t g_cps[MAX_CODEPOINTS];
static size_t   g_cp_count = 0U;

static glyph_rec_t g_glyphs[MAX_CODEPOINTS + 1U];
static uint8_t     g_bitmap[MAX_BITMAP_BYTES];
static size_t      g_bitmap_len = 0U;

static void add_cp(uint32_t cp)
{
    size_t i;
    if (g_cp_count >= MAX_CODEPOINTS) {
        return;
    }
    for (i = 0U; i < g_cp_count; i++) {
        if (g_cps[i] == cp) {
            return;
        }
    }
    g_cps[g_cp_count++] = cp;
}

static void add_range(uint32_t start, uint32_t end)
{
    uint32_t cp;
    for (cp = start; cp <= end; cp++) {
        add_cp(cp);
    }
}

static int cmp_u32(const void *a, const void *b)
{
    uint32_t va = *(const uint32_t *)a;
    uint32_t vb = *(const uint32_t *)b;
    if (va < vb) { return -1; }
    if (va > vb) { return  1; }
    return 0;
}

static void build_vietnamese_charset(void)
{
    /* ASCII in được */
    add_range(0x0020U, 0x007EU);
    /* Ký hiệu độ (°) */
    add_cp(0x00B0U);
    /* Latin-1 Supplement (dấu Việt) */
    add_range(0x00C0U, 0x00C3U);
    add_range(0x00C8U, 0x00CAU);
    add_range(0x00CCU, 0x00CDU);
    add_range(0x00D2U, 0x00D5U);
    add_range(0x00D9U, 0x00DAU);
    add_cp(0x00DDU);
    add_range(0x00E0U, 0x00E3U);
    add_range(0x00E8U, 0x00EAU);
    add_range(0x00ECU, 0x00EDU);
    add_range(0x00F2U, 0x00F5U);
    add_range(0x00F9U, 0x00FAU);
    add_cp(0x00FDU);
    /* Latin Extended-A/B cho Tiếng Việt */
    add_cp(0x0102U); add_cp(0x0103U); /* Ă ă */
    add_cp(0x0110U); add_cp(0x0111U); /* Đ đ */
    add_cp(0x0128U); add_cp(0x0129U); /* Ĩ ĩ */
    add_cp(0x0168U); add_cp(0x0169U); /* Ũ ũ */
    add_cp(0x01A0U); add_cp(0x01A1U); /* Ơ ơ */
    add_cp(0x01AFU); add_cp(0x01B0U); /* Ư ư */
    /* Latin Extended Additional (toàn bộ thanh điệu Tiếng Việt) */
    add_range(0x1EA0U, 0x1EF9U);
    /* Dấu gạch ngang & ba chấm */
    add_cp(0x2013U);
    add_cp(0x2026U);

    qsort(g_cps, g_cp_count, sizeof(uint32_t), cmp_u32);
}

int main(int argc, char *argv[])
{
    FT_Library  ft;
    FT_Face     face;
    const char *ttf_path;
    unsigned int px_size;
    const char *sym_name;
    const char *out_path;
    FILE       *fp;
    int         max_top    = 0;
    int         min_bottom = 0;
    size_t      i;
    uint32_t    max_cp;

    if (argc < 5) {
        fprintf(stderr, "Usage: %s <ttf> <px_size> <symbol> <out.c>\n", argv[0]);
        return 1;
    }

    ttf_path = argv[1];
    px_size  = (unsigned int)strtoul(argv[2], NULL, 10);
    sym_name = argv[3];
    out_path = argv[4];

    if (FT_Init_FreeType(&ft) != 0) {
        fprintf(stderr, "FT_Init_FreeType failed\n");
        return 1;
    }
    if (FT_New_Face(ft, ttf_path, 0, &face) != 0) {
        fprintf(stderr, "FT_New_Face failed for %s\n", ttf_path);
        FT_Done_FreeType(ft);
        return 1;
    }
    if (FT_Set_Pixel_Sizes(face, 0, px_size) != 0) {
        fprintf(stderr, "FT_Set_Pixel_Sizes failed (%u)\n", px_size);
        FT_Done_Face(face);
        FT_Done_FreeType(ft);
        return 1;
    }

    build_vietnamese_charset();
    memset(&g_glyphs[0], 0, sizeof(glyph_rec_t)); /* id = 0 reserved */

    for (i = 0U; i < g_cp_count; i++) {
        uint32_t cp = g_cps[i];
        FT_GlyphSlot slot;
        glyph_rec_t *gr = &g_glyphs[i + 1U];
        uint32_t y, x;
        uint8_t cur_byte = 0U;
        uint32_t nibble_idx = 0U;

        if (FT_Load_Char(face, cp, FT_LOAD_RENDER | FT_LOAD_TARGET_NORMAL) != 0) {
            fprintf(stderr, "Warning: failed to load U+%04X\n", cp);
            memset(gr, 0, sizeof(*gr));
            gr->cp = cp;
            continue;
        }

        slot = face->glyph;
        gr->cp           = cp;
        gr->bitmap_index = (uint32_t)g_bitmap_len;
        gr->adv_w        = (uint32_t)((slot->advance.x + 2L) >> 2);
        gr->box_w        = (uint16_t)slot->bitmap.width;
        gr->box_h        = (uint16_t)slot->bitmap.rows;
        gr->ofs_x        = (int16_t)slot->bitmap_left;
        gr->ofs_y        = (int16_t)(slot->bitmap_top - (int)slot->bitmap.rows);

        if (gr->box_w > 0U && gr->box_h > 0U) {
            int top = slot->bitmap_top;
            int bot = slot->bitmap_top - (int)slot->bitmap.rows;
            if (top > max_top)    { max_top    = top; }
            if (bot < min_bottom) { min_bottom = bot; }
        }

        for (y = 0U; y < gr->box_h; y++) {
            const uint8_t *row_ptr = slot->bitmap.buffer + ((size_t)y * (size_t)slot->bitmap.pitch);
            for (x = 0U; x < gr->box_w; x++) {
                uint32_t v = row_ptr[x];
                uint8_t q = (uint8_t)((v + 8U) / 17U);
                if (q > 15U) { q = 15U; }

                if ((nibble_idx & 1U) == 0U) {
                    cur_byte = (uint8_t)(q << 4U);
                } else {
                    cur_byte |= q;
                    if (g_bitmap_len < MAX_BITMAP_BYTES) {
                        g_bitmap[g_bitmap_len++] = cur_byte;
                    }
                    cur_byte = 0U;
                }
                nibble_idx++;
            }
        }
        if ((nibble_idx & 1U) != 0U) {
            if (g_bitmap_len < MAX_BITMAP_BYTES) {
                g_bitmap[g_bitmap_len++] = cur_byte;
            }
        }
    }

    fp = fopen(out_path, "w");
    if (!fp) {
        perror("fopen");
        FT_Done_Face(face);
        FT_Done_FreeType(ft);
        return 1;
    }

    int base_line   = (min_bottom < 0) ? (-min_bottom) : 0;
    int line_height = max_top + base_line;
    if (line_height < (int)px_size) {
        line_height = (int)px_size;
    }
    max_cp = g_cps[g_cp_count - 1U];

    fprintf(fp,
            "/* Auto-generated static LVGL v9 Vietnamese font (%u px) */\n"
            "#include \"lvgl.h\"\n\n"
            "#ifndef LV_ATTRIBUTE_LARGE_CONST\n"
            "#define LV_ATTRIBUTE_LARGE_CONST\n"
            "#endif\n\n",
            px_size);

    /* 1. glyph_bitmap */
    fprintf(fp, "static LV_ATTRIBUTE_LARGE_CONST const uint8_t glyph_bitmap[] = {\n");
    for (i = 0U; i < g_bitmap_len; i++) {
        if ((i % 16U) == 0U) { fprintf(fp, "    "); }
        fprintf(fp, "0x%02x%s", g_bitmap[i], (i + 1U < g_bitmap_len) ? ", " : "");
        if ((i % 16U) == 15U || (i + 1U) == g_bitmap_len) { fprintf(fp, "\n"); }
    }
    fprintf(fp, "};\n\n");

    /* 2. glyph_dsc */
    fprintf(fp, "static const lv_font_fmt_txt_glyph_dsc_t glyph_dsc[] = {\n");
    fprintf(fp, "    {.bitmap_index = 0, .adv_w = 0, .box_w = 0, .box_h = 0, .ofs_x = 0, .ofs_y = 0},\n");
    for (i = 1U; i <= g_cp_count; i++) {
        const glyph_rec_t *gr = &g_glyphs[i];
        fprintf(fp,
                "    {.bitmap_index = %u, .adv_w = %u, .box_w = %u, .box_h = %u, .ofs_x = %d, .ofs_y = %d}%s /* U+%04X */\n",
                gr->bitmap_index, gr->adv_w, gr->box_w, gr->box_h, gr->ofs_x, gr->ofs_y,
                (i < g_cp_count) ? "," : "", gr->cp);
    }
    fprintf(fp, "};\n\n");

    /* 3. unicode_list */
    fprintf(fp, "static const uint16_t unicode_list_0[] = {\n");
    for (i = 0U; i < g_cp_count; i++) {
        if ((i % 12U) == 0U) { fprintf(fp, "    "); }
        fprintf(fp, "0x%04x%s", g_cps[i], (i + 1U < g_cp_count) ? ", " : "");
        if ((i % 12U) == 11U || (i + 1U) == g_cp_count) { fprintf(fp, "\n"); }
    }
    fprintf(fp, "};\n\n");

    /* 4. cmaps */
    fprintf(fp,
            "static const lv_font_fmt_txt_cmap_t cmaps[] = {\n"
            "    {\n"
            "        .range_start = 0,\n"
            "        .range_length = %u,\n"
            "        .glyph_id_start = 1,\n"
            "        .unicode_list = unicode_list_0,\n"
            "        .glyph_id_ofs_list = NULL,\n"
            "        .list_length = %zu,\n"
            "        .type = LV_FONT_FMT_TXT_CMAP_SPARSE_TINY\n"
            "    }\n"
            "};\n\n",
            max_cp + 1U, g_cp_count);

    /* 5. font_dsc */
    fprintf(fp,
            "static const lv_font_fmt_txt_dsc_t font_dsc = {\n"
            "    .glyph_bitmap = glyph_bitmap,\n"
            "    .glyph_dsc = glyph_dsc,\n"
            "    .cmaps = cmaps,\n"
            "    .kern_dsc = NULL,\n"
            "    .kern_scale = 0,\n"
            "    .cmap_num = 1,\n"
            "    .bpp = 4,\n"
            "    .kern_classes = 0,\n"
            "    .bitmap_format = 0\n"
            "};\n\n");

    /* 6. lv_font_t */
    fprintf(fp,
            "const lv_font_t %s = {\n"
            "    .get_glyph_dsc = lv_font_get_glyph_dsc_fmt_txt,\n"
            "    .get_glyph_bitmap = lv_font_get_bitmap_fmt_txt,\n"
            "    .line_height = %d,\n"
            "    .base_line = %d,\n"
            "    .subpx = LV_FONT_SUBPX_NONE,\n"
            "    .underline_position = -2,\n"
            "    .underline_thickness = 1,\n"
            "    .dsc = &font_dsc\n"
            "};\n",
            sym_name, line_height, base_line);

    fclose(fp);
    FT_Done_Face(face);
    FT_Done_FreeType(ft);

    printf("[gen_vn_font] Generated %s (%zu glyphs, %zu bitmap bytes, line_h=%d, base=%d)\n",
           out_path, g_cp_count, g_bitmap_len, line_height, base_line);
    return 0;
}
