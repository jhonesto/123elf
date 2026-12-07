#include "ui.h"
#include "fileio.h"
#include "formula.h"
#include "graph.h"

#include <ctype.h>
#include <dirent.h>
#include <ncurses.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

typedef enum {
    MODE_READY = 0,
    MODE_VALUE,
    MODE_LABEL,
    MODE_EDIT,
    MODE_MENU,
    MODE_HELP,
    MODE_ERROR
} UIMode;

typedef struct {
    Workbook *wb;
    CellAddr cur;
    int top_row;
    int left_col;
    UIMode mode;
    bool running;
    bool end_pending;
    char edit_buf[MAX_RAW_LEN];
    int edit_pos;
    char status_msg[256];
} UIState;

/* Color pairs */
enum {
    CP_NORMAL = 1,
    CP_BORDER = 2,
    CP_CURSOR = 3,
    CP_MODE   = 4,
    CP_MENU_HI = 5,
    CP_STATUS = 6,
    CP_ERR    = 7,
    /* 10..16 reserved for ttydraw graph colors */
    CP_G_GREEN = 10,
    CP_G_CYAN = 11,
    CP_G_YELLOW = 12,
    CP_G_MAGENTA = 13,
    CP_G_RED = 14,
    CP_G_WHITE = 15,
    CP_G_GRAY = 16
};

static const char *mode_label(UIMode m) {
    switch (m) {
        case MODE_READY: return "READY";
        case MODE_VALUE: return "VALUE";
        case MODE_LABEL: return "LABEL";
        case MODE_EDIT:  return "EDIT";
        case MODE_MENU:  return "MENU";
        case MODE_HELP:  return "HELP";
        case MODE_ERROR: return "ERROR";
    }
    return "READY";
}

static void init_colors(void) {
    start_color();
    use_default_colors();
    init_pair(CP_NORMAL,  COLOR_WHITE,   COLOR_BLACK);
    init_pair(CP_BORDER,  COLOR_BLACK,   COLOR_CYAN);
    init_pair(CP_CURSOR,  COLOR_BLACK,   COLOR_WHITE);
    init_pair(CP_MODE,    COLOR_BLACK,   COLOR_CYAN);
    init_pair(CP_MENU_HI, COLOR_BLACK,   COLOR_WHITE);
    init_pair(CP_STATUS,  COLOR_CYAN,    COLOR_BLACK);
    init_pair(CP_ERR,     COLOR_WHITE,   COLOR_RED);

    init_pair(CP_G_GREEN,   COLOR_GREEN,   COLOR_BLACK);
    init_pair(CP_G_CYAN,    COLOR_CYAN,    COLOR_BLACK);
    init_pair(CP_G_YELLOW,  COLOR_YELLOW,  COLOR_BLACK);
    init_pair(CP_G_MAGENTA, COLOR_MAGENTA, COLOR_BLACK);
    init_pair(CP_G_RED,     COLOR_RED,     COLOR_BLACK);
    init_pair(CP_G_WHITE,   COLOR_WHITE,   COLOR_BLACK);
    init_pair(CP_G_GRAY,    COLOR_WHITE,   COLOR_BLACK);
}

static int grid_width_cols(UIState *ui, int term_cols) {
    if (ui->wb->graph.split_window && term_cols >= 70) {
        return (term_cols * 55) / 100;
    }
    return term_cols;
}

static void ensure_cursor_visible(UIState *ui, int term_rows, int term_cols) {
    int vis_rows = term_rows - 5;
    if (vis_rows < 1) vis_rows = 1;
    if (ui->cur.row < ui->top_row) ui->top_row = ui->cur.row;
    if (ui->cur.row >= ui->top_row + vis_rows) ui->top_row = ui->cur.row - vis_rows + 1;

    int gw = grid_width_cols(ui, term_cols) - 5;
    if (gw < 9) gw = 9;
    if (ui->cur.col < ui->left_col) ui->left_col = ui->cur.col;
    while (ui->left_col < ui->cur.col) {
        int x = 0;
        for (int c = ui->left_col; c <= ui->cur.col; c++) {
            x += wb_get_col_width(ui->wb, ui->cur.sheet, c);
        }
        if (x <= gw) break;
        ui->left_col++;
    }
}

static void draw_screen(UIState *ui, const char *menu_row1, const char *menu_row2, int menu_hi_start, int menu_hi_len) {
    int rows, cols;
    getmaxyx(stdscr, rows, cols);
    ensure_cursor_visible(ui, rows, cols);

    /* Row 0: Cell address, format, width, raw contents + right-aligned MODE badge */
    move(0, 0);
    clrtoeol();
    char addr_s[16];
    addr_to_str(ui->cur, true, addr_s, sizeof(addr_s));
    Cell *cur_cell = wb_get_cell(ui->wb, ui->cur);
    char fmt_s[16] = "";
    if (cur_cell && cur_cell->fmt != FMT_DEFAULT) {
        format_name_short(cur_cell->fmt, cur_cell->decimals, fmt_s, sizeof(fmt_s));
    }
    char w_s[16] = "";
    if (ui->wb->col_width[ui->cur.sheet][ui->cur.col] > 0) {
        snprintf(w_s, sizeof(w_s), "[W%d] ", ui->wb->col_width[ui->cur.sheet][ui->cur.col]);
    }
    const char *raw = cur_cell ? cur_cell->raw : "";
    char header[512];
    snprintf(header, sizeof(header), "%s: %s%s%s%s",
             addr_s, fmt_s, fmt_s[0] ? " " : "", w_s, raw);
    mvaddnstr(0, 0, header, cols - 9);

    const char *ml = mode_label(ui->mode);
    int badge_w = 7;
    attron(COLOR_PAIR(ui->mode == MODE_ERROR ? CP_ERR : CP_MODE) | A_BOLD);
    mvprintw(0, cols - badge_w, " %-5s ", ml);
    attroff(COLOR_PAIR(ui->mode == MODE_ERROR ? CP_ERR : CP_MODE) | A_BOLD);

    /* Row 1 & 2: Edit line, Menu lines, or Status message */
    move(1, 0); clrtoeol();
    move(2, 0); clrtoeol();
    if (menu_row1) {
        mvaddnstr(1, 0, menu_row1, cols - 1);
        if (menu_hi_len > 0 && menu_hi_start < cols) {
            attron(COLOR_PAIR(CP_MENU_HI) | A_BOLD);
            mvaddnstr(1, menu_hi_start, menu_row1 + menu_hi_start, menu_hi_len);
            attroff(COLOR_PAIR(CP_MENU_HI) | A_BOLD);
        }
        if (menu_row2) {
            attron(COLOR_PAIR(CP_STATUS));
            mvaddnstr(2, 0, menu_row2, cols - 1);
            attroff(COLOR_PAIR(CP_STATUS));
        }
    } else if (ui->mode == MODE_VALUE || ui->mode == MODE_LABEL || ui->mode == MODE_EDIT) {
        mvaddnstr(1, 0, ui->edit_buf, cols - 1);
    } else if (ui->status_msg[0]) {
        if (ui->mode == MODE_ERROR) attron(COLOR_PAIR(CP_ERR));
        else attron(COLOR_PAIR(CP_STATUS));
        mvaddnstr(1, 0, ui->status_msg, cols - 1);
        if (ui->mode == MODE_ERROR) attroff(COLOR_PAIR(CP_ERR));
        else attroff(COLOR_PAIR(CP_STATUS));
    }

    int gw = grid_width_cols(ui, cols);
    int vis_rows = rows - 5;

    /* Row 3: Column header border */
    attron(COLOR_PAIR(CP_BORDER) | A_BOLD);
    mvprintw(3, 0, "  %c  ", (char)('A' + ui->cur.sheet));
    int x = 5;
    for (int col = ui->left_col; col < MAX_COLS && x < gw; col++) {
        int w = wb_get_col_width(ui->wb, ui->cur.sheet, col);
        if (w <= 0) continue;
        int draw_w = (x + w > gw) ? (gw - x) : w;
        char cname[4];
        col_to_name(col, cname, sizeof(cname));
        int clen = (int)strlen(cname);
        int lpad = (draw_w - clen) / 2;
        if (lpad < 0) lpad = 0;
        int rpad = draw_w - clen - lpad;
        if (rpad < 0) rpad = 0;
        mvprintw(3, x, "%*s%.*s%*s", lpad, "", draw_w, cname, rpad, "");
        x += draw_w;
    }
    while (x < gw) { mvaddch(3, x++, ' '); }
    attroff(COLOR_PAIR(CP_BORDER) | A_BOLD);

    /* Rows 4..rows-2: Worksheet grid */
    for (int i = 0; i < vis_rows; i++) {
        int r = ui->top_row + i;
        int sy = 4 + i;
        move(sy, 0);
        if (r >= MAX_ROWS) {
            clrtoeol();
            continue;
        }
        attron(COLOR_PAIR(CP_BORDER));
        mvprintw(sy, 0, "%4d ", r + 1);
        attroff(COLOR_PAIR(CP_BORDER));

        int cx = 5;
        for (int col = ui->left_col; col < MAX_COLS && cx < gw; col++) {
            int w = wb_get_col_width(ui->wb, ui->cur.sheet, col);
            if (w <= 0) continue;
            int draw_w = (cx + w > gw) ? (gw - cx) : w;
            Cell *cell = wb_get_cell(ui->wb, (CellAddr){ui->cur.sheet, col, r});
            char txt[128];
            wb_format_cell(ui->wb, cell, w, txt, sizeof(txt));
            bool is_cur = (col == ui->cur.col && r == ui->cur.row);
            if (is_cur) attron(COLOR_PAIR(CP_CURSOR) | A_BOLD);
            mvaddnstr(sy, cx, txt, draw_w);
            if (is_cur) attroff(COLOR_PAIR(CP_CURSOR) | A_BOLD);
            cx += draw_w;
        }
        while (cx < gw) { mvaddch(sy, cx++, ' '); }
    }

    /* Optional right-hand live ttydraw Graph split window */
    if (ui->wb->graph.split_window && cols - gw >= 22 && vis_rows + 1 >= 10) {
        graph_draw_ncurses(ui->wb, stdscr, 3, gw, vis_rows + 1, cols - gw);
    }

    /* Bottom status bar */
    int bot = rows - 1;
    move(bot, 0); clrtoeol();
    time_t now = time(NULL);
    struct tm tm_now;
    localtime_r(&now, &tm_now);
    static const char *mon[12] = {"Jan","Feb","Mar","Apr","May","Jun","Jul","Aug","Sep","Oct","Nov","Dec"};
    char left_bar[256];
    const char *fn = ui->wb->filename[0] ? ui->wb->filename : "(Untitled)";
    snprintf(left_bar, sizeof(left_bar), " %02d-%s-%04d %02d:%02d  Sheet %c/%d  %s%s",
             tm_now.tm_mday, mon[tm_now.tm_mon], tm_now.tm_year + 1900,
             tm_now.tm_hour, tm_now.tm_min,
             (char)('A' + ui->cur.sheet), ui->wb->sheet_count,
             fn, ui->wb->dirty ? " *" : "");
    attron(COLOR_PAIR(CP_STATUS));
    mvaddnstr(bot, 0, left_bar, cols - 28);
    attroff(COLOR_PAIR(CP_STATUS));

    char badges[64] = "";
    if (ui->end_pending)      strcat(badges, " END ");
    if (ui->wb->needs_recalc) strcat(badges, " CALC ");
    if (ui->wb->has_circ)     strcat(badges, " CIRC ");
    if (ui->wb->undo_depth)   strcat(badges, " UNDO ");
    if (ui->wb->graph.split_window) strcat(badges, " GRAPH ");
    if (badges[0]) {
        attron(COLOR_PAIR(CP_BORDER) | A_BOLD);
        mvprintw(bot, cols - (int)strlen(badges), "%s", badges);
        attroff(COLOR_PAIR(CP_BORDER) | A_BOLD);
    }

    if (ui->mode == MODE_VALUE || ui->mode == MODE_LABEL || ui->mode == MODE_EDIT) {
        curs_set(1);
        int cx_pos = ui->edit_pos < cols - 1 ? ui->edit_pos : cols - 1;
        move(1, cx_pos);
    } else {
        curs_set(0);
    }
    refresh();
}

/* ---- Prompt helper on Row 1 ---- */

static bool prompt_line(UIState *ui, const char *prompt, const char *initial, char *out, size_t out_sz) {
    char buf[MAX_RAW_LEN];
    snprintf(buf, sizeof(buf), "%s", initial ? initial : "");
    int pos = (int)strlen(buf);
    int rows, cols;
    (void)rows;

    while (1) {
        getmaxyx(stdscr, rows, cols);
        draw_screen(ui, NULL, NULL, 0, 0);
        move(1, 0); clrtoeol();
        attron(A_BOLD);
        mvprintw(1, 0, "%s", prompt);
        attroff(A_BOLD);
        int px = (int)strlen(prompt);
        mvaddnstr(1, px, buf, cols - px - 1);
        curs_set(1);
        move(1, px + pos < cols - 1 ? px + pos : cols - 1);
        refresh();

        int ch = getch();
        if (ch == 27 || ch == 3) { /* ESC or Ctrl-C */
            curs_set(0);
            return false;
        } else if (ch == '\n' || ch == '\r' || ch == KEY_ENTER) {
            curs_set(0);
            snprintf(out, out_sz, "%s", buf);
            return true;
        } else if (ch == KEY_BACKSPACE || ch == 127 || ch == 8) {
            if (pos > 0) {
                memmove(buf + pos - 1, buf + pos, strlen(buf + pos) + 1);
                pos--;
            }
        } else if (ch == KEY_LEFT) {
            if (pos > 0) pos--;
        } else if (ch == KEY_RIGHT) {
            if (pos < (int)strlen(buf)) pos++;
        } else if (ch == KEY_HOME || ch == 1) {
            pos = 0;
        } else if (ch == KEY_END || ch == 5) {
            pos = (int)strlen(buf);
        } else if (ch >= 32 && ch < 127) {
            size_t len = strlen(buf);
            if (len + 1 < sizeof(buf)) {
                memmove(buf + pos + 1, buf + pos, len - (size_t)pos + 1);
                buf[pos++] = (char)ch;
            }
        }
    }
}

/* ---- Two-line Lotus 1-2-3 Menu Picker ---- */

typedef struct {
    const char *label;
    const char *desc;
} MenuItem;

static int run_menu(UIState *ui, const MenuItem *items, int count) {
    UIMode prev_mode = ui->mode;
    ui->mode = MODE_MENU;
    int sel = 0;

    while (1) {
        char line1[512] = "";
        int hi_start = 0, hi_len = 0;
        for (int i = 0; i < count; i++) {
            if (i > 0) strncat(line1, "  ", sizeof(line1) - strlen(line1) - 1);
            if (i == sel) {
                hi_start = (int)strlen(line1);
                hi_len = (int)strlen(items[i].label);
            }
            strncat(line1, items[i].label, sizeof(line1) - strlen(line1) - 1);
        }
        draw_screen(ui, line1, items[sel].desc, hi_start, hi_len);

        int ch = getch();
        if (ch == 27 || ch == 3) { /* ESC or Ctrl-C */
            ui->mode = prev_mode;
            return -1;
        } else if (ch == KEY_LEFT) {
            sel = (sel - 1 + count) % count;
        } else if (ch == KEY_RIGHT || ch == ' ') {
            sel = (sel + 1) % count;
        } else if (ch == KEY_HOME) {
            sel = 0;
        } else if (ch == KEY_END) {
            sel = count - 1;
        } else if (ch == '\n' || ch == '\r' || ch == KEY_ENTER) {
            ui->mode = prev_mode;
            return sel;
        } else if (ch >= 32 && ch < 127) {
            char uc = (char)toupper(ch);
            for (int i = 0; i < count; i++) {
                if (toupper((unsigned char)items[i].label[0]) == uc) {
                    ui->mode = prev_mode;
                    return i;
                }
            }
        }
    }
}

/* ---- Interactive File Browser (/File Retrieve) ---- */

static bool browse_and_select_file(UIState *ui, char *out_path, size_t out_sz) {
    char dir_path[512];
    if (!getcwd(dir_path, sizeof(dir_path))) strcpy(dir_path, ".");

    /* Build list of .wk3/.wk1/.csv files in cwd + sample files if present */
    char files[128][512];
    int nfiles = 0;

    const char *scan_dirs[2] = { dir_path, "share/lotus/123.v10/smpfiles" };
    for (int d = 0; d < 2 && nfiles < 120; d++) {
        DIR *dp = opendir(scan_dirs[d]);
        if (!dp) continue;
        struct dirent *de;
        while ((de = readdir(dp)) != NULL && nfiles < 120) {
            const char *nm = de->d_name;
            size_t l = strlen(nm);
            if (l >= 4 && (strcasecmp(nm + l - 4, ".wk3") == 0 ||
                           strcasecmp(nm + l - 4, ".wk1") == 0 ||
                           strcasecmp(nm + l - 4, ".csv") == 0)) {
                if (d == 0) snprintf(files[nfiles++], 512, "%s", nm);
                else snprintf(files[nfiles++], 512, "%s/%s", scan_dirs[d], nm);
            }
        }
        closedir(dp);
    }

    if (nfiles == 0) {
        return prompt_line(ui, "Name of file to retrieve: ", "", out_path, out_sz);
    }

    int sel = 0;
    while (1) {
        int rows, cols;
        getmaxyx(stdscr, rows, cols);
        clear();
        attron(COLOR_PAIR(CP_BORDER) | A_BOLD);
        mvprintw(0, 0, "%-*s", cols, " Lotus 1-2-3 /File Retrieve - Arrows: Select | Enter: Open | T: Type Path | ESC: Cancel ");
        attroff(COLOR_PAIR(CP_BORDER) | A_BOLD);

        int max_vis = rows - 3;
        int start = sel >= max_vis ? sel - max_vis + 1 : 0;
        for (int i = 0; i < max_vis && start + i < nfiles; i++) {
            int idx = start + i;
            if (idx == sel) attron(COLOR_PAIR(CP_CURSOR) | A_BOLD);
            mvprintw(2 + i, 2, "%-*.*s", cols - 4, cols - 4, files[idx]);
            if (idx == sel) attroff(COLOR_PAIR(CP_CURSOR) | A_BOLD);
        }
        refresh();

        int ch = getch();
        if (ch == 27) return false;
        else if (ch == KEY_UP && sel > 0) sel--;
        else if (ch == KEY_DOWN && sel + 1 < nfiles) sel++;
        else if (ch == KEY_PPAGE) { sel -= 10; if (sel < 0) sel = 0; }
        else if (ch == KEY_NPAGE) { sel += 10; if (sel >= nfiles) sel = nfiles - 1; }
        else if (ch == 't' || ch == 'T') {
            return prompt_line(ui, "Name of file to retrieve: ", files[sel], out_path, out_sz);
        } else if (ch == '\n' || ch == '\r' || ch == KEY_ENTER) {
            snprintf(out_path, out_sz, "%s", files[sel]);
            return true;
        }
    }
}

/* ---- Format picker helper ---- */

static bool pick_format(UIState *ui, CellFormat *fmt, uint8_t *dec) {
    static const MenuItem fmts[] = {
        {"Fixed",    "Fixed number of decimal places (x.xx)"},
        {"Sci",      "Exponential format (x.xxE+xx)"},
        {"Currency", "Currency format ($x,xxx.xx)"},
        {",",        "Commas inserted (x,xxx.xx)"},
        {"General",  "Standard format (x.xx or x.xxE+xx)"},
        {"+/-",      "Horizontal bar graph format (+++ or ---)"},
        {"Percent",  "Percent format (x.xx%)"},
        {"Date",     "Date format (DD-MMM-YY)"},
        {"Text",     "Display formulas instead of values"},
        {"Hidden",   "Do not display cell contents"},
        {"Reset",    "Reset to global format"}
    };
    int s = run_menu(ui, fmts, 11);
    if (s < 0) return false;
    *dec = 2;
    switch (s) {
        case 0: *fmt = FMT_FIXED; break;
        case 1: *fmt = FMT_SCI; break;
        case 2: *fmt = FMT_CURRENCY; break;
        case 3: *fmt = FMT_COMMA; break;
        case 4: *fmt = FMT_GENERAL; return true;
        case 5: *fmt = FMT_PLUSMINUS; return true;
        case 6: *fmt = FMT_PERCENT; break;
        case 7: {
            static const MenuItem df[] = {
                {"1 (DD-MMM-YY)", "Lotus standard long date"},
                {"2 (DD-MMM)",    "Lotus standard short date"},
                {"3 (MMM-YY)",    "Month and year"},
                {"Time",          "HH:MM AM/PM"}
            };
            int ds = run_menu(ui, df, 4);
            if (ds < 0) return false;
            *fmt = (ds == 0) ? FMT_DATE_LONG : (ds == 1) ? FMT_DATE_SHORT : (ds == 2) ? FMT_DATE_MONTH : FMT_TIME;
            return true;
        }
        case 8: *fmt = FMT_TEXT; return true;
        case 9: *fmt = FMT_HIDDEN; return true;
        case 10: *fmt = FMT_DEFAULT; return true;
        default: return false;
    }
    char dbuf[16];
    if (!prompt_line(ui, "Enter number of decimal places (0..15): ", "2", dbuf, sizeof(dbuf))) return false;
    int d = atoi(dbuf);
    if (d < 0) d = 0; if (d > 15) d = 15;
    *dec = (uint8_t)d;
    return true;
}

/* ---- Help Modal (F1) ---- */

static void show_help(UIState *ui) {
    UIMode prev = ui->mode;
    ui->mode = MODE_HELP;
    int rows, cols;
    getmaxyx(stdscr, rows, cols);
    clear();
    attron(COLOR_PAIR(CP_BORDER) | A_BOLD);
    mvprintw(0, 0, "%-*s", cols, " Lotus 1-2-3 Native ARM64 (LLVM) - Context Help (Press any key to close) ");
    attroff(COLOR_PAIR(CP_BORDER) | A_BOLD);

    const char *lines[] = {
        "",
        "  NAVIGATION",
        "    Arrow keys / Home / PgUp / PgDn   Move cell pointer",
        "    Tab / Shift-Tab                   Page right / left",
        "    End + Arrow                       Jump to edge of data block",
        "    F5                                GoTo cell address or range name (e.g. A:C10, B:A1)",
        "    Ctrl-N / Ctrl-P                   Next / Previous 3D worksheet (A..Z)",
        "",
        "  EDITING & FORMULAS",
        "    Type text / number / formula      Starts with ' \" ^ \\ (label), digit (number), + - @ ( = (formula)",
        "    F2                                Edit current cell",
        "    F9                                Recalculate workbook",
        "    Ctrl-Z                            Undo last change",
        "    Functions: @SUM @AVG @MIN @MAX @COUNT @IF @ROUND @SQRT @PMT @PV @FV @NPV @IRR",
        "               @VLOOKUP @HLOOKUP @INDEX @CHOOSE @DATE @TODAY @YEAR @MONTH @DAY",
        "               @LEFT @RIGHT @MID @UPPER @LOWER @PROPER @TRIM @LENGTH @STD @VAR ...",
        "",
        "  MENUS & GRAPHS (ttydraw ARM64)",
        "    /                                 Open Lotus 1-2-3 command menu (ESC backs up)",
        "    /File Retrieve                    Browse & load .WK3, .WK1, and .CSV files",
        "    /Graph Type, X, A..F, View (F10)  Draw Line, Bar, Stack-Bar, XY & Pie charts",
        "    /Worksheet Window Graph           Toggle live side-by-side chart pane!",
        "    /Quit Yes                         Exit 1-2-3",
        NULL
    };
    for (int i = 0; lines[i] && i + 1 < rows; i++) {
        mvaddnstr(1 + i, 0, lines[i], cols - 1);
    }
    refresh();
    getch();
    ui->mode = prev;
}

/* ---- Slash Command Menu Tree ---- */

static void handle_slash_menu(UIState *ui) {
    static const MenuItem top[] = {
        {"Worksheet", "Global  Insert  Delete  Column  Erase  Window  Status"},
        {"Range",     "Format  Label  Erase  Name  Value  Trans"},
        {"Copy",      "Copy a cell or range of cells"},
        {"Move",      "Move a cell or range of cells"},
        {"File",      "Retrieve  Save  Import  New  Dir"},
        {"Print",     "File (export formatted text table)"},
        {"Graph",     "Type  X  A  B  C  D  E  F  Reset  View  Options  Quit"},
        {"Data",      "Fill  Sort"},
        {"Quit",      "End the 1-2-3 session"}
    };

    char cur_s[32];
    addr_to_str(ui->cur, true, cur_s, sizeof(cur_s));

    int c = run_menu(ui, top, 9);
    if (c < 0) return;

    switch (c) {
        case 0: { /* Worksheet */
            static const MenuItem ws[] = {
                {"Global", "Format  Label  Col-Width  Recalc"},
                {"Insert", "Column  Row  Sheet"},
                {"Delete", "Column  Row  Sheet"},
                {"Column", "Set-Width  Reset-Width  Hide  Display"},
                {"Erase",  "Clear all worksheets from memory"},
                {"Window", "Graph (toggle live chart pane)  Clear"},
                {"Status", "Display worksheet settings"}
            };
            int w = run_menu(ui, ws, 7);
            if (w == 0) { /* Global */
                static const MenuItem gl[] = {
                    {"Format",    "Set global numeric format"},
                    {"Label",     "Left  Right  Center"},
                    {"Col-Width", "Set global default column width"},
                    {"Recalc",    "Automatic  Manual"}
                };
                int g = run_menu(ui, gl, 4);
                if (g == 0) {
                    CellFormat f; uint8_t d;
                    if (pick_format(ui, &f, &d)) {
                        ui->wb->global_fmt = (f == FMT_DEFAULT) ? FMT_GENERAL : f;
                        ui->wb->global_decimals = d;
                    }
                } else if (g == 1) {
                    static const MenuItem lb[] = {
                        {"Left", "Align labels left (')"},
                        {"Right", "Align labels right (\")"},
                        {"Center", "Center labels (^)"}
                    };
                    int l = run_menu(ui, lb, 3);
                    if (l == 0) ui->wb->default_label_prefix = '\'';
                    else if (l == 1) ui->wb->default_label_prefix = '"';
                    else if (l == 2) ui->wb->default_label_prefix = '^';
                } else if (g == 2) {
                    char buf[16], def[16];
                    snprintf(def, sizeof(def), "%d", ui->wb->default_col_width);
                    if (prompt_line(ui, "Enter global column width (1..72): ", def, buf, sizeof(buf))) {
                        int cw = atoi(buf);
                        if (cw >= 1 && cw <= 72) ui->wb->default_col_width = cw;
                    }
                } else if (g == 3) {
                    static const MenuItem rc[] = {
                        {"Automatic", "Recalculate automatically on changes"},
                        {"Manual",    "Recalculate only when F9 is pressed"}
                    };
                    int r = run_menu(ui, rc, 2);
                    if (r == 0) { ui->wb->auto_recalc = true; wb_recalc(ui->wb); }
                    else if (r == 1) ui->wb->auto_recalc = false;
                }
            } else if (w == 1) { /* Insert */
                static const MenuItem ins[] = {
                    {"Column", "Insert blank column at cell pointer"},
                    {"Row",    "Insert blank row at cell pointer"},
                    {"Sheet",  "Insert new 3D worksheet"}
                };
                int k = run_menu(ui, ins, 3);
                if (k >= 0) {
                    wb_push_undo(ui->wb);
                    if (k == 0) wb_insert_col(ui->wb, ui->cur.sheet, ui->cur.col);
                    else if (k == 1) wb_insert_row(ui->wb, ui->cur.sheet, ui->cur.row);
                    else if (k == 2) { wb_insert_sheet(ui->wb, ui->cur.sheet + 1); ui->cur.sheet++; }
                }
            } else if (w == 2) { /* Delete */
                static const MenuItem del[] = {
                    {"Column", "Delete column at cell pointer"},
                    {"Row",    "Delete row at cell pointer"},
                    {"Sheet",  "Delete current 3D worksheet"}
                };
                int k = run_menu(ui, del, 3);
                if (k >= 0) {
                    wb_push_undo(ui->wb);
                    if (k == 0) wb_delete_col(ui->wb, ui->cur.sheet, ui->cur.col);
                    else if (k == 1) wb_delete_row(ui->wb, ui->cur.sheet, ui->cur.row);
                    else if (k == 2) {
                        wb_delete_sheet(ui->wb, ui->cur.sheet);
                        if (ui->cur.sheet >= ui->wb->sheet_count) ui->cur.sheet = ui->wb->sheet_count - 1;
                    }
                }
            } else if (w == 3) { /* Column */
                static const MenuItem colm[] = {
                    {"Set-Width",   "Set width for current column"},
                    {"Reset-Width", "Reset current column to global width"},
                    {"Hide",        "Hide current column"},
                    {"Display",     "Unhide all hidden columns on this sheet"}
                };
                int k = run_menu(ui, colm, 4);
                if (k == 0) {
                    char buf[16], def[16];
                    snprintf(def, sizeof(def), "%d", wb_get_col_width(ui->wb, ui->cur.sheet, ui->cur.col));
                    if (prompt_line(ui, "Enter column width (1..72): ", def, buf, sizeof(buf))) {
                        int cw = atoi(buf);
                        if (cw >= 1 && cw <= 72) wb_set_col_width(ui->wb, ui->cur.sheet, ui->cur.col, cw);
                    }
                } else if (k == 1) {
                    wb_set_col_width(ui->wb, ui->cur.sheet, ui->cur.col, 0);
                } else if (k == 2) {
                    ui->wb->col_hidden[ui->cur.sheet][ui->cur.col] = true;
                } else if (k == 3) {
                    memset(ui->wb->col_hidden[ui->cur.sheet], 0, sizeof(ui->wb->col_hidden[0]));
                }
            } else if (w == 4) { /* Erase */
                static const MenuItem yn[] = {
                    {"No",  "Do not erase the worksheet"},
                    {"Yes", "Erase all worksheets in memory"}
                };
                if (run_menu(ui, yn, 2) == 1) {
                    wb_clear(ui->wb);
                    ui->cur = (CellAddr){0, 0, 0};
                    ui->top_row = 0; ui->left_col = 0;
                }
            } else if (w == 5) { /* Window */
                static const MenuItem winm[] = {
                    {"Graph", "Toggle live side-by-side ttydraw Graph window"},
                    {"Clear", "Close split Graph window"}
                };
                int k = run_menu(ui, winm, 2);
                if (k == 0) ui->wb->graph.split_window = !ui->wb->graph.split_window;
                else if (k == 1) ui->wb->graph.split_window = false;
            } else if (w == 6) { /* Status */
                snprintf(ui->status_msg, sizeof(ui->status_msg),
                         "Cells: %zu | Sheets: %d | Recalc: %s | ColWidth: %d | Named Ranges: %d",
                         ui->wb->cell_count, ui->wb->sheet_count,
                         ui->wb->auto_recalc ? "Auto" : "Manual",
                         ui->wb->default_col_width, ui->wb->name_count);
            }
            break;
        }
        case 1: { /* Range */
            static const MenuItem rng[] = {
                {"Format", "Format a cell or range of cells"},
                {"Label",  "Align labels in a range (Left / Right / Center)"},
                {"Erase",  "Erase a cell or range of cells"},
                {"Name",   "Create  Delete  Reset"},
                {"Value",  "Copy formulas as static values"},
                {"Trans",  "Transpose rows and columns"}
            };
            int r = run_menu(ui, rng, 6);
            if (r == 0) {
                CellFormat f; uint8_t d;
                if (pick_format(ui, &f, &d)) {
                    char rbuf[64];
                    if (prompt_line(ui, "Enter range to format: ", cur_s, rbuf, sizeof(rbuf))) {
                        CellRange cr;
                        if (parse_range(ui->wb, rbuf, ui->cur.sheet, &cr)) {
                            wb_push_undo(ui->wb);
                            wb_format_range(ui->wb, cr, f, d);
                        }
                    }
                }
            } else if (r == 1) {
                static const MenuItem lb[] = {
                    {"Left", "Align left (')"}, {"Right", "Align right (\")"}, {"Center", "Align center (^)"}
                };
                int l = run_menu(ui, lb, 3);
                if (l >= 0) {
                    char rbuf[64];
                    if (prompt_line(ui, "Enter range of labels: ", cur_s, rbuf, sizeof(rbuf))) {
                        CellRange cr;
                        if (parse_range(ui->wb, rbuf, ui->cur.sheet, &cr)) {
                            wb_push_undo(ui->wb);
                            wb_label_prefix_range(ui->wb, cr, l == 0 ? '\'' : (l == 1 ? '"' : '^'));
                        }
                    }
                }
            } else if (r == 2) {
                char rbuf[64];
                if (prompt_line(ui, "Enter range to erase: ", cur_s, rbuf, sizeof(rbuf))) {
                    CellRange cr;
                    if (parse_range(ui->wb, rbuf, ui->cur.sheet, &cr)) {
                        wb_push_undo(ui->wb);
                        wb_erase_range(ui->wb, cr);
                    }
                }
            } else if (r == 3) {
                static const MenuItem nm[] = {
                    {"Create", "Create or modify a range name"},
                    {"Delete", "Delete a range name"},
                    {"Reset",  "Delete all range names"}
                };
                int k = run_menu(ui, nm, 3);
                if (k == 0) {
                    char nbuf[32], rbuf[64];
                    if (prompt_line(ui, "Enter name: ", "", nbuf, sizeof(nbuf)) &&
                        prompt_line(ui, "Enter range: ", cur_s, rbuf, sizeof(rbuf))) {
                        CellRange cr;
                        if (parse_range(ui->wb, rbuf, ui->cur.sheet, &cr)) {
                            wb_set_name(ui->wb, nbuf, cr);
                            snprintf(ui->status_msg, sizeof(ui->status_msg), "Named range %s created", nbuf);
                        }
                    }
                } else if (k == 1) {
                    char nbuf[32];
                    if (prompt_line(ui, "Enter name to delete: ", "", nbuf, sizeof(nbuf))) {
                        wb_delete_name(ui->wb, nbuf);
                    }
                } else if (k == 2) {
                    ui->wb->name_count = 0;
                }
            } else if (r == 4 || r == 5) {
                char sbuf[64], dbuf[64];
                if (prompt_line(ui, "FROM range: ", cur_s, sbuf, sizeof(sbuf)) &&
                    prompt_line(ui, "TO cell: ", cur_s, dbuf, sizeof(dbuf))) {
                    CellRange src; CellAddr dst; size_t con = 0;
                    if (parse_range(ui->wb, sbuf, ui->cur.sheet, &src) &&
                        parse_addr(dbuf, ui->cur.sheet, &dst, &con)) {
                        wb_push_undo(ui->wb);
                        if (r == 4) wb_value_range(ui->wb, src, dst);
                        else wb_transpose_range(ui->wb, src, dst);
                    }
                }
            }
            break;
        }
        case 2: /* Copy */
        case 3: { /* Move */
            char sbuf[64], dbuf[64];
            if (prompt_line(ui, c == 2 ? "Copy FROM: " : "Move FROM: ", cur_s, sbuf, sizeof(sbuf)) &&
                prompt_line(ui, c == 2 ? "Copy TO: " : "Move TO: ", cur_s, dbuf, sizeof(dbuf))) {
                CellRange src; CellAddr dst; size_t con = 0;
                if (parse_range(ui->wb, sbuf, ui->cur.sheet, &src) &&
                    parse_addr(dbuf, ui->cur.sheet, &dst, &con)) {
                    wb_push_undo(ui->wb);
                    if (c == 2) wb_copy_range(ui->wb, src, dst);
                    else wb_move_range(ui->wb, src, dst);
                }
            }
            break;
        }
        case 4: { /* File */
            static const MenuItem fm[] = {
                {"Retrieve", "Load a .WK3, .WK1, or .CSV file"},
                {"Save",     "Save workbook (.wk3, .wk1, or .csv)"},
                {"Import",   "Import a .CSV file at current cell pointer"},
                {"New",      "Start a new blank workbook"},
                {"Dir",      "Change current directory"}
            };
            int k = run_menu(ui, fm, 5);
            char path[512], err[256] = "";
            if (k == 0) {
                if (browse_and_select_file(ui, path, sizeof(path))) {
                    if (fileio_load(ui->wb, path, err, sizeof(err))) {
                        ui->cur = (CellAddr){0, 0, 0};
                        ui->top_row = 0; ui->left_col = 0;
                        snprintf(ui->status_msg, sizeof(ui->status_msg), "Loaded %s (%zu cells)", path, ui->wb->cell_count);
                    } else {
                        ui->mode = MODE_ERROR;
                        snprintf(ui->status_msg, sizeof(ui->status_msg), "%s", err);
                    }
                }
            } else if (k == 1) {
                const char *def = ui->wb->filename[0] ? ui->wb->filename : "sheet.wk3";
                if (prompt_line(ui, "Enter file name to save (.wk3/.wk1/.csv): ", def, path, sizeof(path))) {
                    if (fileio_save(ui->wb, path, err, sizeof(err))) {
                        snprintf(ui->status_msg, sizeof(ui->status_msg), "Saved %s", path);
                    } else {
                        ui->mode = MODE_ERROR;
                        snprintf(ui->status_msg, sizeof(ui->status_msg), "%s", err);
                    }
                }
            } else if (k == 2) {
                if (prompt_line(ui, "CSV file to import at cursor: ", "", path, sizeof(path))) {
                    wb_push_undo(ui->wb);
                    if (fileio_import_csv(ui->wb, ui->cur, path, err, sizeof(err))) {
                        snprintf(ui->status_msg, sizeof(ui->status_msg), "Imported %s", path);
                    } else {
                        ui->mode = MODE_ERROR;
                        snprintf(ui->status_msg, sizeof(ui->status_msg), "%s", err);
                    }
                }
            } else if (k == 3) {
                wb_clear(ui->wb);
                ui->cur = (CellAddr){0, 0, 0};
                ui->top_row = 0; ui->left_col = 0;
            } else if (k == 4) {
                char cwd[512];
                if (!getcwd(cwd, sizeof(cwd))) strcpy(cwd, ".");
                if (prompt_line(ui, "Enter directory: ", cwd, path, sizeof(path))) {
                    if (chdir(path) == 0) snprintf(ui->status_msg, sizeof(ui->status_msg), "Dir: %s", path);
                    else { ui->mode = MODE_ERROR; snprintf(ui->status_msg, sizeof(ui->status_msg), "Cannot chdir: %s", path); }
                }
            }
            break;
        }
        case 5: { /* Print */
            char path[512], err[256] = "";
            if (prompt_line(ui, "Print formatted sheet to text file: ", "output.prn", path, sizeof(path))) {
                if (fileio_print_text(ui->wb, ui->cur.sheet, path, err, sizeof(err))) {
                    snprintf(ui->status_msg, sizeof(ui->status_msg), "Printed sheet to %s", path);
                } else {
                    ui->mode = MODE_ERROR;
                    snprintf(ui->status_msg, sizeof(ui->status_msg), "%s", err);
                }
            }
            break;
        }
        case 6: { /* Graph (stays in menu until Quit or ESC, just like Lotus 1-2-3!) */
            static const MenuItem gm[] = {
                {"Type",    "Line  Bar  XY  Stack-Bar  Pie"},
                {"X",       "Set X-axis labels / values range"},
                {"A",       "Set data range A"},
                {"B",       "Set data range B"},
                {"C",       "Set data range C"},
                {"D",       "Set data range D"},
                {"E",       "Set data range E"},
                {"F",       "Set data range F"},
                {"Reset",   "Clear all graph settings"},
                {"View",    "Display current graph with ttydraw"},
                {"Options", "Titles  Grid  Legend"},
                {"Quit",    "Return to READY mode"}
            };
            while (1) {
                int g = run_menu(ui, gm, 12);
                if (g < 0 || g == 11) break;
                if (g == 0) {
                    static const MenuItem gt[] = {
                        {"Line", "Line chart"}, {"Bar", "Vertical bar chart"},
                        {"XY", "XY scatter chart"}, {"Stack-Bar", "Stacked bar chart"}, {"Pie", "Pie chart"}
                    };
                    int t = run_menu(ui, gt, 5);
                    if (t >= 0) ui->wb->graph.type = (GraphType)t;
                } else if (g == 1) {
                    char rbuf[64];
                    if (prompt_line(ui, "Enter X-axis range: ", cur_s, rbuf, sizeof(rbuf))) {
                        CellRange cr;
                        if (parse_range(ui->wb, rbuf, ui->cur.sheet, &cr)) {
                            ui->wb->graph.x_range = cr;
                            ui->wb->graph.has_x = true;
                        }
                    }
                } else if (g >= 2 && g <= 7) {
                    int s = g - 2;
                    char pmsg[48], rbuf[64];
                    snprintf(pmsg, sizeof(pmsg), "Enter data range %c: ", (char)('A' + s));
                    if (prompt_line(ui, pmsg, cur_s, rbuf, sizeof(rbuf))) {
                        CellRange cr;
                        if (parse_range(ui->wb, rbuf, ui->cur.sheet, &cr)) {
                            ui->wb->graph.series[s] = cr;
                            ui->wb->graph.has_series[s] = true;
                        }
                    }
                } else if (g == 8) {
                    bool sw = ui->wb->graph.split_window;
                    memset(&ui->wb->graph, 0, sizeof(ui->wb->graph));
                    ui->wb->graph.grid_h = true;
                    ui->wb->graph.split_window = sw;
                } else if (g == 9) {
                    graph_view_fullscreen(ui->wb);
                } else if (g == 10) {
                    static const MenuItem opt[] = {
                        {"Titles", "First and Second chart titles"},
                        {"Grid",   "Toggle horizontal gridlines"},
                        {"Legend", "Set legend name for Series A"}
                    };
                    int o = run_menu(ui, opt, 3);
                    if (o == 0) {
                        prompt_line(ui, "First title: ", ui->wb->graph.title1, ui->wb->graph.title1, sizeof(ui->wb->graph.title1));
                        prompt_line(ui, "Second title: ", ui->wb->graph.title2, ui->wb->graph.title2, sizeof(ui->wb->graph.title2));
                    } else if (o == 1) {
                        ui->wb->graph.grid_h = !ui->wb->graph.grid_h;
                    } else if (o == 2) {
                        prompt_line(ui, "Legend for Series A: ", ui->wb->graph.legend[0], ui->wb->graph.legend[0], sizeof(ui->wb->graph.legend[0]));
                    }
                }
            }
            break;
        }
        case 7: { /* Data */
            static const MenuItem dm[] = {
                {"Fill", "Fill a range with a numeric sequence"},
                {"Sort", "Sort rows in a range by a key column"}
            };
            int k = run_menu(ui, dm, 2);
            if (k == 0) {
                char rbuf[64], st[32], sp[32], en[32];
                if (prompt_line(ui, "Enter fill range: ", cur_s, rbuf, sizeof(rbuf)) &&
                    prompt_line(ui, "Start: ", "1", st, sizeof(st)) &&
                    prompt_line(ui, "Step: ", "1", sp, sizeof(sp)) &&
                    prompt_line(ui, "Stop: ", "8191", en, sizeof(en))) {
                    CellRange cr;
                    if (parse_range(ui->wb, rbuf, ui->cur.sheet, &cr)) {
                        wb_push_undo(ui->wb);
                        wb_fill_range(ui->wb, cr, atof(st), atof(sp), atof(en));
                    }
                }
            } else if (k == 1) {
                char rbuf[64], kbuf[16];
                char coln[4]; col_to_name(ui->cur.col, coln, sizeof(coln));
                if (prompt_line(ui, "Data range to sort: ", cur_s, rbuf, sizeof(rbuf)) &&
                    prompt_line(ui, "Primary key column (e.g. A): ", coln, kbuf, sizeof(kbuf))) {
                    static const MenuItem ord[] = {
                        {"Ascending", "Sort A-Z / smallest to largest"},
                        {"Descending", "Sort Z-A / largest to smallest"}
                    };
                    int o = run_menu(ui, ord, 2);
                    CellRange cr;
                    int kc = name_to_col(kbuf, NULL);
                    if (o >= 0 && kc >= 0 && parse_range(ui->wb, rbuf, ui->cur.sheet, &cr)) {
                        wb_push_undo(ui->wb);
                        wb_sort_range(ui->wb, cr, kc, o == 0);
                    }
                }
            }
            break;
        }
        case 8: { /* Quit */
            static const MenuItem qm[] = {
                {"No",  "Do not end 1-2-3 session"},
                {"Yes", "End 1-2-3 session"}
            };
            if (run_menu(ui, qm, 2) == 1) {
                ui->running = false;
            }
            break;
        }
    }
}

/* ---- End + Arrow Lotus navigation ---- */

static void jump_end(UIState *ui, int dc, int dr) {
    bool cur_non = wb_get_cell(ui->wb, ui->cur) != NULL;
    int col = ui->cur.col, row = ui->cur.row;
    int step = 0;
    while (step < 8192) {
        int nc = col + dc, nr = row + dr;
        if (nc < 0 || nc >= MAX_COLS || nr < 0 || nr >= MAX_ROWS) break;
        bool next_non = wb_get_cell(ui->wb, (CellAddr){ui->cur.sheet, nc, nr}) != NULL;
        if (cur_non && !next_non && step > 0) break;
        col = nc; row = nr; step++;
        if (!cur_non && next_non) break;
        if (cur_non && !next_non) { cur_non = false; }
    }
    ui->cur.col = col;
    ui->cur.row = row;
}

/* ---- Main Event Loop ---- */

int ui_run(Workbook *wb) {
    UIState ui;
    memset(&ui, 0, sizeof(ui));
    ui.wb = wb;
    ui.mode = MODE_READY;
    ui.running = true;

    initscr();
    raw();
    noecho();
    keypad(stdscr, TRUE);
    set_escdelay(25);
    if (has_colors()) init_colors();

    while (ui.running) {
        draw_screen(&ui, NULL, NULL, 0, 0);
        int ch = getch();

        if (ui.mode == MODE_ERROR) {
            ui.mode = MODE_READY;
            ui.status_msg[0] = '\0';
            if (ch == 27) continue;
        }

        if (ui.mode == MODE_READY) {
            ui.status_msg[0] = '\0';
            if (ch == KEY_RESIZE) {
                continue;
            } else if (ch == KEY_UP || ch == KEY_DOWN || ch == KEY_LEFT || ch == KEY_RIGHT) {
                int dc = (ch == KEY_RIGHT) - (ch == KEY_LEFT);
                int dr = (ch == KEY_DOWN)  - (ch == KEY_UP);
                if (ui.end_pending) {
                    jump_end(&ui, dc, dr);
                    ui.end_pending = false;
                } else {
                    int nc = ui.cur.col + dc, nr = ui.cur.row + dr;
                    if (nc >= 0 && nc < MAX_COLS) ui.cur.col = nc;
                    if (nr >= 0 && nr < MAX_ROWS) ui.cur.row = nr;
                }
            } else if (ch == KEY_HOME) {
                ui.cur.col = 0; ui.cur.row = 0;
                ui.end_pending = false;
            } else if (ch == KEY_END) {
                ui.end_pending = !ui.end_pending;
            } else if (ch == KEY_PPAGE) {
                ui.cur.row -= 20; if (ui.cur.row < 0) ui.cur.row = 0;
            } else if (ch == KEY_NPAGE) {
                ui.cur.row += 20; if (ui.cur.row >= MAX_ROWS) ui.cur.row = MAX_ROWS - 1;
            } else if (ch == '\t') {
                ui.cur.col += 6; if (ui.cur.col >= MAX_COLS) ui.cur.col = MAX_COLS - 1;
            } else if (ch == KEY_BTAB) {
                ui.cur.col -= 6; if (ui.cur.col < 0) ui.cur.col = 0;
            } else if (ch == 14) { /* Ctrl-N: Next 3D Sheet */
                if (ui.cur.sheet + 1 < wb->sheet_count) ui.cur.sheet++;
                else if (wb->sheet_count < MAX_SHEETS) {
                    wb_insert_sheet(wb, wb->sheet_count);
                    ui.cur.sheet = wb->sheet_count - 1;
                }
            } else if (ch == 16) { /* Ctrl-P: Prev 3D Sheet */
                if (ui.cur.sheet > 0) ui.cur.sheet--;
            } else if (ch == 26 || ch == 21) { /* Ctrl-Z or Ctrl-U: Undo */
                if (wb_undo(wb)) snprintf(ui.status_msg, sizeof(ui.status_msg), "Undone.");
                else snprintf(ui.status_msg, sizeof(ui.status_msg), "Nothing to undo.");
            } else if (ch == '/') {
                handle_slash_menu(&ui);
            } else if (ch == KEY_F(1)) {
                show_help(&ui);
            } else if (ch == KEY_F(2)) {
                Cell *c = wb_get_cell(wb, ui.cur);
                snprintf(ui.edit_buf, sizeof(ui.edit_buf), "%s", c ? c->raw : "");
                ui.edit_pos = (int)strlen(ui.edit_buf);
                ui.mode = MODE_EDIT;
            } else if (ch == KEY_F(5)) {
                char gbuf[64];
                if (prompt_line(&ui, "Enter address to go to: ", "", gbuf, sizeof(gbuf))) {
                    CellRange cr;
                    if (parse_range(wb, gbuf, ui.cur.sheet, &cr)) {
                        ui.cur = cr.start;
                    } else {
                        ui.mode = MODE_ERROR;
                        snprintf(ui.status_msg, sizeof(ui.status_msg), "Invalid cell or range name: %s", gbuf);
                    }
                }
            } else if (ch == KEY_F(9)) {
                wb_recalc(wb);
                snprintf(ui.status_msg, sizeof(ui.status_msg), "Recalculated.");
            } else if (ch == KEY_F(10)) {
                graph_view_fullscreen(wb);
            } else if (ch == KEY_DC || ch == KEY_BACKSPACE || ch == 127) {
                wb_push_undo(wb);
                wb_set_input(wb, ui.cur, "");
            } else if (ch >= 32 && ch < 127) {
                /* Start entering a VALUE or LABEL directly */
                ui.edit_buf[0] = (char)ch;
                ui.edit_buf[1] = '\0';
                ui.edit_pos = 1;
                if (isdigit(ch) || ch == '+' || ch == '-' || ch == '@' || ch == '(' || ch == '.' || ch == '=') {
                    ui.mode = MODE_VALUE;
                } else {
                    ui.mode = MODE_LABEL;
                }
            }
        } else {
            /* MODE_VALUE / MODE_LABEL / MODE_EDIT */
            if (ch == 27 || ch == 3) { /* ESC or Ctrl-C cancels edit */
                ui.mode = MODE_READY;
                ui.edit_buf[0] = '\0';
            } else if (ch == '\n' || ch == '\r' || ch == KEY_ENTER ||
                       (ui.mode != MODE_EDIT && (ch == KEY_UP || ch == KEY_DOWN || ch == KEY_LEFT || ch == KEY_RIGHT))) {
                wb_push_undo(wb);
                wb_set_input(wb, ui.cur, ui.edit_buf);
                ui.mode = MODE_READY;
                ui.edit_buf[0] = '\0';
                if (ch == KEY_UP && ui.cur.row > 0) ui.cur.row--;
                else if (ch == KEY_DOWN && ui.cur.row + 1 < MAX_ROWS) ui.cur.row++;
                else if (ch == KEY_LEFT && ui.cur.col > 0) ui.cur.col--;
                else if (ch == KEY_RIGHT && ui.cur.col + 1 < MAX_COLS) ui.cur.col++;
            } else if (ch == KEY_BACKSPACE || ch == 127 || ch == 8) {
                if (ui.edit_pos > 0) {
                    memmove(ui.edit_buf + ui.edit_pos - 1, ui.edit_buf + ui.edit_pos,
                            strlen(ui.edit_buf + ui.edit_pos) + 1);
                    ui.edit_pos--;
                }
                if (ui.edit_buf[0] == '\0' && ui.mode != MODE_EDIT) ui.mode = MODE_READY;
            } else if (ch == KEY_LEFT) {
                if (ui.edit_pos > 0) ui.edit_pos--;
            } else if (ch == KEY_RIGHT) {
                if (ui.edit_pos < (int)strlen(ui.edit_buf)) ui.edit_pos++;
            } else if (ch == KEY_HOME || ch == 1) {
                ui.edit_pos = 0;
            } else if (ch == KEY_END || ch == 5) {
                ui.edit_pos = (int)strlen(ui.edit_buf);
            } else if (ch >= 32 && ch < 127) {
                size_t len = strlen(ui.edit_buf);
                if (len + 1 < sizeof(ui.edit_buf)) {
                    memmove(ui.edit_buf + ui.edit_pos + 1, ui.edit_buf + ui.edit_pos,
                            len - (size_t)ui.edit_pos + 1);
                    ui.edit_buf[ui.edit_pos++] = (char)ch;
                }
            }
        }
    }

    endwin();
    return 0;
}
