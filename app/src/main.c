#include <stdio.h>
#include <stdlib.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_ONLY_BMP
#include "stb_image.h"

#include "vision_engine.h"
#include "ve_yunet_ort.h"

int main(int argc, char *argv[])
{
	const char *model_path = "models/face_detection_yunet_2023mar.onnx";
	const char *img_path = (argc > 1) ? argv[1] : "images/test_face.jpg";
	uint8_t *img_data = NULL;
	int width = 0, height = 0, channels = 0;
	int ret, i;

	struct vision_engine ve = {
		.name = "yunet",
		.ops  = &ve_yunet_ort_ops,
	};
	struct img_frame frame;
	struct vision_result res = { 0 };

	/* 1. 이미지 파일 로드 */
	img_data = stbi_load(img_path, &width, &height, &channels, 3);
	if (!img_data) {
		fprintf(stderr, "Failed to load image '%s': %s\n",
			img_path, stbi_failure_reason());
		return 1;
	}
	printf("[INFO] Loaded image: %s (%dx%d, orig_ch=%d)\n",
	       img_path, width, height, channels);

	/* 2. 비전 엔진 초기화 */
	ret = vision_engine_init(&ve, model_path);
	if (ret < 0) {
		fprintf(stderr, "vision_engine_init failed: %d\n", ret);
		goto out_free_img;
	}

	/* 3. 프레임 구성 및 얼굴 검출 실행 */
	frame.data   = img_data;
	frame.width  = width;
	frame.height = height;
	frame.stride = width * 3;
	frame.fmt    = IMG_FMT_RGB24;

	ret = vision_engine_run(&ve, &frame, NULL, &res);
	if (ret < 0) {
		fprintf(stderr, "vision_engine_run failed: %d\n", ret);
		goto out_cleanup_ve;
	}

	/* 4. 검출 결과 출력 */
	printf("[INFO] Detected %d face(s)\n", res.count);
	for (i = 0; i < res.count; i++) {
		const struct face_box *f = &res.faces[i];
		printf("  Face #%d: score=%.4f | box=[x=%.1f, y=%.1f, w=%.1f, h=%.1f]\n",
		       i, f->score, f->x, f->y, f->w, f->h);
		printf("           landmarks: R_eye(%.1f,%.1f) L_eye(%.1f,%.1f) "
		       "Nose(%.1f,%.1f) R_mouth(%.1f,%.1f) L_mouth(%.1f,%.1f)\n",
		       f->landmarks[0], f->landmarks[1],
		       f->landmarks[2], f->landmarks[3],
		       f->landmarks[4], f->landmarks[5],
		       f->landmarks[6], f->landmarks[7],
		       f->landmarks[8], f->landmarks[9]);
	}

out_cleanup_ve:
	vision_engine_cleanup(&ve);
out_free_img:
	stbi_image_free(img_data);

	return (ret < 0) ? 1 : 0;
}