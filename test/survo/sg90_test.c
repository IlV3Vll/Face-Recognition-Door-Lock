/*
 * sg90_test.c - SG90 서보 테스트 앱
 *
 *   0~180 입력  → 그 각도로 이동 (write)
 *   l           → 잠금 (ioctl)
 *   u           → 열림 (ioctl)
 *   q           → 종료
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>

#define SERVO_DEV "/dev/sg90_servo"

/* ioctl 명령 (드라이버와 똑같아야 함) */
#define SG90_IOC_MAGIC   'S'
#define SG90_IOC_LOCK    _IO(SG90_IOC_MAGIC, 1)
#define SG90_IOC_UNLOCK  _IO(SG90_IOC_MAGIC, 2)

int main(void)
{
    int fd;
    char line[32];

    fd = open(SERVO_DEV, O_WRONLY);
    if (fd < 0) {
        perror("servo open error");
        return -1;
    }

    printf("0~180: 각도 이동, l: 잠금, u: 열림, q: 종료\n");

    while (1) {
        printf("servo> ");
        fflush(stdout);

        if (fgets(line, sizeof(line), stdin) == NULL)
            break;

        if (line[0] == 'q') {
            break;
        } else if (line[0] == 'l') {
            if (ioctl(fd, SG90_IOC_LOCK) < 0)
                perror("lock error");
            else
                printf("-> 잠금\n");
        } else if (line[0] == 'u') {
            if (ioctl(fd, SG90_IOC_UNLOCK) < 0)
                perror("unlock error");
            else
                printf("-> 열림\n");
        } else if (line[0] >= '0' && line[0] <= '9') {
            /* "90\n" 을 그대로 드라이버에 보낸다 */
            if (write(fd, line, strlen(line)) < 0)
                perror("write error");
            else
                printf("-> %d도\n", atoi(line));
        } else {
            printf("0~180, l, u, q 중에 입력하세요\n");
        }
    }

    close(fd);
    printf("Program terminated\n");
    return 0;
}