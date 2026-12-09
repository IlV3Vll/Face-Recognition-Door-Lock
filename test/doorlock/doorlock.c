#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

/* 디바이스 파일 경로 */
#define DEV_KEYPAD "/dev/4x4-buttons"
#define DEV_LCD    "/dev/lcd"
#define DEV_SERVO  "/dev/sg90_servo"

/* 드라이버 ioctl 명령 */
#define LCD_MAGIC       0xBD
#define LCD_CLEAR       _IO(LCD_MAGIC, 0)

#define SG90_IOC_MAGIC  'S'
#define SG90_IOC_LOCK   _IO(SG90_IOC_MAGIC, 1)   /* 0도 */
#define SG90_IOC_UNLOCK _IO(SG90_IOC_MAGIC, 2)   /* 90도 */

/* 도어락 설정 */
#define PASSWORD        "1234"
#define PW_LEN          4
#define REVEAL_MS       500     /* 입력 숫자 표시 시간 (0.5초) */
#define UNLOCK_SEC      3       /* 자동 재잠금 시간 (3초) */
#define WRONG_MSG_SEC   2       /* 오류 메시지 표시 시간 (2초) */

/* LCD 표시 문구 (16x2 HD44780 ASCII 기준) */
#define MSG_LOCKED_1    "Door Locked"
#define MSG_LOCKED_2    "Press # to Start"
#define MSG_ENTER_PW    "Enter Password:"
#define MSG_UNLOCKED_1  "Door Unlocked"
#define MSG_UNLOCKED_2  "Locking in 3s..."
#define MSG_WRONG_1     "Wrong Password"
#define MSG_WRONG_2     "Try Again"

/* S1..S16 -> 키 문자 매핑 (실제 키패드 배열에 맞게 조정) */
static const char KEY_MAP[16] = {
    '1', '2', '3', 'A',
    '4', '5', '6', 'B',
    '7', '8', '9', 'C',
    '*', '0', '#', 'D'
};

typedef enum {
    STATE_IDLE,
    STATE_INPUT,
    STATE_UNLOCKED
} door_state_t;

static volatile sig_atomic_t g_running = 1;
static int g_key_fd = -1;
static int g_lcd_fd = -1;
static int g_servo_fd = -1;

/* 키 입력 큐 (수신 스레드 -> 메인 스레드) */
#define KEY_Q_SIZE 16
static char g_key_q[KEY_Q_SIZE];
static int g_q_head = 0;
static int g_q_tail = 0;
static pthread_mutex_t g_q_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_q_cond;

/* ------------------------------------------------------------------ */
/* 유틸리티 및 하드웨어 제어                                           */
/* ------------------------------------------------------------------ */

static void handle_signal(int sig)
{
    (void)sig;
    g_running = 0;
}

static long diff_ms(const struct timespec *target, const struct timespec *now)
{
    return (target->tv_sec - now->tv_sec) * 1000L +
           (target->tv_nsec - now->tv_nsec) / 1000000L;
}

static void add_ms(struct timespec *ts, long ms)
{
    ts->tv_sec += ms / 1000;
    ts->tv_nsec += (ms % 1000) * 1000000L;
    if (ts->tv_nsec >= 1000000000L) {
        ts->tv_sec++;
        ts->tv_nsec -= 1000000000L;
    }
}

static void lcd_print(const char *line1, const char *line2)
{
    char buf[33];
    snprintf(buf, sizeof(buf), "%-16.16s%-16.16s",
             line1 ? line1 : "",
             line2 ? line2 : "");
    if (write(g_lcd_fd, buf, 32) < 0)
        perror("lcd write");
}

static void render_input_lcd(const char *input, int len, bool reveal_last)
{
    char line2[17] = {0};

    for (int i = 0; i < len && i < 16; i++) {
        if (reveal_last && i == len - 1)
            line2[i] = input[i];
        else
            line2[i] = '*';
    }
    lcd_print(MSG_ENTER_PW, line2);
}

static void servo_lock(void)
{
    if (ioctl(g_servo_fd, SG90_IOC_LOCK) < 0)
        perror("servo lock");
}

static void servo_unlock(void)
{
    if (ioctl(g_servo_fd, SG90_IOC_UNLOCK) < 0)
        perror("servo unlock");
}

/* ------------------------------------------------------------------ */
/* 키패드 수신 스레드 및 큐                                            */
/* ------------------------------------------------------------------ */

static void *keypad_thread_fn(void *arg)
{
    char buf[16];
    (void)arg;

    while (g_running) {
        ssize_t n = read(g_key_fd, buf, sizeof(buf) - 1);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            perror("keypad read");
            break;
        }
        buf[n] = '\0';

        int num = 0;
        if (sscanf(buf, "S%d", &num) == 1 && num >= 1 && num <= 16) {
            char ch = KEY_MAP[num - 1];

            pthread_mutex_lock(&g_q_mutex);
            int next = (g_q_tail + 1) % KEY_Q_SIZE;
            if (next != g_q_head) {
                g_key_q[g_q_tail] = ch;
                g_q_tail = next;
                pthread_cond_signal(&g_q_cond);
            }
            pthread_mutex_unlock(&g_q_mutex);
        }
    }
    return NULL;
}

static void key_queue_clear(void)
{
    pthread_mutex_lock(&g_q_mutex);
    g_q_head = g_q_tail = 0;
    pthread_mutex_unlock(&g_q_mutex);
}

/*
 * timeout_ms 동안 키 입력 대기 (timeout_ms < 0 이면 무한 대기)
 * 반환: 1 = 키 수신, 0 = 타임아웃, -1 = 종료 시그널
 */
static int wait_key(long timeout_ms, char *out_key)
{
    struct timespec deadline, now, step;

    if (timeout_ms >= 0) {
        clock_gettime(CLOCK_MONOTONIC, &deadline);
        add_ms(&deadline, timeout_ms);
    }

    pthread_mutex_lock(&g_q_mutex);
    while (g_running) {
        if (g_q_head != g_q_tail) {
            *out_key = g_key_q[g_q_head];
            g_q_head = (g_q_head + 1) % KEY_Q_SIZE;
            pthread_mutex_unlock(&g_q_mutex);
            return 1;
        }

        clock_gettime(CLOCK_MONOTONIC, &now);
        if (timeout_ms >= 0 && diff_ms(&deadline, &now) <= 0) {
            pthread_mutex_unlock(&g_q_mutex);
            return 0;
        }

        /* 100ms 단위로 깨어나 종료 시그널 확인 */
        step = now;
        add_ms(&step, 100);
        if (timeout_ms >= 0 && diff_ms(&deadline, &step) < 0)
            step = deadline;

        pthread_cond_timedwait(&g_q_cond, &g_q_mutex, &step);
    }
    pthread_mutex_unlock(&g_q_mutex);
    return -1;
}

/* 지정 시간(ms) 동안 모든 키 입력을 무시하며 대기 */
static void wait_ignore_keys_ms(long ms)
{
    struct timespec end, now;
    clock_gettime(CLOCK_MONOTONIC, &end);
    add_ms(&end, ms);

    while (g_running) {
        clock_gettime(CLOCK_MONOTONIC, &now);
        long rem = diff_ms(&end, &now);
        if (rem <= 0)
            break;

        struct timespec req = {0, (rem > 100 ? 100 : rem) * 1000000L};
        nanosleep(&req, NULL);
    }
    key_queue_clear();
}

/* ------------------------------------------------------------------ */
/* 메인 상태 머신                                                      */
/* ------------------------------------------------------------------ */

int main(void)
{
    struct sigaction sa;
    pthread_condattr_t cattr;
    pthread_t key_tid;

    door_state_t state = STATE_IDLE;
    char input[PW_LEN + 1] = {0};
    int input_len = 0;
    bool reveal_last = false;
    struct timespec mask_deadline = {0, 0};

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handle_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    pthread_condattr_init(&cattr);
    pthread_condattr_setclock(&cattr, CLOCK_MONOTONIC);
    pthread_cond_init(&g_q_cond, &cattr);
    pthread_condattr_destroy(&cattr);

    g_key_fd = open(DEV_KEYPAD, O_RDONLY);
    g_lcd_fd = open(DEV_LCD, O_WRONLY);
    g_servo_fd = open(DEV_SERVO, O_RDWR);

    if (g_key_fd < 0 || g_lcd_fd < 0 || g_servo_fd < 0) {
        perror("Failed to open device(s)");
        goto cleanup;
    }

    if (pthread_create(&key_tid, NULL, keypad_thread_fn, NULL) != 0) {
        perror("pthread_create");
        goto cleanup;
    }

    /* 초기 상태: 잠금(0도) */
    ioctl(g_lcd_fd, LCD_CLEAR);
    servo_lock();
    lcd_print(MSG_LOCKED_1, MSG_LOCKED_2);

    while (g_running) {
        char key = 0;
        int ret;

        switch (state) {
        /* 1. 대기 상태: # 입력 시 비밀번호 입력 모드 활성화 */
        case STATE_IDLE:
            ret = wait_key(-1, &key);
            if (ret == 1 && key == '#') {
                input_len = 0;
                input[0] = '\0';
                reveal_last = false;
                render_input_lcd(input, input_len, false);
                state = STATE_INPUT;
            }
            break;

        /* 2~4. 비밀번호 입력 및 0.5초 표시 후 마스킹 */
        case STATE_INPUT: {
            long timeout_ms = -1;

            if (reveal_last) {
                struct timespec now;
                clock_gettime(CLOCK_MONOTONIC, &now);
                timeout_ms = diff_ms(&mask_deadline, &now);
                if (timeout_ms <= 0) {
                    reveal_last = false;
                    render_input_lcd(input, input_len, false);
                    continue;
                }
            }

            ret = wait_key(timeout_ms, &key);
            if (ret == 0) {
                /* 0.5초 경과 -> 마지막 숫자 *로 마스킹 */
                reveal_last = false;
                render_input_lcd(input, input_len, false);
            } else if (ret == 1) {
                if (key >= '0' && key <= '9') {
                    if (input_len < PW_LEN) {
                        input[input_len++] = key;
                        input[input_len] = '\0';
                        reveal_last = true;
                        clock_gettime(CLOCK_MONOTONIC, &mask_deadline);
                        add_ms(&mask_deadline, REVEAL_MS);
                        render_input_lcd(input, input_len, true);
                    }
                } else if (key == '*') {
                    /* 오입력 시 한 글자 지우기 */
                    if (input_len > 0) {
                        input[--input_len] = '\0';
                        reveal_last = false;
                        render_input_lcd(input, input_len, false);
                    }
                } else if (key == '#' && input_len == PW_LEN) {
                    /* 4자리 모두 입력된 상태에서 # 클릭 -> 검증 */
                    if (strcmp(input, PASSWORD) == 0) {
                        /* 5. 일치 -> 잠금 해제 (90도 회전) */
                        servo_unlock();
                        lcd_print(MSG_UNLOCKED_1, MSG_UNLOCKED_2);
                        state = STATE_UNLOCKED;
                    } else {
                        /* 6. 불일치 -> 모터 미동작, 오류 표시 후 대기 복귀 */
                        lcd_print(MSG_WRONG_1, MSG_WRONG_2);
                        wait_ignore_keys_ms(WRONG_MSG_SEC * 1000L);
                        if (g_running) {
                            lcd_print(MSG_LOCKED_1, MSG_LOCKED_2);
                            state = STATE_IDLE;
                        }
                    }
                }
            }
            break;
        }

        /* 7. 잠금 해제 후 3초 대기(모든 키 차단) -> 역방향 90도 회전 후 재잠금 */
        case STATE_UNLOCKED:
            wait_ignore_keys_ms(UNLOCK_SEC * 1000L);
            if (g_running) {
                servo_lock();   /* 90도 -> 0도 복귀 */
                lcd_print(MSG_LOCKED_1, MSG_LOCKED_2);
                state = STATE_IDLE;
            }
            break;
        }
    }

    servo_lock();
    lcd_print("System Off", "");
    pthread_cancel(key_tid);
    pthread_join(key_tid, NULL);

cleanup:
    if (g_key_fd >= 0) close(g_key_fd);
    if (g_lcd_fd >= 0) close(g_lcd_fd);
    if (g_servo_fd >= 0) close(g_servo_fd);
    pthread_cond_destroy(&g_q_cond);
    return 0;
}