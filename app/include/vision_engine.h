#ifndef _VISION_ENGINE_H
#define _VISION_ENGINE_H

#include <stddef.h>
#include <stdint.h>
#include <linux/errno.h>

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

#define MAX_DETECT_FACES 32

struct face_box {
	float x, y, w, h;
	float score;
	float landmarks[10];
};

struct vision_result {
	struct face_box faces[MAX_DETECT_FACES];
	int count;
};

struct vision_engine;

struct vision_engine_ops {
	int (*init)(struct vision_engine *eng, const char *model_path);
	int (*run)(struct vision_engine *eng,
		   const struct img_frame *frame,
		   const struct img_roi *crop,
		   struct vision_result *out);
	void (*cleanup)(struct vision_engine *eng);
};

struct vision_engine {
	const char *name;
	const struct vision_engine_ops *ops;
	void *priv;
};

static inline int vision_engine_init(struct vision_engine *eng,
				     const char *model_path)
{
	if (!eng || !eng->ops || !eng->ops->init)
		return -EINVAL;
	return eng->ops->init(eng, model_path);
}

static inline int vision_engine_run(struct vision_engine *eng,
				    const struct img_frame *frame,
				    const struct img_roi *crop,
				    struct vision_result *out)
{
	if (!eng || !eng->ops || !eng->ops->run)
		return -EINVAL;
	return eng->ops->run(eng, frame, crop, out);
}

static inline void vision_engine_cleanup(struct vision_engine *eng)
{
	if (eng && eng->ops && eng->ops->cleanup)
		eng->ops->cleanup(eng);
}

#endif