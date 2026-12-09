#ifndef _FACE_DETECTOR_H
#define _FACE_DETECTOR_H

#include <errno.h>
#include "img_types.h"

#define MAX_DETECT_FACES 32

struct detect_result {
	struct face_box faces[MAX_DETECT_FACES];
	int count;
};

struct face_detector;

struct face_detector_ops {
	int (*init)(struct face_detector *det, const char *model_path);
	int (*detect)(struct face_detector *det,
		      const struct img_frame *frame,
		      const struct img_roi *crop,
		      struct detect_result *out);
	void (*cleanup)(struct face_detector *det);
};

struct face_detector {
	const char *name;
	const struct face_detector_ops *ops;
	void *priv;
};

static inline int face_detector_init(struct face_detector *det,
				     const char *model_path)
{
	if (!det || !det->ops || !det->ops->init)
		return -EINVAL;
	return det->ops->init(det, model_path);
}

static inline int face_detector_detect(struct face_detector *det,
				       const struct img_frame *frame,
				       const struct img_roi *crop,
				       struct detect_result *out)
{
	if (!det || !det->ops || !det->ops->detect)
		return -EINVAL;
	return det->ops->detect(det, frame, crop, out);
}

static inline void face_detector_cleanup(struct face_detector *det)
{
	if (det && det->ops && det->ops->cleanup)
		det->ops->cleanup(det);
}

#endif /* _FACE_DETECTOR_H */