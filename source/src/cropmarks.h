#ifndef _cropmarks_h_
#define _cropmarks_h_
/**
 * @brief Set custom movie cropmarks in LiveView
 *
 * @param x X coordinate
 * @param y Y coordinate
 * @param w Width
 * @param h Height
 * @addtogroup cropmarks
 */
void set_movie_cropmarks(int x, int y, int w, int h);
/**
 * @brief Reset LiveView movie cropmarks
 */
void reset_movie_cropmarks();

void crop_set_dirty(int redraw_timeout);

/* XPan-style LiveView letterbox: returns 1 and sets ratio num/den when the
 * active bitmap cropmark is a ratio-named horizontal/vertical crop. */
int cropmark_lv_ratio(uint32_t *num, uint32_t *den);

#endif
