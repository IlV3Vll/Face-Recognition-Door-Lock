#define _POSIX_C_SOURCE 200809L

#include "face_system.h"

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <sys/stat.h>

#define CAPTURE_DIR "captures"

#include "face_detector.h"
#include "det_yunet_ort.h"
#include "face_recognizer.h"
#include "rec_sface_ort.h"

/* 카메라 및 얼굴인식 설정 */
#define DEV_CAMERA          "/dev/ov7670"
#define CAM_WIDTH           320
#define CAM_HEIGHT          240
#define CAM_RGB565_SIZE     (CAM_WIDTH * CAM_HEIGHT * 2)
#define CAM_RGB24_SIZE      (CAM_WIDTH * CAM_HEIGHT * 3)
#define CAM_WARMUP_FRAMES   1       /* 노출 안정화용 버림 프레임 수 */

#define FACE_DB_PATH        "faces.db"
#define SFACE_COSINE_THRESH 0.363f

/* 색상이 이상하게 나올 경우 1로 변경 (리틀엔디안 RGB565) */
#define RGB565_LITTLE_ENDIAN 0

static int g_cam_fd = -1;
static bool g_initialized = false;

static struct face_detector g_det = {
    .name = "yunet",
    .ops  = &det_yunet_ort_ops,
};

static struct face_recognizer g_rec = {
    .name = "sface",
    .ops  = &rec_sface_ort_ops,
};

static uint8_t g_rgb565_buf[CAM_RGB565_SIZE];
static uint8_t g_rgb24_buf[CAM_RGB24_SIZE];

/* RGB565 (2B/pixel) -> RGB24 (3B/pixel) 변환 */
static void rgb565_to_rgb24(const uint8_t *src, uint8_t *dst, int pixel_count)
{
    for (int i = 0; i < pixel_count; i++) {
        uint16_t p;
#if RGB565_LITTLE_ENDIAN
        p = ((uint16_t)src[i * 2 + 1] << 8) | src[i * 2];
#else
        p = ((uint16_t)src[i * 2] << 8) | src[i * 2 + 1];
#endif
        uint8_t r5 = (p >> 11) & 0x1F;
        uint8_t g6 = (p >> 5)  & 0x3F;
        uint8_t b5 =  p        & 0x1F;

        dst[i * 3 + 0] = (r5 << 3) | (r5 >> 2);
        dst[i * 3 + 1] = (g6 << 2) | (g6 >> 4);
        dst[i * 3 + 2] = (b5 << 3) | (b5 >> 2);
    }
}

/* 디버깅용 RGB24 -> BMP 파일 저장 (외부 라이브러리 불필요) */
static void save_debug_bmp(const char *path, const uint8_t *rgb24, int w, int h)
{
    FILE *fp = fopen(path, "wb");
    if (!fp) {
        perror("[face] debug bmp open failed");
        return;
    }

    int row_stride = (w * 3 + 3) & ~3;
    uint32_t img_size = (uint32_t)(row_stride * h);
    uint32_t file_size = 54 + img_size;

    uint8_t header[54] = {
        'B', 'M',
        file_size & 0xFF, (file_size >> 8) & 0xFF,
        (file_size >> 16) & 0xFF, (file_size >> 24) & 0xFF,
        0, 0, 0, 0,
        54, 0, 0, 0,
        40, 0, 0, 0,
        w & 0xFF, (w >> 8) & 0xFF, (w >> 16) & 0xFF, (w >> 24) & 0xFF,
        h & 0xFF, (h >> 8) & 0xFF, (h >> 16) & 0xFF, (h >> 24) & 0xFF,
        1, 0,
        24, 0,
        0, 0, 0, 0,
        img_size & 0xFF, (img_size >> 8) & 0xFF,
        (img_size >> 16) & 0xFF, (img_size >> 24) & 0xFF,
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
    };

    fwrite(header, 1, sizeof(header), fp);

    uint8_t row[CAM_WIDTH * 3 + 3] = {0};
    for (int y = h - 1; y >= 0; y--) {
        const uint8_t *src = rgb24 + y * w * 3;
        for (int x = 0; x < w; x++) {
            row[x * 3 + 0] = src[x * 3 + 2]; /* B */
            row[x * 3 + 1] = src[x * 3 + 1]; /* G */
            row[x * 3 + 2] = src[x * 3 + 0]; /* R */
        }
        fwrite(row, 1, (size_t)row_stride, fp);
    }

    fclose(fp);
    printf("[face] Debug image saved to %s\n", path);
}

/* 카메라에서 1프레임 캡처 후 얼굴 검출 + 임베딩 추출 */
static face_status_t capture_and_extract(struct face_embedding *out_emb)
{
    struct img_frame frame;
    struct detect_result det_res = { 0 };
    ssize_t n;
    int ret;

    if (!g_initialized || g_cam_fd < 0)
        return FACE_ERR_SYS;

    /* 워밍업 프레임 버리기 + 실제 프레임 1장 읽기 */
    for (int i = 0; i <= CAM_WARMUP_FRAMES; i++) {
        do {
            n = read(g_cam_fd, g_rgb565_buf, CAM_RGB565_SIZE);
        } while (n < 0 && errno == EINTR);

        if (n != CAM_RGB565_SIZE) {
            perror("[face] camera read failed");
            return FACE_ERR_CAM;
        }
    }

    rgb565_to_rgb24(g_rgb565_buf, g_rgb24_buf, CAM_WIDTH * CAM_HEIGHT);

    
    /* 추가: 실제 촬영 이미지 저장 */
    if (mkdir(CAPTURE_DIR, 0755) < 0 && errno != EEXIST) {
        perror("[face] mkdir failed");
    } else {
        char bmp_path[128];
        time_t now = time(NULL);
        struct tm tm_now;

        localtime_r(&now, &tm_now);
        strftime(bmp_path, sizeof(bmp_path),
                 CAPTURE_DIR "/capture_%Y%m%d_%H%M%S.bmp", &tm_now);

        save_debug_bmp(bmp_path, g_rgb24_buf, CAM_WIDTH, CAM_HEIGHT);
    }
       
    frame.data   = g_rgb24_buf;
    frame.width  = CAM_WIDTH;
    frame.height = CAM_HEIGHT;
    frame.stride = CAM_WIDTH * 3;
    frame.fmt    = IMG_FMT_RGB24;

    ret = face_detector_detect(&g_det, &frame, NULL, &det_res);
    if (ret < 0 || det_res.count <= 0) {
        fprintf(stderr, "[face] No face detected (ret=%d, count=%d)\n",
                ret, det_res.count);
        return FACE_ERR_NO_FACE;
    }

    printf("[face] Detected face (score=%.4f)\n", det_res.faces[0].score);

    ret = face_recognizer_extract(&g_rec, &frame, &det_res.faces[0], out_emb);
    if (ret < 0) {
        fprintf(stderr, "[face] Embedding extraction failed (%d)\n", ret);
        return FACE_ERR_SYS;
    }

    return FACE_OK;
}

int face_system_init(const char *det_model_path, const char *rec_model_path)
{
    g_cam_fd = open(DEV_CAMERA, O_RDONLY);
    if (g_cam_fd < 0) {
        perror("[face] Failed to open " DEV_CAMERA);
        return -1;
    }

    if (face_detector_init(&g_det, det_model_path) < 0) {
        fprintf(stderr, "[face] Failed to init detector: %s\n", det_model_path);
        close(g_cam_fd);
        g_cam_fd = -1;
        return -1;
    }

    if (face_recognizer_init(&g_rec, rec_model_path) < 0) {
        fprintf(stderr, "[face] Failed to init recognizer: %s\n", rec_model_path);
        face_detector_cleanup(&g_det);
        close(g_cam_fd);
        g_cam_fd = -1;
        return -1;
    }

    g_initialized = true;
    printf("[face] System initialized.\n");
    return 0;
}

face_status_t save_face(void)
{
    struct face_embedding emb = { 0 };
    face_status_t st = capture_and_extract(&emb);
    if (st != FACE_OK)
        return st;

    FILE *fp = fopen(FACE_DB_PATH, "ab");
    if (!fp) {
        perror("[face] Failed to open " FACE_DB_PATH);
        return FACE_ERR_SYS;
    }

    size_t written = fwrite(&emb, sizeof(emb), 1, fp);
    fclose(fp);

    if (written != 1) {
        fprintf(stderr, "[face] Failed to write embedding\n");
        return FACE_ERR_SYS;
    }

    printf("[face] Face embedding saved to %s\n", FACE_DB_PATH);
    return FACE_OK;
}

face_status_t compare_face(float *out_best_sim)
{
    struct face_embedding probe = { 0 };
    struct face_embedding saved = { 0 };

    /* 저장된 얼굴 DB 존재 여부 먼저 확인 */
    FILE *fp = fopen(FACE_DB_PATH, "rb");
    if (!fp)
        return FACE_ERR_NO_DB;

    /* DB가 비어 있는지 확인 */
    fseek(fp, 0, SEEK_END);
    long fsize = ftell(fp);
    if (fsize < (long)sizeof(saved)) {
        fclose(fp);
        return FACE_ERR_NO_DB;
    }
    rewind(fp);

    /* 카메라 캡처 및 임베딩 추출 */
    face_status_t st = capture_and_extract(&probe);
    if (st != FACE_OK) {
        fclose(fp);
        return st;
    }

    float best_sim = -1.0f;
    int idx = 0;

    while (fread(&saved, sizeof(saved), 1, fp) == 1) {
        float sim = face_embedding_cosine_sim(&probe, &saved);
        printf("[face] Compare #%d -> sim=%.4f\n", idx++, sim);
        if (sim > best_sim)
            best_sim = sim;
    }
    fclose(fp);

    if (out_best_sim)
        *out_best_sim = best_sim;

    printf("[face] Best similarity: %.4f (thresh=%.3f)\n",
           best_sim, SFACE_COSINE_THRESH);

    return (best_sim >= SFACE_COSINE_THRESH) ? FACE_OK : FACE_NO_MATCH;
}

face_status_t clear_face(void)
{
    FILE *fp = fopen(FACE_DB_PATH, "wb");
    if (!fp) {
        perror("[face] Failed to clear " FACE_DB_PATH);
        return FACE_ERR_SYS;
    }

    fclose(fp);
    printf("[face] Face embedding cleared: %s\n", FACE_DB_PATH);
    return FACE_OK;
}

void face_system_cleanup(void)
{
    if (g_initialized) {
        face_recognizer_cleanup(&g_rec);
        face_detector_cleanup(&g_det);
        g_initialized = false;
    }
    if (g_cam_fd >= 0) {
        close(g_cam_fd);
        g_cam_fd = -1;
    }
}