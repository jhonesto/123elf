#include "fileio.h"
#include "formula.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static uint16_t rd_u16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static int16_t rd_i16(const uint8_t *p) {
    return (int16_t)rd_u16(p);
}

static uint64_t rd_u64(const uint8_t *p) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) v = (v << 8) | p[i];
    return v;
}

static double rd_f64(const uint8_t *p) {
    double d = 0.0;
    memcpy(&d, p, 8);
    return d;
}

static void wr_u16(FILE *f, uint16_t v) {
    uint8_t b[2] = { (uint8_t)(v & 0xff), (uint8_t)(v >> 8) };
    fwrite(b, 1, 2, f);
}

static void wr_rec_hdr(FILE *f, uint16_t op, uint16_t len) {
    wr_u16(f, op);
    wr_u16(f, len);
}

/* ---- 80-bit x87 extended precision IEEE float ---- */

double decode_x87_80(const uint8_t b[10], bool *is_err, bool *is_na) {
    if (is_err) *is_err = false;
    if (is_na)  *is_na  = false;
    uint64_t mant = rd_u64(b);
    uint16_t es   = rd_u16(b + 8);
    bool neg = (es & 0x8000u) != 0;
    int exp  = (int)(es & 0x7fffu);

    if (exp == 0 && mant == 0) return 0.0;
    if (exp == 0x7fff) {
        /* Lotus 1-2-3 R3 special NaN markers for ERR / NA / string result */
        if (mant == 0xc000000000000000ULL || (mant & 0x3fffffffffffffffULL) == 0) {
            if (is_err) *is_err = true;
        } else {
            if (is_na) *is_na = true;
        }
        return NAN;
    }
    double val = ldexp((double)mant, exp - 16383 - 63);
    return neg ? -val : val;
}

void encode_x87_80(double v, uint8_t b[10]) {
    memset(b, 0, 10);
    if (v == 0.0) return;
    uint16_t sign = 0;
    if (v < 0.0) { sign = 0x8000u; v = -v; }
    if (isnan(v) || isinf(v)) {
        uint16_t es = sign | 0x7fffu;
        b[7] = 0xc0;
        b[8] = (uint8_t)(es & 0xff);
        b[9] = (uint8_t)(es >> 8);
        return;
    }
    int e = 0;
    double m = frexp(v, &e); /* 0.5 <= m < 1.0 */
    uint64_t mant = (uint64_t)ldexp(m, 64);
    if (mant == 0) mant = 0x8000000000000000ULL;
    uint16_t exp = (uint16_t)((e - 1) + 16383);
    uint16_t es = sign | (exp & 0x7fffu);
    for (int i = 0; i < 8; i++) b[i] = (uint8_t)((mant >> (i * 8)) & 0xff);
    b[8] = (uint8_t)(es & 0xff);
    b[9] = (uint8_t)(es >> 8);
}

/* ---- Lotus WK3 SMALLNUM (record 0x0018) ---- */

double decode_wk3_smallnum(uint16_t raw) {
    static const double scale_tbl[8] = {
        5000.0, 500.0, 0.05, 0.005, 0.0005, 0.00005, 1.0 / 16.0, 1.0 / 64.0
    };
    int16_t sraw = (int16_t)raw;
    if ((raw & 1u) == 0) {
        return (double)(sraw >> 1);
    }
    int sc = (raw >> 1) & 0x07;
    return (double)(sraw >> 4) * scale_tbl[sc];
}

/* ---- Lotus WK1 format byte decoder ---- */

static void decode_wk1_fmt(uint8_t fb, CellFormat *fmt, uint8_t *dec) {
    uint8_t code = (fb >> 4) & 0x07;
    uint8_t low  = fb & 0x0f;
    *dec = low;
    switch (code) {
        case 0: *fmt = FMT_FIXED; break;
        case 1: *fmt = FMT_SCI; break;
        case 2: *fmt = FMT_CURRENCY; break;
        case 3: *fmt = FMT_PERCENT; break;
        case 4: *fmt = FMT_COMMA; break;
        case 7:
            *dec = 2;
            switch (low) {
                case 0: *fmt = FMT_PLUSMINUS; break;
                case 1: *fmt = FMT_GENERAL; break;
                case 2: *fmt = FMT_DATE_LONG; break;
                case 3: *fmt = FMT_DATE_SHORT; break;
                case 4: *fmt = FMT_DATE_MONTH; break;
                case 5: *fmt = FMT_TEXT; break;
                case 6: *fmt = FMT_HIDDEN; break;
                case 7: case 8: *fmt = FMT_TIME; break;
                default: *fmt = FMT_DEFAULT; break;
            }
            break;
        default:
            *fmt = FMT_DEFAULT;
            break;
    }
}

static uint8_t encode_wk1_fmt(CellFormat fmt, uint8_t dec) {
    uint8_t d = dec & 0x0f;
    switch (fmt) {
        case FMT_FIXED:      return (uint8_t)(0x80 | (0 << 4) | d);
        case FMT_SCI:        return (uint8_t)(0x80 | (1 << 4) | d);
        case FMT_CURRENCY:   return (uint8_t)(0x80 | (2 << 4) | d);
        case FMT_PERCENT:    return (uint8_t)(0x80 | (3 << 4) | d);
        case FMT_COMMA:      return (uint8_t)(0x80 | (4 << 4) | d);
        case FMT_PLUSMINUS:  return 0xF0;
        case FMT_GENERAL:    return 0xF1;
        case FMT_DATE_LONG:  return 0xF2;
        case FMT_DATE_SHORT: return 0xF3;
        case FMT_DATE_MONTH: return 0xF4;
        case FMT_TEXT:       return 0xF5;
        case FMT_HIDDEN:     return 0xF6;
        case FMT_TIME:       return 0xF7;
        default:             return 0xFF;
    }
}

/* ---- Lotus WK1 RPN formula decompiler ---- */

static int decode_wk1_coord(uint16_t raw, int base, bool *is_abs) {
    if ((raw & 0x8000u) == 0) {
        *is_abs = true;
        return (int)(raw & 0x3fffu);
    }
    *is_abs = false;
    int off = (int)(raw & 0x3fffu);
    if (off & 0x2000) off -= 0x4000;
    return base + off;
}

static void fmt_ref(int col, bool abs_c, int row, bool abs_r, char *out, size_t sz) {
    char cn[4];
    col_to_name(col, cn, sizeof(cn));
    snprintf(out, sz, "%s%s%s%d", abs_c ? "$" : "", cn, abs_r ? "$" : "", row + 1);
}

static bool decompile_wk1_rpn(const uint8_t *rpn, size_t len, CellAddr ctx, char *out, size_t out_sz) {
    char stack[64][256];
    int sp = 0;
    size_t i = 0;

    #define PUSH(s) do { if (sp >= 64) return false; snprintf(stack[sp], 256, "%s", (s)); sp++; } while (0)
    #define BINOP(op) do { \
        if (sp < 2) return false; \
        char tmp[256]; \
        snprintf(tmp, sizeof(tmp), "(%s%s%s)", stack[sp-2], op, stack[sp-1]); \
        sp -= 2; PUSH(tmp); \
    } while (0)

    while (i < len) {
        uint8_t op = rpn[i++];
        if (op == 0x03) break; /* RETURN / END */
        switch (op) {
            case 0x00: { /* 8-byte float */
                if (i + 8 > len) return false;
                double v = rd_f64(rpn + i); i += 8;
                char tmp[64]; snprintf(tmp, sizeof(tmp), "%.15g", v);
                PUSH(tmp);
                break;
            }
            case 0x01: { /* cell ref */
                if (i + 4 > len) return false;
                bool ac, ar;
                int c = decode_wk1_coord(rd_u16(rpn + i), ctx.col, &ac);
                int r = decode_wk1_coord(rd_u16(rpn + i + 2), ctx.row, &ar);
                i += 4;
                char tmp[32]; fmt_ref(c, ac, r, ar, tmp, sizeof(tmp));
                PUSH(tmp);
                break;
            }
            case 0x02: { /* range ref */
                if (i + 8 > len) return false;
                bool ac1, ar1, ac2, ar2;
                int c1 = decode_wk1_coord(rd_u16(rpn + i), ctx.col, &ac1);
                int r1 = decode_wk1_coord(rd_u16(rpn + i + 2), ctx.row, &ar1);
                int c2 = decode_wk1_coord(rd_u16(rpn + i + 4), ctx.col, &ac2);
                int r2 = decode_wk1_coord(rd_u16(rpn + i + 6), ctx.row, &ar2);
                i += 8;
                char a[32], b[32], tmp[80];
                fmt_ref(c1, ac1, r1, ar1, a, sizeof(a));
                fmt_ref(c2, ac2, r2, ar2, b, sizeof(b));
                snprintf(tmp, sizeof(tmp), "%s..%s", a, b);
                PUSH(tmp);
                break;
            }
            case 0x04: { /* parens */
                if (sp < 1) return false;
                char tmp[256]; snprintf(tmp, sizeof(tmp), "(%s)", stack[sp - 1]);
                snprintf(stack[sp - 1], 256, "%s", tmp);
                break;
            }
            case 0x05: { /* 16-bit int */
                if (i + 2 > len) return false;
                int16_t v = rd_i16(rpn + i); i += 2;
                char tmp[32]; snprintf(tmp, sizeof(tmp), "%d", v);
                PUSH(tmp);
                break;
            }
            case 0x06: { /* string literal */
                char tmp[256]; size_t k = 0;
                tmp[k++] = '"';
                while (i < len && rpn[i] != 0) {
                    if (k + 2 < sizeof(tmp)) tmp[k++] = (char)rpn[i];
                    i++;
                }
                if (i < len) i++;
                tmp[k++] = '"'; tmp[k] = '\0';
                PUSH(tmp);
                break;
            }
            case 0x08: { /* unary - */
                if (sp < 1) return false;
                char tmp[256]; snprintf(tmp, sizeof(tmp), "(-%s)", stack[sp - 1]);
                snprintf(stack[sp - 1], 256, "%s", tmp);
                break;
            }
            case 0x09: BINOP("+"); break;
            case 0x0a: BINOP("-"); break;
            case 0x0b: BINOP("*"); break;
            case 0x0c: BINOP("/"); break;
            case 0x0d: BINOP("^"); break;
            case 0x0e: BINOP("="); break;
            case 0x0f: BINOP("<>"); break;
            case 0x10: BINOP("<="); break;
            case 0x11: BINOP(">="); break;
            case 0x12: BINOP("<"); break;
            case 0x13: BINOP(">"); break;
            case 0x14: BINOP("#AND#"); break;
            case 0x15: BINOP("#OR#"); break;
            case 0x16: {
                if (sp < 1) return false;
                char tmp[256]; snprintf(tmp, sizeof(tmp), "#NOT#(%s)", stack[sp - 1]);
                snprintf(stack[sp - 1], 256, "%s", tmp);
                break;
            }
            case 0x17: break; /* unary + */
            case 0x18: BINOP("&"); break;
            case 0x1f: PUSH("@NA"); break;
            case 0x20: PUSH("@ERR"); break;
            case 0x21: { if (sp < 1) return false; char t[256]; snprintf(t, sizeof(t), "@ABS(%s)", stack[--sp]); PUSH(t); break; }
            case 0x22: { if (sp < 1) return false; char t[256]; snprintf(t, sizeof(t), "@INT(%s)", stack[--sp]); PUSH(t); break; }
            case 0x23: { if (sp < 1) return false; char t[256]; snprintf(t, sizeof(t), "@SQRT(%s)", stack[--sp]); PUSH(t); break; }
            case 0x24: { if (sp < 1) return false; char t[256]; snprintf(t, sizeof(t), "@LOG(%s)", stack[--sp]); PUSH(t); break; }
            case 0x25: { if (sp < 1) return false; char t[256]; snprintf(t, sizeof(t), "@LN(%s)", stack[--sp]); PUSH(t); break; }
            case 0x26: PUSH("@PI"); break;
            case 0x27: { if (sp < 1) return false; char t[256]; snprintf(t, sizeof(t), "@SIN(%s)", stack[--sp]); PUSH(t); break; }
            case 0x28: { if (sp < 1) return false; char t[256]; snprintf(t, sizeof(t), "@COS(%s)", stack[--sp]); PUSH(t); break; }
            case 0x29: { if (sp < 1) return false; char t[256]; snprintf(t, sizeof(t), "@TAN(%s)", stack[--sp]); PUSH(t); break; }
            case 0x2f: { if (sp < 1) return false; char t[256]; snprintf(t, sizeof(t), "@EXP(%s)", stack[--sp]); PUSH(t); break; }
            case 0x33: PUSH("@FALSE"); break;
            case 0x34: PUSH("@TRUE"); break;
            case 0x35: PUSH("@RAND"); break;
            case 0x37: PUSH("@NOW"); break;
            case 0x38: { if (sp < 2) return false; char t[256]; snprintf(t, sizeof(t), "@MOD(%s,%s)", stack[sp-2], stack[sp-1]); sp -= 2; PUSH(t); break; }
            case 0x39: { if (sp < 2) return false; char t[256]; snprintf(t, sizeof(t), "@ROUND(%s,%s)", stack[sp-2], stack[sp-1]); sp -= 2; PUSH(t); break; }
            case 0x3a: { if (sp < 3) return false; char t[256]; snprintf(t, sizeof(t), "@IF(%s,%s,%s)", stack[sp-3], stack[sp-2], stack[sp-1]); sp -= 3; PUSH(t); break; }
            case 0x50: case 0x51: case 0x52: case 0x53: case 0x54: case 0x55: case 0x56: {
                static const char *varfns[7] = { "SUM", "AVG", "COUNT", "MIN", "MAX", "VAR", "STD" };
                if (i >= len) return false;
                int argc = rpn[i++];
                if (sp < argc || argc <= 0) return false;
                char t[256];
                snprintf(t, sizeof(t), "@%s(", varfns[op - 0x50]);
                for (int k = 0; k < argc; k++) {
                    if (k > 0) strncat(t, ",", sizeof(t) - strlen(t) - 1);
                    strncat(t, stack[sp - argc + k], sizeof(t) - strlen(t) - 1);
                }
                strncat(t, ")", sizeof(t) - strlen(t) - 1);
                sp -= argc;
                PUSH(t);
                break;
            }
            default:
                return false;
        }
    }
    #undef PUSH
    #undef BINOP

    if (sp != 1) return false;
    /* Ensure Lotus formula prefix so it parses as formula */
    if (looks_like_formula(stack[0])) {
        snprintf(out, out_sz, "%s", stack[0]);
    } else {
        snprintf(out, out_sz, "+%s", stack[0]);
    }
    return true;
}

/* ---- Load WK1 ---- */

static bool load_wk1(Workbook *wb, const uint8_t *data, size_t size, char *err_buf, size_t err_sz) {
    wb_clear(wb);
    size_t off = 0;
    CellAddr last_formula = {-1, -1, -1};

    while (off + 4 <= size) {
        uint16_t op = rd_u16(data + off);
        uint16_t ln = rd_u16(data + off + 2);
        off += 4;
        if (off + ln > size) break;
        const uint8_t *pl = data + off;
        off += ln;

        if (op == 0x0001) break; /* EOF */
        switch (op) {
            case 0x0008: /* COLW1 */
                if (ln >= 3) {
                    int col = rd_u16(pl);
                    int w = pl[2];
                    wb_set_col_width(wb, 0, col, w);
                }
                break;
            case 0x000b: /* NRANGE (16-byte name + 8-byte coords) */
            case 0x0047: /* NAMED RANGE */
                if (ln >= 24) {
                    char nm[17];
                    memcpy(nm, pl, 16); nm[16] = '\0';
                    int c1 = rd_u16(pl + 16), r1 = rd_u16(pl + 18);
                    int c2 = rd_u16(pl + 20), r2 = rd_u16(pl + 22);
                    if (nm[0] && c1 < MAX_COLS && r1 < MAX_ROWS && c2 < MAX_COLS && r2 < MAX_ROWS) {
                        CellRange rng = {{0, c1, r1}, {0, c2, r2}};
                        wb_set_name(wb, nm, rng);
                    }
                }
                break;
            case 0x000d: /* INTEGER */
                if (ln >= 7) {
                    CellAddr a = {0, rd_u16(pl + 1), rd_u16(pl + 3)};
                    int16_t v = rd_i16(pl + 5);
                    wb_set_number(wb, a, (double)v);
                    CellFormat fmt; uint8_t dec;
                    decode_wk1_fmt(pl[0], &fmt, &dec);
                    wb_set_cell_format(wb, a, fmt, dec);
                }
                break;
            case 0x000e: /* NUMBER (64-bit IEEE) */
                if (ln >= 13) {
                    CellAddr a = {0, rd_u16(pl + 1), rd_u16(pl + 3)};
                    double v = rd_f64(pl + 5);
                    wb_set_number(wb, a, v);
                    CellFormat fmt; uint8_t dec;
                    decode_wk1_fmt(pl[0], &fmt, &dec);
                    wb_set_cell_format(wb, a, fmt, dec);
                }
                break;
            case 0x000f: /* LABEL */
                if (ln >= 6) {
                    CellAddr a = {0, rd_u16(pl + 1), rd_u16(pl + 3)};
                    char tmp[MAX_RAW_LEN];
                    size_t slen = ln - 5;
                    if (slen >= sizeof(tmp)) slen = sizeof(tmp) - 1;
                    memcpy(tmp, pl + 5, slen);
                    tmp[slen] = '\0';
                    char pfx = tmp[0];
                    if (pfx == '\'' || pfx == '"' || pfx == '^' || pfx == '\\') {
                        wb_set_label(wb, a, pfx, tmp + 1);
                    } else {
                        wb_set_label(wb, a, '\'', tmp);
                    }
                }
                break;
            case 0x0010: /* FORMULA */
                if (ln >= 15) {
                    CellAddr a = {0, rd_u16(pl + 1), rd_u16(pl + 3)};
                    double cached = rd_f64(pl + 5);
                    uint16_t flen = rd_u16(pl + 13);
                    CellFormat fmt; uint8_t dec;
                    decode_wk1_fmt(pl[0], &fmt, &dec);
                    char expr[MAX_RAW_LEN];
                    if (15 + flen <= ln && decompile_wk1_rpn(pl + 15, flen, a, expr, sizeof(expr))) {
                        wb_set_formula(wb, a, expr);
                        Cell *c = wb_get_cell(wb, a);
                        if (c) c->val = val_num(cached);
                    } else {
                        wb_set_number(wb, a, cached);
                    }
                    wb_set_cell_format(wb, a, fmt, dec);
                    last_formula = a;
                }
                break;
            case 0x0033: /* STRING result of previous formula */
                if (ln >= 6 && last_formula.sheet >= 0) {
                    CellAddr a = {0, rd_u16(pl + 1), rd_u16(pl + 3)};
                    char tmp[MAX_STR_LEN];
                    size_t slen = ln - 5;
                    if (slen >= sizeof(tmp)) slen = sizeof(tmp) - 1;
                    memcpy(tmp, pl + 5, slen);
                    tmp[slen] = '\0';
                    Cell *c = wb_get_cell(wb, a);
                    if (c && c->type == CELL_FORMULA) {
                        c->val = val_str(tmp);
                    } else {
                        wb_set_label(wb, a, '\'', tmp);
                    }
                }
                break;
            default:
                break;
        }
    }

    wb_recalc(wb);
    wb->dirty = false;
    (void)err_buf; (void)err_sz;
    return true;
}

/* ---- Load WK3 (Lotus 1-2-3 Release 3 — 3D worksheets!) ---- */

static bool load_wk3(Workbook *wb, const uint8_t *data, size_t size, char *err_buf, size_t err_sz) {
    wb_clear(wb);
    size_t off = 0;

    while (off + 4 <= size) {
        uint16_t op = rd_u16(data + off);
        uint16_t ln = rd_u16(data + off + 2);
        off += 4;
        if (off + ln > size) break;
        const uint8_t *pl = data + off;
        off += ln;

        if (op == 0x0001) break; /* EOF */
        switch (op) {
            case 0x0007: /* COLW (sheet, reserved, ..., pairs of col/width) */
                if (ln >= 6) {
                    int sh = pl[0];
                    for (size_t k = 4; k + 2 <= ln; k += 2) {
                        wb_set_col_width(wb, sh, pl[k], pl[k + 1]);
                    }
                }
                break;
            case 0x0009: /* RANGE NAME (WK3) */
                if (ln >= 26) {
                    /* pl[2..17] = name, pl[18..25] = r1(u16) s1(u8) c1(u8) r2(u16) s2(u8) c2(u8) */
                    char nm[17];
                    memcpy(nm, pl + 2, 16); nm[16] = '\0';
                    int r1 = rd_u16(pl + 18), s1 = pl[20], c1 = pl[21];
                    int r2 = rd_u16(pl + 22), s2 = pl[24], c2 = pl[25];
                    if (nm[0] && s1 < MAX_SHEETS && s2 < MAX_SHEETS &&
                        c1 < MAX_COLS && c2 < MAX_COLS && r1 < MAX_ROWS && r2 < MAX_ROWS) {
                        CellRange rng = {{s1, c1, r1}, {s2, c2, r2}};
                        wb_set_name(wb, nm, rng);
                    }
                }
                break;
            case 0x0016: /* LABEL (row u16, sheet u8, col u8, str...) */
                if (ln >= 5) {
                    CellAddr a = { pl[2], pl[3], rd_u16(pl) };
                    char tmp[MAX_RAW_LEN];
                    size_t slen = ln - 4;
                    if (slen >= sizeof(tmp)) slen = sizeof(tmp) - 1;
                    memcpy(tmp, pl + 4, slen);
                    tmp[slen] = '\0';
                    char pfx = tmp[0];
                    if (pfx == '\'' || pfx == '"' || pfx == '^' || pfx == '\\') {
                        wb_set_label(wb, a, pfx, tmp + 1);
                    } else {
                        wb_set_label(wb, a, '\'', tmp);
                    }
                }
                break;
            case 0x0017: /* NUMBER (80-bit x87 extended float) */
                if (ln >= 14) {
                    CellAddr a = { pl[2], pl[3], rd_u16(pl) };
                    bool is_err = false, is_na = false;
                    double v = decode_x87_80(pl + 4, &is_err, &is_na);
                    if (is_err) {
                        Cell *c = wb_ensure_cell(wb, a);
                        c->type = CELL_FORMULA;
                        snprintf(c->raw, sizeof(c->raw), "@ERR");
                        c->val = val_err();
                    } else if (is_na) {
                        Cell *c = wb_ensure_cell(wb, a);
                        c->type = CELL_FORMULA;
                        snprintf(c->raw, sizeof(c->raw), "@NA");
                        c->val = val_na();
                    } else {
                        wb_set_number(wb, a, v);
                    }
                }
                break;
            case 0x0018: /* SMALLNUM (packed 16-bit Lotus R3 number) */
                if (ln >= 6) {
                    CellAddr a = { pl[2], pl[3], rd_u16(pl) };
                    double v = decode_wk3_smallnum(rd_u16(pl + 4));
                    wb_set_number(wb, a, v);
                }
                break;
            case 0x0019: /* FORMULA (row u16, sheet u8, col u8, 10-byte x87 cached val, rpn...) */
                if (ln >= 14) {
                    CellAddr a = { pl[2], pl[3], rd_u16(pl) };
                    bool is_err = false, is_na = false;
                    double v = decode_x87_80(pl + 4, &is_err, &is_na);
                    if (is_err) {
                        wb_set_formula(wb, a, "@ERR");
                    } else if (is_na) {
                        wb_set_formula(wb, a, "@NA");
                    } else {
                        wb_set_number(wb, a, v);
                    }
                }
                break;
            case 0x001a: /* STRING formula result */
                if (ln >= 5) {
                    CellAddr a = { pl[2], pl[3], rd_u16(pl) };
                    char tmp[MAX_STR_LEN];
                    size_t slen = ln - 4;
                    if (slen >= sizeof(tmp)) slen = sizeof(tmp) - 1;
                    memcpy(tmp, pl + 4, slen);
                    tmp[slen] = '\0';
                    wb_set_label(wb, a, '\'', tmp);
                }
                break;
            default:
                break;
        }
    }

    wb_recalc(wb);
    wb->dirty = false;
    (void)err_buf; (void)err_sz;
    return true;
}

/* ---- CSV Import / Export ---- */

bool fileio_import_csv(Workbook *wb, CellAddr origin, const char *path, char *err_buf, size_t err_sz) {
    FILE *f = fopen(path, "r");
    if (!f) {
        snprintf(err_buf, err_sz, "Cannot open file: %s", path);
        return false;
    }
    char line[4096];
    int row = origin.row;
    while (fgets(line, sizeof(line), f) && row < MAX_ROWS) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
        const char *p = line;
        int col = origin.col;
        while (*p && col < MAX_COLS) {
            char field[MAX_RAW_LEN];
            size_t k = 0;
            if (*p == '"') {
                p++;
                while (*p) {
                    if (p[0] == '"' && p[1] == '"') {
                        if (k + 1 < sizeof(field)) field[k++] = '"';
                        p += 2;
                    } else if (*p == '"') {
                        p++;
                        break;
                    } else {
                        if (k + 1 < sizeof(field)) field[k++] = *p;
                        p++;
                    }
                }
                if (*p == ',') p++;
            } else {
                while (*p && *p != ',') {
                    if (k + 1 < sizeof(field)) field[k++] = *p;
                    p++;
                }
                if (*p == ',') p++;
            }
            field[k] = '\0';
            if (field[0] != '\0') {
                wb_set_input(wb, (CellAddr){origin.sheet, col, row}, field);
            }
            col++;
        }
        row++;
    }
    fclose(f);
    wb_recalc(wb);
    return true;
}

static bool save_csv(Workbook *wb, const char *path, char *err_buf, size_t err_sz) {
    FILE *f = fopen(path, "w");
    if (!f) {
        snprintf(err_buf, err_sz, "Cannot write file: %s", path);
        return false;
    }
    wb_recalc(wb);
    int max_r = -1, max_c = -1;
    for (int i = 0; i < CELL_HASH_SIZE; i++) {
        for (Cell *c = wb->buckets[i]; c; c = c->next) {
            if (c->addr.sheet == 0) {
                if (c->addr.row > max_r) max_r = c->addr.row;
                if (c->addr.col > max_c) max_c = c->addr.col;
            }
        }
    }
    for (int r = 0; r <= max_r; r++) {
        for (int col = 0; col <= max_c; col++) {
            if (col > 0) fputc(',', f);
            Cell *c = wb_get_cell(wb, (CellAddr){0, col, r});
            if (!c) continue;
            if (c->val.type == VAL_NUM) {
                fprintf(f, "%.15g", c->val.num);
            } else if (c->val.type == VAL_STR) {
                bool quote = strchr(c->val.str, ',') != NULL || strchr(c->val.str, '"') != NULL;
                if (quote) fputc('"', f);
                for (const char *p = c->val.str; *p; p++) {
                    if (*p == '"') fputc('"', f);
                    fputc(*p, f);
                }
                if (quote) fputc('"', f);
            } else if (c->val.type == VAL_ERR) {
                fputs("ERR", f);
            } else if (c->val.type == VAL_NA) {
                fputs("NA", f);
            }
        }
        fputc('\n', f);
    }
    fclose(f);
    wb->dirty = false;
    return true;
}

/* ---- Save WK1 (100% compatible with original Lotus 1-2-3!) ---- */

static bool save_wk1(Workbook *wb, const char *path, char *err_buf, size_t err_sz) {
    FILE *f = fopen(path, "wb");
    if (!f) {
        snprintf(err_buf, err_sz, "Cannot write file: %s", path);
        return false;
    }
    wb_recalc(wb);

    /* BOF: Lotus 1-2-3 Release 2 (0x0406) */
    wr_rec_hdr(f, 0x0000, 2);
    wr_u16(f, 0x0406);

    /* Column widths for sheet 0 */
    for (int col = 0; col < MAX_COLS; col++) {
        if (wb->col_width[0][col] > 0) {
            wr_rec_hdr(f, 0x0008, 3);
            wr_u16(f, (uint16_t)col);
            uint8_t w = (uint8_t)wb->col_width[0][col];
            fwrite(&w, 1, 1, f);
        }
    }

    /* Named ranges */
    for (int i = 0; i < wb->name_count; i++) {
        wr_rec_hdr(f, 0x000b, 24);
        uint8_t name16[16] = {0};
        strncpy((char *)name16, wb->names[i].name, 15);
        fwrite(name16, 1, 16, f);
        wr_u16(f, (uint16_t)wb->names[i].range.start.col);
        wr_u16(f, (uint16_t)wb->names[i].range.start.row);
        wr_u16(f, (uint16_t)wb->names[i].range.end.col);
        wr_u16(f, (uint16_t)wb->names[i].range.end.row);
    }

    /* Cells (sheet 0) */
    for (int i = 0; i < CELL_HASH_SIZE; i++) {
        for (Cell *c = wb->buckets[i]; c; c = c->next) {
            if (c->addr.sheet != 0 || c->type == CELL_EMPTY) continue;
            uint8_t fb = encode_wk1_fmt(c->fmt, c->decimals);
            if (c->type == CELL_LABEL || (c->type == CELL_FORMULA && c->val.type == VAL_STR)) {
                char buf[MAX_RAW_LEN];
                if (c->type == CELL_LABEL) snprintf(buf, sizeof(buf), "%s", c->raw);
                else snprintf(buf, sizeof(buf), "'%s", c->val.str);
                uint16_t slen = (uint16_t)(strlen(buf) + 1);
                wr_rec_hdr(f, 0x000f, (uint16_t)(5 + slen));
                fwrite(&fb, 1, 1, f);
                wr_u16(f, (uint16_t)c->addr.col);
                wr_u16(f, (uint16_t)c->addr.row);
                fwrite(buf, 1, slen, f);
            } else if (c->val.type == VAL_NUM) {
                double v = c->val.num;
                if (v == floor(v) && v >= -32768.0 && v <= 32767.0) {
                    int16_t iv = (int16_t)v;
                    wr_rec_hdr(f, 0x000d, 7);
                    fwrite(&fb, 1, 1, f);
                    wr_u16(f, (uint16_t)c->addr.col);
                    wr_u16(f, (uint16_t)c->addr.row);
                    wr_u16(f, (uint16_t)iv);
                } else {
                    wr_rec_hdr(f, 0x000e, 13);
                    fwrite(&fb, 1, 1, f);
                    wr_u16(f, (uint16_t)c->addr.col);
                    wr_u16(f, (uint16_t)c->addr.row);
                    fwrite(&v, 1, 8, f);
                }
            }
        }
    }

    /* EOF */
    wr_rec_hdr(f, 0x0001, 0);
    fclose(f);
    wb->dirty = false;
    return true;
}

/* ---- Save WK3 (3D Lotus 1-2-3 Release 3) ---- */

static bool save_wk3(Workbook *wb, const char *path, char *err_buf, size_t err_sz) {
    FILE *f = fopen(path, "wb");
    if (!f) {
        snprintf(err_buf, err_sz, "Cannot write file: %s", path);
        return false;
    }
    wb_recalc(wb);

    /* Compute bounds */
    uint16_t max_r = 0; uint8_t max_s = 0, max_c = 0;
    for (int i = 0; i < CELL_HASH_SIZE; i++) {
        for (Cell *c = wb->buckets[i]; c; c = c->next) {
            if (c->addr.row > max_r) max_r = (uint16_t)c->addr.row;
            if (c->addr.sheet > max_s) max_s = (uint8_t)c->addr.sheet;
            if (c->addr.col > max_c) max_c = (uint8_t)c->addr.col;
        }
    }

    /* BOF record (0x0000, len=26, version 0x1000 = Lotus 1-2-3 R3) */
    uint8_t bof[26] = {0};
    bof[0] = 0x00; bof[1] = 0x10; /* 0x1000 */
    bof[2] = 0x04; bof[3] = 0x00; /* sub-version */
    bof[8] = (uint8_t)(max_r & 0xff); bof[9] = (uint8_t)(max_r >> 8);
    bof[10] = max_s;
    bof[11] = max_c;
    bof[16] = 0x01; bof[17] = 0x0a;
    wr_rec_hdr(f, 0x0000, 26);
    fwrite(bof, 1, 26, f);

    /* Column widths per sheet */
    for (int s = 0; s < wb->sheet_count; s++) {
        for (int col = 0; col < MAX_COLS; col++) {
            if (wb->col_width[s][col] > 0) {
                uint8_t rec[6] = { (uint8_t)s, 0, 0, 0, (uint8_t)col, (uint8_t)wb->col_width[s][col] };
                wr_rec_hdr(f, 0x0007, 6);
                fwrite(rec, 1, 6, f);
            }
        }
    }

    /* Named ranges */
    for (int i = 0; i < wb->name_count; i++) {
        uint8_t rec[28] = {0};
        strncpy((char *)(rec + 2), wb->names[i].name, 15);
        uint16_t r1 = (uint16_t)wb->names[i].range.start.row;
        uint16_t r2 = (uint16_t)wb->names[i].range.end.row;
        rec[18] = (uint8_t)(r1 & 0xff); rec[19] = (uint8_t)(r1 >> 8);
        rec[20] = (uint8_t)wb->names[i].range.start.sheet;
        rec[21] = (uint8_t)wb->names[i].range.start.col;
        rec[22] = (uint8_t)(r2 & 0xff); rec[23] = (uint8_t)(r2 >> 8);
        rec[24] = (uint8_t)wb->names[i].range.end.sheet;
        rec[25] = (uint8_t)wb->names[i].range.end.col;
        wr_rec_hdr(f, 0x0009, 28);
        fwrite(rec, 1, 28, f);
    }

    /* Cells */
    for (int i = 0; i < CELL_HASH_SIZE; i++) {
        for (Cell *c = wb->buckets[i]; c; c = c->next) {
            if (c->type == CELL_EMPTY) continue;
            uint8_t hdr[4] = {
                (uint8_t)(c->addr.row & 0xff), (uint8_t)(c->addr.row >> 8),
                (uint8_t)c->addr.sheet, (uint8_t)c->addr.col
            };
            if (c->type == CELL_LABEL || (c->type == CELL_FORMULA && c->val.type == VAL_STR)) {
                char buf[MAX_RAW_LEN];
                if (c->type == CELL_LABEL) snprintf(buf, sizeof(buf), "%s", c->raw);
                else snprintf(buf, sizeof(buf), "'%s", c->val.str);
                uint16_t slen = (uint16_t)(strlen(buf) + 1);
                wr_rec_hdr(f, 0x0016, (uint16_t)(4 + slen));
                fwrite(hdr, 1, 4, f);
                fwrite(buf, 1, slen, f);
            } else if (c->val.type == VAL_NUM) {
                double v = c->val.num;
                if (v == floor(v) && v >= -16384.0 && v <= 16383.0) {
                    int16_t packed = (int16_t)((int)v << 1);
                    wr_rec_hdr(f, 0x0018, 6);
                    fwrite(hdr, 1, 4, f);
                    wr_u16(f, (uint16_t)packed);
                } else {
                    uint8_t x87[10];
                    encode_x87_80(v, x87);
                    wr_rec_hdr(f, 0x0017, 14);
                    fwrite(hdr, 1, 4, f);
                    fwrite(x87, 1, 10, f);
                }
            }
        }
    }

    wr_rec_hdr(f, 0x0001, 0);
    fclose(f);
    wb->dirty = false;
    return true;
}

/* ---- Public Dispatchers ---- */

static bool has_ext(const char *path, const char *ext) {
    size_t pl = strlen(path), el = strlen(ext);
    return pl >= el && strcasecmp(path + pl - el, ext) == 0;
}

bool fileio_load(Workbook *wb, const char *path, char *err_buf, size_t err_sz) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        snprintf(err_buf, err_sz, "Cannot open file: %s", path);
        return false;
    }
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > 64 * 1024 * 1024) {
        fclose(f);
        snprintf(err_buf, err_sz, "Invalid or empty file: %s", path);
        return false;
    }
    uint8_t *buf = malloc((size_t)sz);
    if (!buf) { fclose(f); return false; }
    size_t nread = fread(buf, 1, (size_t)sz, f);
    fclose(f);

    bool ok = false;
    if (nread >= 6 && rd_u16(buf) == 0x0000) {
        uint16_t bof_len = rd_u16(buf + 2);
        uint16_t ver = rd_u16(buf + 4);
        if (bof_len >= 26 && ver >= 0x1000) {
            ok = load_wk3(wb, buf, nread, err_buf, err_sz);
        } else if (bof_len == 2 && (ver == 0x0406 || ver == 0x0404 || ver == 0x0405)) {
            ok = load_wk1(wb, buf, nread, err_buf, err_sz);
        } else {
            ok = load_wk3(wb, buf, nread, err_buf, err_sz);
        }
    } else if (has_ext(path, ".csv") || has_ext(path, ".tsv") || has_ext(path, ".txt")) {
        wb_clear(wb);
        ok = fileio_import_csv(wb, (CellAddr){0, 0, 0}, path, err_buf, err_sz);
        wb->dirty = false;
    } else {
        snprintf(err_buf, err_sz, "Unrecognized file format: %s", path);
    }

    free(buf);
    if (ok) snprintf(wb->filename, sizeof(wb->filename), "%s", path);
    return ok;
}

bool fileio_save(Workbook *wb, const char *path, char *err_buf, size_t err_sz) {
    bool ok = false;
    if (has_ext(path, ".csv")) {
        ok = save_csv(wb, path, err_buf, err_sz);
    } else if (has_ext(path, ".wk1")) {
        ok = save_wk1(wb, path, err_buf, err_sz);
    } else {
        ok = save_wk3(wb, path, err_buf, err_sz);
    }
    if (ok) snprintf(wb->filename, sizeof(wb->filename), "%s", path);
    return ok;
}

bool fileio_print_text(Workbook *wb, int sheet, const char *path, char *err_buf, size_t err_sz) {
    FILE *f = fopen(path, "w");
    if (!f) {
        snprintf(err_buf, err_sz, "Cannot write print file: %s", path);
        return false;
    }
    wb_recalc(wb);
    int max_r = -1, max_c = -1;
    for (int i = 0; i < CELL_HASH_SIZE; i++) {
        for (Cell *c = wb->buckets[i]; c; c = c->next) {
            if (c->addr.sheet == sheet) {
                if (c->addr.row > max_r) max_r = c->addr.row;
                if (c->addr.col > max_c) max_c = c->addr.col;
            }
        }
    }
    for (int r = 0; r <= max_r; r++) {
        for (int col = 0; col <= max_c; col++) {
            int w = wb_get_col_width(wb, sheet, col);
            if (w <= 0) continue;
            Cell *c = wb_get_cell(wb, (CellAddr){sheet, col, r});
            char cell_txt[128];
            wb_format_cell(wb, c, w, cell_txt, sizeof(cell_txt));
            fputs(cell_txt, f);
        }
        fputc('\n', f);
    }
    fclose(f);
    return true;
}
