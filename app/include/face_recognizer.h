#ifndef _FACE_RECOGNIZER_H
#define _FACE_RECOGNIZER_H

#include <errno.h>
#include <math.h>
#include "img_types.h"

#define MAX_EMBEDDING_DIM 512

struct face_embedding {
	float vec[MAX_EMBEDDING_DIM];
	int dim;
};

struct face_recognizer;

struct face_recognizer_ops {
	int (*init)(struct face_recognizer *rec, const char *model_path);
	int (*extract)(struct face_recognizer *rec,
		       const struct img_frame *frame,
		       const struct face_box *face,
		       struct face_embedding *out);
	void (*cleanup)(struct face_recognizer *rec);
};

struct face_recognizer {
	const char *name;
	const struct face_recognizer_ops *ops;
	void *priv;
};

static inline int face_recognizer_init(struct face_recognizer *rec,
				       const char *model_path)
{
	if (!rec || !rec->ops || !rec->ops->init)
		return -EINVAL;
	return rec->ops->init(rec, model_path);
}

static inline int face_recognizer_extract(struct face_recognizer *rec,
					  const struct img_frame *frame,
					  const struct face_box *face,
					  struct face_embedding *out)
{
	if (!rec || !rec->ops || !rec->ops->extract)
		return -EINVAL;
	return rec->ops->extract(rec, frame, face, out);
}

static inline void face_recognizer_cleanup(struct face_recognizer *rec)
{
	if (rec && rec->ops && rec->ops->cleanup)
		rec->ops->cleanup(rec);
}

static inline float face_embedding_cosine_sim(const struct face_embedding *a,
					      const struct face_embedding *b)
{
	double dot = 0.0, norm_a = 0.0, norm_b = 0.0;
	int i;

	if (!a || !b || a->dim <= 0 || a->dim != b->dim)
		return -2.0f;

	for (i = 0; i < a->dim; i++) {
		dot    += (double)a->vec[i] * (double)b->vec[i];
		norm_a += (double)a->vec[i] * (double)a->vec[i];
		norm_b += (double)b->vec[i] * (double)b->vec[i];
	}

	if (norm_a <= 1e-12 || norm_b <= 1e-12)
		return 0.0f;

	return (float)(dot / (sqrt(norm_a) * sqrt(norm_b)));
}

#endif /* _FACE_RECOGNIZER_H */