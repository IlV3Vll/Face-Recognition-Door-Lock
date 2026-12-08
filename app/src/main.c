#include <stdio.h>
#include <stdlib.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_ONLY_BMP
#include "stb_image.h"

#include "face_detector.h"
#include "det_yunet_ort.h"

int main(int argc, char *argv[])
{
	const char *model_path = "models/face_detection_yunet_2023mar.onnx";
	const char *img_path = (argc > 1) ? argv[1] : "images/test_face.jpg";
	uint8_t *img_data = NULL;
	int width = 0, height = 0, channels = 0;
	int ret, i;

	struct face_detector det = {
		.name = "yunet",
		.ops  = &det_yunet_ort_ops,
	};
	struct img_frame frame;
	struct detect_result res = { 0 };

	img_data = stbi_load(img_path, &width, &height, &channels, 3);
	if (!img_data) {
		fprintf(stderr, "Failed to load image '%s': %s\n",
			img_path, stbi_failure_reason());
		return 1;
	}

	ret = face_detector_init(&det, model_path);
	if (ret < 0) {
		fprintf(stderr, "face_detector_init failed: %d\n", ret);
		goto out_free_img;
	}

	frame.data   = img_data;
	frame.width  = width;
	frame.height = height;
	frame.stride = width * 3;
	frame.fmt    = IMG_FMT_RGB24;

	ret = face_detector_detect(&det, &frame, NULL, &res);
	if (ret < 0) {
		fprintf(stderr, "face_detector_detect failed: %d\n", ret);
		goto out_cleanup_det;
	}

	printf("[INFO] Detected %d face(s)\n", res.count);
	for (i = 0; i < res.count; i++) {
		const struct face_box *f = &res.faces[i];
		printf("  Face #%d: score=%.4f | box=[x=%.1f, y=%.1f, w=%.1f, h=%.1f]\n",
		       i, f->score, f->x, f->y, f->w, f->h);
	}

out_cleanup_det:
	face_detector_cleanup(&det);
out_free_img:
	stbi_image_free(img_data);

	return (ret < 0) ? 1 : 0;
}