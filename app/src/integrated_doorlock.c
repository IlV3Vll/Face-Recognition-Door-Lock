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

#include "face_system.h"

/* 디바이스 파일 경로 */
#define DEV_KEYPAD      "/dev/4x4-buttons"
#define DEV_LCD         "/dev/lcd"
#define DEV_SERVO       "/dev/sg90_servo"

/* 얼굴 인식 모델 경로 */
#define DET_MODEL_PATH  "models/face_detection_yunet_2023mar.onnx"
#define REC_MODEL_PATH  "models/face_recognition_sface_2021dec.onnx"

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
#define MSG_HOLD_SEC    2       /* 안내/오류 메시지 표시 시간 (2초) */
#define FACE_WAIT_MS    10000   /* A/B 누른 뒤 C 대기 타임아웃 (10초) */

/* LCD 표시 문구 (16x2 HD44780 ASCII 기준) */
#define MSG_LOCKED_1    "Door Locked"
#define MSG_LOCKED_2    "#:PW  A:Reg B:ID"

#define MSG_ENTER_PW    "Enter Password:"
#define MSG_UNLOCKED_1  "Door Unlocked"
#define MSG_UNLOCKED_2  "Locking in 3s..."
#define MSG_WRONG_1     "Wrong Password"
#define MSG_WRONG_2     "Try Again"

/* S1..S16 -> 키 문자 매핑 */
static const char KEY_MAP[16] = {
    '1', '2', '3', 'A',
    '4', '5', '6', 'B',
    '7', '8', '9', 'C',
    '*', '0', '#', 'D'
};

typedef enum {
    STATE_IDLE,
    STATE_INPUT,
    STATE_FACE_REG_WAIT,
    STATE_FACE_CMP_WAIT,
    STATE_FACE_CLR_WAIT,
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
        buf[strcspn(buf, "\r\n")] = '\0';

        printf("[keypad] raw='%s'\n", buf);

        int num = 0;
        if (sscanf(buf, "S%d", &num) == 1 && num >= 1 && num <= 16) {
            char ch = KEY_MAP[num - 1];
            printf("[keypad] S%d -> '%c'\n", num, ch);

            pthread_mutex_lock(&g_q_mutex);
            int next = (g_q_tail + 1) % KEY_Q_SIZE;
            if (next != g_q_head) {
                g_key_q[g_q_tail] = ch;
                g_q_tail = next;
                pthread_cond_signal(&g_q_cond);
            } else {
                printf("[keypad] queue full, dropped '%c'\n", ch);
            }
            pthread_mutex_unlock(&g_q_mutex);
        } else {
            printf("[keypad] unrecognized input: '%s'\n", buf);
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

        step = now;
        add_ms(&step, 100);
        if (timeout_ms >= 0 && diff_ms(&deadline, &step) < 0)
            step = deadline;

        pthread_cond_timedwait(&g_q_cond, &g_q_mutex, &step);
    }
    pthread_mutex_unlock(&g_q_mutex);
    return -1;
}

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

static void show_notice_and_idle(const char *line1, const char *line2,
                                 door_state_t *state)
{
    printf("[lcd] notice: '%s' / '%s'\n", line1, line2);
    lcd_print(line1, line2);
    wait_ignore_keys_ms(MSG_HOLD_SEC * 1000L);
    if (g_running) {
        lcd_print(MSG_LOCKED_1, MSG_LOCKED_2);
        *state = STATE_IDLE;
        printf("[state] -> IDLE\n");
    }
}

/* ------------------------------------------------------------------ */
/* 메인 상태 머신                                                      */
/* ------------------------------------------------------------------ */

int main(void)
{
    struct sigaction sa;
    pthread_condattr_t cattr;
    pthread_t key_tid;
    bool thread_started = false;

    door_state_t state = STATE_IDLE;
    char input[PW_LEN + 1] = {0};
    int input_len = 0;
    bool reveal_last = false;
    struct timespec mask_deadline = {0, 0};

    /* 터미널 로그 즉시 출력 설정 */
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    printf("[doorlock] starting...\n");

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
    printf("[doorlock] keypad/lcd/servo opened.\n");

    ioctl(g_lcd_fd, LCD_CLEAR);
    servo_lock();
    lcd_print("System Booting", "Loading AI...");

    if (face_system_init(DET_MODEL_PATH, REC_MODEL_PATH) < 0) {
        fprintf(stderr, "[doorlock] face_system_init failed\n");
        lcd_print("Face Init Error", "Check Cam/Model");
        goto cleanup;
    }

    if (pthread_create(&key_tid, NULL, keypad_thread_fn, NULL) != 0) {
        perror("pthread_create");
        goto cleanup;
    }
    thread_started = true;

    lcd_print(MSG_LOCKED_1, MSG_LOCKED_2);
    printf("[doorlock] ready (STATE_IDLE).\n");

    while (g_running) {
        char key = 0;
        int ret;

        switch (state) {
        /* 1. 대기 상태: # (비밀번호), A (얼굴 저장), B (얼굴 인식) */
        case STATE_IDLE:
            ret = wait_key(-1, &key);
            if (ret != 1)
                break;

            if (key == '#') {
                printf("[state] IDLE -> INPUT\n");
                input_len = 0;
                input[0] = '\0';
                reveal_last = false;
                render_input_lcd(input, input_len, false);
                state = STATE_INPUT;
            } else if (key == 'A') {
                printf("[state] IDLE -> FACE_REG_WAIT\n");
                lcd_print("Register Face", "C:Start  *:Back");
                state = STATE_FACE_REG_WAIT;
            } else if (key == 'B') {
                printf("[state] IDLE -> FACE_CMP_WAIT\n");
                lcd_print("Face Unlock", "C:Start  *:Back");
                state = STATE_FACE_CMP_WAIT;
            } else if (key == 'D') {
                printf("[state] IDLE -> FACE_CLR_WAIT\n");
                lcd_print("Face Data Clear", "#:Yes  *:No");
                state = STATE_FACE_CLR_WAIT;
            }
             else {
                printf("[state] IDLE ignored key '%c'\n", key);
            }
            break;

        /* 2. 비밀번호 입력 상태 */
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
                    if (input_len > 0) {
                        input[--input_len] = '\0';
                        reveal_last = false;
                        render_input_lcd(input, input_len, false);
                    }
                } else if (key == '#' && input_len == PW_LEN) {
                    if (strcmp(input, PASSWORD) == 0) {
                        printf("[auth] password matched -> UNLOCKED\n");
                        servo_unlock();
                        lcd_print(MSG_UNLOCKED_1, MSG_UNLOCKED_2);
                        state = STATE_UNLOCKED;
                    } else {
                        printf("[auth] wrong password\n");
                        show_notice_and_idle(MSG_WRONG_1, MSG_WRONG_2, &state);
                    }
                }
            }
            break;
        }

        /* 3. 얼굴 저장 대기 (A 눌림 -> C로 촬영, * 또는 타임아웃 시 취소) */
        case STATE_FACE_REG_WAIT:
            ret = wait_key(FACE_WAIT_MS, &key);
            if (ret == 0 || (ret == 1 && key == '*')) {
                printf("[state] FACE_REG_WAIT %s -> IDLE\n",
                       (ret == 0) ? "timeout" : "canceled");
                lcd_print(MSG_LOCKED_1, MSG_LOCKED_2);
                state = STATE_IDLE;
            } else if (ret == 1 && key == 'C') {
                printf("[face] calling save_face()...\n");
                lcd_print("Capturing Face..", "Look at Camera");
                face_status_t st = save_face();
                printf("[face] save_face() returned %d\n", st);
                key_queue_clear(); /* 촬영·추론 중 눌린 키 제거 */

                if (st == FACE_OK) {
                    show_notice_and_idle("Face Saved!", "Ready to Use", &state);
                } else if (st == FACE_ERR_NO_FACE) {
                    show_notice_and_idle("No Face Found", "Try Again", &state);
                } else {
                    show_notice_and_idle("Save Failed", "Camera Error", &state);
                }
            }
            break;

        /* 4. 얼굴 인식 대기 (B 눌림 -> C로 촬영, * 또는 타임아웃 시 취소) */
        case STATE_FACE_CMP_WAIT:
            ret = wait_key(FACE_WAIT_MS, &key);
            if (ret == 0 || (ret == 1 && key == '*')) {
                printf("[state] FACE_CMP_WAIT %s -> IDLE\n",
                       (ret == 0) ? "timeout" : "canceled");
                lcd_print(MSG_LOCKED_1, MSG_LOCKED_2);
                state = STATE_IDLE;
            } else if (ret == 1 && key == 'C') {
                float best_sim = 0.0f;
                printf("[face] calling compare_face()...\n");
                lcd_print("Scanning Face...", "Look at Camera");
                face_status_t st = compare_face(&best_sim);
                printf("[face] compare_face() returned %d (best_sim=%.4f)\n",
                       st, best_sim);
                key_queue_clear();

                if (st == FACE_OK) {
                    printf("[auth] face matched -> UNLOCKED\n");
                    servo_unlock();
                    lcd_print("Face Matched!", MSG_UNLOCKED_2);
                    state = STATE_UNLOCKED;
                } else if (st == FACE_NO_MATCH) {
                    show_notice_and_idle("Face Not Match", "Try Again", &state);
                } else if (st == FACE_ERR_NO_FACE) {
                    show_notice_and_idle("No Face Found", "Try Again", &state);
                } else if (st == FACE_ERR_NO_DB) {
                    show_notice_and_idle("No Saved Face", "Press A First", &state);
                } else {
                    show_notice_and_idle("Scan Failed", "Camera Error", &state);
                }
            }
            break;
            
        case STATE_FACE_CLR_WAIT:
            ret = wait_key(FACE_WAIT_MS, &key);
            if (ret == 0 || (ret == 1 && key == '*')) {
                printf("[state] FACE_CLR_WAIT %s -> IDLE\n",
                       (ret == 0) ? "timeout" : "canceled");
                lcd_print(MSG_LOCKED_1, MSG_LOCKED_2);
                state = STATE_IDLE;
            } else if (ret == 1 && key == '#') {
                printf("[face] calling clear_face()...\n");
                face_status_t st = clear_face();
                printf("[face] clear_face() returned %d\n", st);
                key_queue_clear();

                if (st == FACE_OK) {
                    show_notice_and_idle("Cleared", "Finish", &state);
                } else {
                    show_notice_and_idle("Clear Failed", "Fail to Open DB", &state);
                }
            }
            break;

        
        case STATE_FACE_CLR_WAIT:
            ret = wait_key(FACE_WAIT_MS, &key);
            if (ret == 0 || (ret == 1 && key == '*')) {
                printf("[state] FACE_CLR_WAIT %s -> IDLE\n",
                       (ret == 0) ? "timeout" : "canceled");
                lcd_print(MSG_LOCKED_1, MSG_LOCKED_2);
                state = STATE_IDLE;
            } else if (ret == 1 && key == '#') {
                printf("[face] calling clear_face()...\n");
                face_status_t st = clear_face();
                printf("[face] clear_face() returned %d\n", st);
                key_queue_clear();

                if (st == FACE_OK) {
                    show_notice_and_idle("Cleared", "Finish", &state);
                } else {
                    show_notice_and_idle("Clear Failed", "Fail to Open DB", &state);
                }
            }
            break;

        /* 5. 잠금 해제 후 3초 대기(모든 키 차단) -> 재잠금 */
        case STATE_UNLOCKED:
            wait_ignore_keys_ms(UNLOCK_SEC * 1000L);
            if (g_running) {
                printf("[state] UNLOCKED -> IDLE (relock)\n");
                servo_lock();
                lcd_print(MSG_LOCKED_1, MSG_LOCKED_2);
                state = STATE_IDLE;
            }
            break;
        }
    }

    printf("[doorlock] shutting down...\n");
    servo_lock();
    lcd_print("System Off", "");

cleanup:
    if (thread_started) {
        pthread_cancel(key_tid);
        pthread_join(key_tid, NULL);
    }
    face_system_cleanup();
    if (g_key_fd >= 0) close(g_key_fd);
    if (g_lcd_fd >= 0) close(g_lcd_fd);
    if (g_servo_fd >= 0) close(g_servo_fd);
    pthread_cond_destroy(&g_q_cond);
    return 0;
}