#ifndef _IMG_PREP_H
#define _IMG_PREP_H

#include "vision_engine.h"

int img_crop_resize_nchw_bgr(const struct img_frame *frame,
			     const struct img_roi *crop,
			     float *dst, int dst_w, int dst_h);

#endif