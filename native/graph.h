#ifndef LOTUS_GRAPH_H
#define LOTUS_GRAPH_H

#include "sheet.h"
#include <ncurses.h>

/* Render the workbook's configured graph into an ncurses region using native ARM64 ttydraw */
void graph_draw_ncurses(Workbook *wb, WINDOW *win, int top, int left, int height, int width);

/* Render graph into an ASCII text buffer (useful for testing / export) */
void graph_render_ascii(Workbook *wb, int width, int height, char *out, size_t out_sz);

/* Fullscreen interactive /Graph View (returns on any key) */
void graph_view_fullscreen(Workbook *wb);

#endif
