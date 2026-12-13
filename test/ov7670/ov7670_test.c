#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>

#define DEV_PATH        "/dev/ov7670"
#define OUT_PATH        "capture.ppm"

#define WIDTH           320
#define HEIGHT          240
#define PIXEL_COUNT     (WIDTH * HEIGHT)
#define FRAME_SIZE      (PIXEL_COUNT * 2)   /* RGB565: 153,600 bytes */

/* 색상이 뒤집혀 보이면 0으로 변경 */
#define BIG_ENDIAN_565  1

double sharpness(const unsigned char *buf)
{
    double sum = 0;
    for (int y = 0; y < 240; y++)
        for (int x = 0; x < 316; x++) {
            int i = (y * 320 + x) * 2;
            int g0 = ((buf[i] << 8 | buf[i+1]) >> 5) & 0x3F;
            int g1 = ((buf[i+8] << 8 | buf[i+9]) >> 5) & 0x3F;   /* 4픽셀 옆 */
            sum += (g1 - g0) * (g1 - g0);
        }
    return sum / (240 * 316);
}

int main(void)
{
    int fd;
    ssize_t n;
    uint8_t *raw;
    uint8_t *rgb;
    FILE *fp;

    raw = malloc(FRAME_SIZE);
    rgb = malloc(PIXEL_COUNT * 3);
    if (!raw || !rgb) {
        perror("malloc");
        free(raw);
        free(rgb);
        return 1;
    }

    /* 1. 드라이버에서 1프레임 읽기 */
    fd = open(DEV_PATH, O_RDONLY);
    if (fd < 0) {
        perror("open " DEV_PATH);
        free(raw);
        free(rgb);
        return 1;
    }

    n = read(fd, raw, FRAME_SIZE);
    close(fd);

    if (n != FRAME_SIZE) {
        fprintf(stderr, "read failed: %zd / %d bytes\n", n, FRAME_SIZE);
        perror("read");
        free(raw);
        free(rgb);
        return 1;
    }

    /* 2. RGB565 -> RGB888 변환 */
    for (int i = 0; i < PIXEL_COUNT; i++) {
        uint16_t px;
#if BIG_ENDIAN_565
        px = ((uint16_t)raw[i * 2] << 8) | raw[i * 2 + 1];
#else
        px = ((uint16_t)raw[i * 2 + 1] << 8) | raw[i * 2];
#endif
        rgb[i * 3 + 0] = ((px >> 11) & 0x1F) << 3; /* R */
        rgb[i * 3 + 1] = ((px >> 5)  & 0x3F) << 2; /* G */
        rgb[i * 3 + 2] = (px         & 0x1F) << 3; /* B */
    }

    /* 3. PPM (P6) 파일로 저장 */
    fp = fopen(OUT_PATH, "wb");
    if (!fp) {
        perror("fopen " OUT_PATH);
        free(raw);
        free(rgb);
        return 1;
    }

    fprintf(fp, "P6\n%d %d\n255\n", WIDTH, HEIGHT);
    fwrite(rgb, 1, PIXEL_COUNT * 3, fp);
    fclose(fp);

    printf("저장 완료: %s (%dx%d)\n", OUT_PATH, WIDTH, HEIGHT);
    
    printf("sharpness %.2f\n", sharpness((const unsigned char *)raw));

    free(raw);
    free(rgb);
    return 0;
}