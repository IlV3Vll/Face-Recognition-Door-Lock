#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>

#define BUTTON_DEV "/dev/4x4-buttons"

static volatile sig_atomic_t running = 1;

static void sigint_handler(int sig)
{
    (void)sig;
    running = 0;
}

int main(int argc, char **argv)
{
    int fd_btn;
    int ret;
    int key;
    int count = 0;

    /* 드라이버가 "S1\n" ~ "S16\n" 을 돌려주므로 최소 4바이트 필요 */
    char button_data[8];

    signal(SIGINT, sigint_handler);

    /* 버튼 디바이스 열기 */
    fd_btn = open(BUTTON_DEV, O_RDONLY);

    if (fd_btn < 0) {
        perror("button open error");
        return -1;
    }

    printf("4x4 button device opened\n");
    printf("Press any button (Ctrl+C to quit)\n\n");

    while (running) {

        /*
         * 버튼 입력을 기다린다.
         * 드라이버의 read()가 세마포어에서 대기하다가
         * 버튼이 눌리면 "S번호\n" 을 돌려준다.
         */
        memset(button_data, 0, sizeof(button_data));

        ret = read(fd_btn, button_data, sizeof(button_data) - 1);

        if (ret < 0) {
            if (!running)           /* Ctrl+C 로 read 가 중단된 경우 */
                break;
            perror("button read error");
            break;
        }

        /* 끝의 개행 제거 */
        button_data[strcspn(button_data, "\n")] = '\0';

        /* "S7" -> 7 */
        key = atoi(&button_data[1]);

        if (key < 1 || key > 16) {
            printf("Unknown data: %s\n", button_data);
            continue;
        }

        count++;

        printf("[%3d] %-3s pressed  (row %d, col %d)\n",
               count, button_data,
               (key - 1) / 4 + 1,
               (key - 1) % 4 + 1);
    }

    close(fd_btn);

    printf("\nProgram terminated\n");

    return 0;
}