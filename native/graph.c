#include "graph.h"
#include "ttydraw.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_PTS 256

/* Color pair IDs initialized by ui.c */
enum {
    G_PAIR_GREEN   = 10,
    G_PAIR_CYAN    = 11,
    G_PAIR_YELLOW  = 12,
    G_PAIR_MAGENTA = 13,
    G_PAIR_RED     = 14,
    G_PAIR_WHITE   = 15,
    G_PAIR_GRAY    = 16
};

typedef struct {
    double vals[6][MAX_PTS];
    int counts[6];
    char xlabels[MAX_PTS][32];
    double xnums[MAX_PTS];
    int xcount;
    int max_pts;
    int active_series;
} GraphData;

static void collect_range_nums(Workbook *wb, CellRange r, double *out, int *cnt) {
    normalize_range(&r);
    int n = 0;
    for (int s = r.start.sheet; s <= r.end.sheet && n < MAX_PTS; s++) {
        for (int c = r.start.col; c <= r.end.col && n < MAX_PTS; c++) {
            for (int row = r.start.row; row <= r.end.row && n < MAX_PTS; row++) {
                Cell *cell = wb_get_cell(wb, (CellAddr){s, c, row});
                double v = 0.0;
                if (cell && cell->val.type == VAL_NUM) v = cell->val.num;
                out[n++] = v;
            }
        }
    }
    *cnt = n;
}

static void collect_x_range(Workbook *wb, CellRange r, GraphData *gd) {
    normalize_range(&r);
    int n = 0;
    for (int s = r.start.sheet; s <= r.end.sheet && n < MAX_PTS; s++) {
        for (int c = r.start.col; c <= r.end.col && n < MAX_PTS; c++) {
            for (int row = r.start.row; row <= r.end.row && n < MAX_PTS; row++) {
                Cell *cell = wb_get_cell(wb, (CellAddr){s, c, row});
                if (!cell) {
                    snprintf(gd->xlabels[n], 32, "%d", n + 1);
                    gd->xnums[n] = (double)(n + 1);
                } else if (cell->val.type == VAL_STR) {
                    snprintf(gd->xlabels[n], 32, "%s", cell->val.str);
                    gd->xnums[n] = (double)(n + 1);
                } else if (cell->val.type == VAL_NUM) {
                    snprintf(gd->xlabels[n], 32, "%.6g", cell->val.num);
                    gd->xnums[n] = cell->val.num;
                } else {
                    snprintf(gd->xlabels[n], 32, "%d", n + 1);
                    gd->xnums[n] = (double)(n + 1);
                }
                n++;
            }
        }
    }
    gd->xcount = n;
}

static void gather_graph_data(Workbook *wb, GraphData *gd) {
    memset(gd, 0, sizeof(*gd));
    wb_recalc(wb);
    if (wb->graph.has_x) {
        collect_x_range(wb, wb->graph.x_range, gd);
    }
    for (int s = 0; s < 6; s++) {
        if (wb->graph.has_series[s]) {
            collect_range_nums(wb, wb->graph.series[s], gd->vals[s], &gd->counts[s]);
            if (gd->counts[s] > gd->max_pts) gd->max_pts = gd->counts[s];
            if (gd->counts[s] > 0) gd->active_series++;
        }
    }
}

/* Draw directly to ncurses stdscr via native ARM64 libttydraw.a */
void graph_draw_ncurses(Workbook *wb, WINDOW *win, int top, int left, int height, int width) {
    (void)win;
    if (height < 8 || width < 20) return;

    int term_rows, term_cols;
    getmaxyx(stdscr, term_rows, term_cols);
    caca_canvas_t *cv = caca_create_canvas(term_cols, term_rows);
    if (!cv) return;

    /* Clear panel background & draw outer frame using ttydraw */
    caca_set_attr(cv, G_PAIR_GRAY);
    caca_fill_box(cv, left, top, width, height, ' ');
    caca_set_attr(cv, G_PAIR_CYAN);
    caca_draw_box(cv, left, top, width, height, '+');
    /* Clean ASCII border lines */
    caca_draw_line(cv, left + 1, top, left + width - 2, top, '-');
    caca_draw_line(cv, left + 1, top + height - 1, left + width - 2, top + height - 1, '-');
    caca_draw_line(cv, left, top + 1, left, top + height - 2, '|');
    caca_draw_line(cv, left + width - 1, top + 1, left + width - 1, top + height - 2, '|');

    GraphData gd;
    gather_graph_data(wb, &gd);

    /* Titles */
    const char *t1 = wb->graph.title1[0] ? wb->graph.title1 : "Lotus 1-2-3 Graph (ttydraw ARM64)";
    caca_set_attr(cv, G_PAIR_WHITE);
    int t1x = left + (width - (int)strlen(t1)) / 2;
    if (t1x < left + 2) t1x = left + 2;
    caca_put_str(cv, t1x, top + 1, t1);
    if (wb->graph.title2[0]) {
        int t2x = left + (width - (int)strlen(wb->graph.title2)) / 2;
        if (t2x < left + 2) t2x = left + 2;
        caca_set_attr(cv, G_PAIR_GRAY);
        caca_put_str(cv, t2x, top + 2, wb->graph.title2);
    }

    if (gd.active_series == 0 || gd.max_pts == 0) {
        const char *msg = "No graph ranges set (/Graph A..F)";
        int mx = left + (width - (int)strlen(msg)) / 2;
        if (mx < left + 2) mx = left + 2;
        caca_set_attr(cv, G_PAIR_YELLOW);
        caca_put_str(cv, mx, top + height / 2, msg);
        caca_free_canvas(cv);
        return;
    }

    static const uint32_t ser_pairs[6] = {
        G_PAIR_GREEN, G_PAIR_CYAN, G_PAIR_YELLOW,
        G_PAIR_MAGENTA, G_PAIR_RED, G_PAIR_WHITE
    };
    static const char ser_marks[6] = { '*', '+', 'o', '#', 'x', '@' };

    int plot_left = left + 10;
    int plot_right = left + width - 3;
    int plot_top = top + (wb->graph.title2[0] ? 4 : 3);
    int plot_bottom = top + height - 4;
    int plot_w = plot_right - plot_left;
    int plot_h = plot_bottom - plot_top;
    if (plot_w < 8 || plot_h < 4) {
        caca_free_canvas(cv);
        return;
    }

    if (wb->graph.type == GRAPH_PIE) {
        int sidx = 0;
        for (int s = 0; s < 6; s++) if (gd.counts[s] > 0) { sidx = s; break; }
        double total = 0.0;
        for (int i = 0; i < gd.counts[sidx]; i++) total += fabs(gd.vals[sidx][i]);
        if (total <= 0.0) total = 1.0;

        int cx = plot_left + plot_w / 3;
        int cy = plot_top + plot_h / 2;
        int ry = (plot_h / 2) - 1;
        int rx = ry * 2;
        if (rx > plot_w / 3) { rx = plot_w / 3; ry = rx / 2; }
        if (ry < 2) ry = 2;
        if (rx < 4) rx = 4;

        caca_set_attr(cv, G_PAIR_WHITE);
        caca_draw_ellipse(cv, cx, cy, rx, ry, 'o');

        double angle = 0.0;
        int leg_x = cx + rx + 4;
        for (int i = 0; i < gd.counts[sidx]; i++) {
            double frac = fabs(gd.vals[sidx][i]) / total;
            double next_a = angle + frac * 2.0 * M_PI;
            caca_set_attr(cv, ser_pairs[i % 6]);
            int ex = cx + (int)lround(cos(next_a) * rx);
            int ey = cy + (int)lround(sin(next_a) * ry);
            caca_draw_line(cv, cx, cy, ex, ey, ser_marks[i % 6]);

            double mid_a = (angle + next_a) * 0.5;
            int mx = cx + (int)lround(cos(mid_a) * rx * 0.6);
            int my = cy + (int)lround(sin(mid_a) * ry * 0.6);
            char lbl[16];
            snprintf(lbl, sizeof(lbl), "%.0f%%", frac * 100.0);
            caca_put_str(cv, mx - 1, my, lbl);

            if (leg_x + 12 < left + width && plot_top + i < plot_bottom) {
                char entry[48];
                const char *xn = (i < gd.xcount) ? gd.xlabels[i] : "";
                snprintf(entry, sizeof(entry), "%c %-10.10s %5.1f%%",
                         ser_marks[i % 6], xn[0] ? xn : "Slice", frac * 100.0);
                caca_put_str(cv, leg_x, plot_top + i, entry);
            }
            angle = next_a;
        }
        caca_free_canvas(cv);
        return;
    }

    /* Compute Y bounds */
    double ymin = 1e300, ymax = -1e300;
    if (wb->graph.type == GRAPH_STACK_BAR) {
        ymin = 0.0;
        for (int i = 0; i < gd.max_pts; i++) {
            double sum = 0.0;
            for (int s = 0; s < 6; s++) if (i < gd.counts[s] && gd.vals[s][i] > 0) sum += gd.vals[s][i];
            if (sum > ymax) ymax = sum;
        }
    } else {
        for (int s = 0; s < 6; s++) {
            for (int i = 0; i < gd.counts[s]; i++) {
                if (gd.vals[s][i] < ymin) ymin = gd.vals[s][i];
                if (gd.vals[s][i] > ymax) ymax = gd.vals[s][i];
            }
        }
        if (wb->graph.type == GRAPH_BAR && ymin > 0) ymin = 0.0;
    }
    if (ymax <= ymin) ymax = ymin + 1.0;
    double pad = (ymax - ymin) * 0.08;
    ymax += pad;
    if (ymin < 0) ymin -= pad;

    /* Gridlines & Axes */
    caca_set_attr(cv, G_PAIR_GRAY);
    if (wb->graph.grid_h) {
        for (int g = 1; g <= 3; g++) {
            int gy = plot_top + (plot_h * g) / 4;
            for (int x = plot_left + 1; x < plot_right; x += 2) {
                caca_put_char(cv, x, gy, '.');
            }
        }
    }
    caca_draw_line(cv, plot_left, plot_top, plot_left, plot_bottom, '|');
    caca_draw_line(cv, plot_left, plot_bottom, plot_right, plot_bottom, '-');
    caca_put_char(cv, plot_left, plot_bottom, '+');

    /* Y-axis ticks */
    for (int t = 0; t <= 4; t++) {
        int ty = plot_bottom - (plot_h * t) / 4;
        double tv = ymin + (ymax - ymin) * ((double)t / 4.0);
        char buf[16];
        snprintf(buf, sizeof(buf), "%8.4g", tv);
        caca_put_str(cv, left + 1, ty, buf);
    }

    /* X-axis ticks */
    int step = gd.max_pts > 8 ? (gd.max_pts / 6) : 1;
    if (step < 1) step = 1;
    for (int i = 0; i < gd.max_pts; i += step) {
        int x = (gd.max_pts == 1)
                    ? plot_left + plot_w / 2
                    : plot_left + 1 + (int)((double)i * (plot_w - 2) / (double)(gd.max_pts - 1));
        char xl[12];
        if (i < gd.xcount) snprintf(xl, sizeof(xl), "%.7s", gd.xlabels[i]);
        else snprintf(xl, sizeof(xl), "%d", i + 1);
        if (x + (int)strlen(xl) < left + width - 1) {
            caca_put_str(cv, x, plot_bottom + 1, xl);
        }
    }

    /* Plot series */
    if (wb->graph.type == GRAPH_BAR) {
        int group_w = plot_w / (gd.max_pts > 0 ? gd.max_pts : 1);
        int bar_w = group_w / (gd.active_series + 1);
        if (bar_w < 1) bar_w = 1;
        int yzero = plot_bottom - (int)lround((0.0 - ymin) / (ymax - ymin) * plot_h);
        if (yzero > plot_bottom) yzero = plot_bottom;
        if (yzero < plot_top) yzero = plot_top;

        int slot = 0;
        for (int s = 0; s < 6; s++) {
            if (gd.counts[s] == 0) continue;
            caca_set_attr(cv, ser_pairs[s]);
            for (int i = 0; i < gd.counts[s]; i++) {
                int bx = plot_left + 1 + i * group_w + slot * bar_w;
                int by = plot_bottom - (int)lround((gd.vals[s][i] - ymin) / (ymax - ymin) * plot_h);
                if (by < plot_top) by = plot_top;
                if (by > plot_bottom) by = plot_bottom;
                int ty = by < yzero ? by : yzero;
                int h = abs(yzero - by);
                if (h < 1 && fabs(gd.vals[s][i]) > 1e-12) h = 1;
                if (h > 0 && bx < plot_right) {
                    int bw = (bx + bar_w > plot_right) ? (plot_right - bx) : bar_w;
                    caca_fill_box(cv, bx, ty, bw, h, '#');
                }
            }
            slot++;
        }
    } else if (wb->graph.type == GRAPH_STACK_BAR) {
        int group_w = plot_w / (gd.max_pts > 0 ? gd.max_pts : 1);
        int bar_w = group_w > 2 ? group_w - 1 : 1;
        for (int i = 0; i < gd.max_pts; i++) {
            double acc = 0.0;
            int bx = plot_left + 1 + i * group_w;
            for (int s = 0; s < 6; s++) {
                if (i >= gd.counts[s] || gd.vals[s][i] <= 0) continue;
                int y0 = plot_bottom - (int)lround((acc - ymin) / (ymax - ymin) * plot_h);
                acc += gd.vals[s][i];
                int y1 = plot_bottom - (int)lround((acc - ymin) / (ymax - ymin) * plot_h);
                if (y1 < plot_top) y1 = plot_top;
                int h = y0 - y1;
                if (h > 0 && bx < plot_right) {
                    caca_set_attr(cv, ser_pairs[s]);
                    caca_fill_box(cv, bx, y1, bar_w, h, ser_marks[s]);
                }
            }
        }
    } else {
        double xmin = 1e300, xmax = -1e300;
        if (wb->graph.type == GRAPH_XY && gd.xcount > 0) {
            for (int i = 0; i < gd.xcount; i++) {
                if (gd.xnums[i] < xmin) xmin = gd.xnums[i];
                if (gd.xnums[i] > xmax) xmax = gd.xnums[i];
            }
            if (xmax <= xmin) xmax = xmin + 1.0;
        }
        for (int s = 0; s < 6; s++) {
            if (gd.counts[s] == 0) continue;
            caca_set_attr(cv, ser_pairs[s]);
            int prev_x = -1, prev_y = -1;
            for (int i = 0; i < gd.counts[s]; i++) {
                int px;
                if (wb->graph.type == GRAPH_XY && i < gd.xcount) {
                    px = plot_left + 1 + (int)lround((gd.xnums[i] - xmin) / (xmax - xmin) * (plot_w - 2));
                } else if (gd.counts[s] == 1) {
                    px = plot_left + plot_w / 2;
                } else {
                    px = plot_left + 1 + (int)lround((double)i * (plot_w - 2) / (double)(gd.counts[s] - 1));
                }
                int py = plot_bottom - (int)lround((gd.vals[s][i] - ymin) / (ymax - ymin) * plot_h);
                if (py < plot_top) py = plot_top;
                if (py > plot_bottom) py = plot_bottom;
                if (prev_x >= 0 && wb->graph.type == GRAPH_LINE) {
                    caca_draw_line(cv, prev_x, prev_y, px, py, '.');
                }
                caca_put_char(cv, px, py, (uint32_t)ser_marks[s]);
                prev_x = px; prev_y = py;
            }
        }
    }

    /* Legend */
    int lx = left + 2;
    for (int s = 0; s < 6; s++) {
        if (gd.counts[s] == 0) continue;
        char item[48];
        if (wb->graph.legend[s][0]) snprintf(item, sizeof(item), "%c %s  ", ser_marks[s], wb->graph.legend[s]);
        else snprintf(item, sizeof(item), "%c Series %c  ", ser_marks[s], (char)('A' + s));
        if (lx + (int)strlen(item) < left + width - 1) {
            caca_set_attr(cv, ser_pairs[s]);
            caca_put_str(cv, lx, top + height - 2, item);
            lx += (int)strlen(item);
        }
    }

    caca_free_canvas(cv);
}

/* Headless ASCII renderer for unit testing / text export */
void graph_render_ascii(Workbook *wb, int width, int height, char *out, size_t out_sz) {
    if (!out || out_sz == 0) return;
    if (width < 20) width = 20;
    if (height < 8) height = 8;

    char *grid = malloc((size_t)(width * height));
    if (!grid) { out[0] = '\0'; return; }
    memset(grid, ' ', (size_t)(width * height));

    #define PUT(x, y, ch) do { int _x=(x), _y=(y); if (_x>=0 && _x<width && _y>=0 && _y<height) grid[_y*width+_x]=(ch); } while(0)
    #define PUTS(x, y, s) do { const char *_s=(s); for (int _i=0; _s[_i]; _i++) PUT((x)+_i, (y), _s[_i]); } while(0)

    for (int x = 0; x < width; x++) { PUT(x, 0, '-'); PUT(x, height - 1, '-'); }
    for (int y = 0; y < height; y++) { PUT(0, y, '|'); PUT(width - 1, y, '|'); }
    PUT(0, 0, '+'); PUT(width - 1, 0, '+'); PUT(0, height - 1, '+'); PUT(width - 1, height - 1, '+');

    const char *t1 = wb->graph.title1[0] ? wb->graph.title1 : "Lotus 1-2-3 Graph";
    PUTS((width - (int)strlen(t1)) / 2, 1, t1);

    GraphData gd;
    gather_graph_data(wb, &gd);
    if (gd.active_series > 0 && gd.max_pts > 0) {
        int pl = 8, pr = width - 2, pt = 3, pb = height - 3;
        int pw = pr - pl, ph = pb - pt;
        if (wb->graph.type == GRAPH_PIE) {
            double total = 0.0;
            for (int i = 0; i < gd.counts[0]; i++) total += fabs(gd.vals[0][i]);
            if (total <= 0) total = 1.0;
            for (int i = 0; i < gd.counts[0] && pt + i < pb; i++) {
                char row[48];
                snprintf(row, sizeof(row), "%-8.8s %5.1f%%",
                         i < gd.xcount ? gd.xlabels[i] : "Slice",
                         fabs(gd.vals[0][i]) / total * 100.0);
                PUTS(pl, pt + i, row);
            }
        } else {
            double ymax = 1e-9;
            for (int s = 0; s < 6; s++)
                for (int i = 0; i < gd.counts[s]; i++)
                    if (gd.vals[s][i] > ymax) ymax = gd.vals[s][i];
            for (int y = pt; y <= pb; y++) PUT(pl, y, '|');
            for (int x = pl; x <= pr; x++) PUT(x, pb, '-');
            PUT(pl, pb, '+');
            int gw = pw / (gd.max_pts > 0 ? gd.max_pts : 1);
            if (gw < 1) gw = 1;
            for (int i = 0; i < gd.counts[0]; i++) {
                int bx = pl + 1 + i * gw;
                int bh = (int)lround(gd.vals[0][i] / ymax * ph);
                for (int y = pb - bh; y < pb; y++) PUT(bx, y, '#');
            }
        }
    }

    #undef PUT
    #undef PUTS

    size_t pos = 0;
    for (int y = 0; y < height && pos + 2 < out_sz; y++) {
        for (int x = 0; x < width && pos + 2 < out_sz; x++) {
            out[pos++] = grid[y * width + x];
        }
        out[pos++] = '\n';
    }
    out[pos] = '\0';
    free(grid);
}

void graph_view_fullscreen(Workbook *wb) {
    int rows, cols;
    getmaxyx(stdscr, rows, cols);
    clear();
    graph_draw_ncurses(wb, stdscr, 0, 0, rows - 1, cols);
    attron(A_REVERSE);
    mvprintw(rows - 1, 0, "%-*s", cols, " Lotus 1-2-3 Graph View (ttydraw ARM64) - Press any key to return to worksheet ");
    attroff(A_REVERSE);
    refresh();
    getch();
}
