/* pixels.c: the vector parts of isp.h */
void pixels_unpack(const unsigned char *line, unsigned short *to, unsigned width);
void pixels_bin(const unsigned short *top, const unsigned short *bottom, short *r, short *g, short *b, unsigned width,
                unsigned red, int black_level);
void pixels_shade_matrix(short *const in[3], unsigned short *const linear[3], unsigned width,
                         const int *const shade[3], const int k[3], const int m[9]);
void pixels_yuv(unsigned char *const rgb[3], unsigned char *line, unsigned char *uv, unsigned width, unsigned saturation);
void pixels_blend(unsigned char *line, unsigned char *old, unsigned char *uv, unsigned char *old_uv, unsigned width,
                  int have_previous, int limit_value, int new_share, int motion_limit);
/* full resolution: one line of r, g, b from five raw lines (Malvar, He, Cutler: "High-quality linear interpolation"). l[] point at
 * pixel 0 and have two valid values on each side. red_row: this line has red (else blue); color_x: column parity of that color */
void pixels_demosaic(const unsigned short *const l[5], short *r, short *g, short *b, unsigned width, int red_row, unsigned color_x, int black_level);
/* a line between two lines, part in 1/256 */
void pixels_between(const short *a, const short *b, short *to, unsigned width, int part);
/* 8 lines of a picture turned by 90 (left: 270) degrees. in: w x h; to: lines of h pixels; column: the column of in that becomes the
 * first of the 8 lines, the others follow to the right (left: to the left) */
void pixels_turn(const unsigned char *in, unsigned w, unsigned h, unsigned char *to, unsigned pitch, unsigned column, int left);
/* a line of YUY2 from a line of NV12 */
void pixels_yuy2(const unsigned char *line, const unsigned char *uv, unsigned char *to, unsigned width);
/* the same for 4 lines of color pairs; sizes in pairs */
void pixels_turn_uv(const unsigned char *in, unsigned w, unsigned h, unsigned char *to, unsigned pitch, unsigned column, int left);
