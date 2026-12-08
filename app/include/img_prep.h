#ifndef _IMG_PREP_H
#define _IMG_PREP_H

#include "img_types.h"

int img_crop_resize_nchw_bgr(const struct img_frame *frame,
			     const struct img_roi *crop,
			     float *dst, int dst_w, int dst_h);

int img_align_face_112_nchw_bgr(const struct img_frame *frame,
				const float landmarks[10],
				float *dst);
				
#endif