#ifndef _IMG_TYPES_H
#define _IMG_TYPES_H

#include <stdint.h>

enum img_pixel_fmt {
	IMG_FMT_BGR24 = 0,
	IMG_FMT_RGB24 = 1,
};

struct img_frame {
	const uint8_t *data;
	int width;
	int height;
	int stride;
	enum img_pixel_fmt fmt;
};

struct img_roi {
	int x;
	int y;
	int w;
	int h;
};

struct face_box {
	float x, y, w, h;
	float score;
	float landmarks[10];
};

#endif