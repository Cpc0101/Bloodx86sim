/*
 * bx_touchd.c — Ultra-low-latency (<5 ms) virtual touchscreen + keyboard daemon for Android-x86.
 *
 * Registers a Linux /dev/uinput direct touchscreen + full ASCII/nav keyboard, then reads
 * line-oriented commands from stdin and replies "OK\n":
 *   tap <x> <y>
 *   swipe <x1> <y1> <x2> <y2> [duration_ms]
 *   key <home|back|recents|return|delete|power|volup|voldown>
 *   type <ascii_text>
 *   ping
 *   quit
 *
 * Usage:
 *   bx-touchd [log_w log_h [phys_w phys_h crop_x crop_w]]
 * Example for Android-x86 portrait 360x640 centered inside 800x600 VGA at x=231..567:
 *   bx-touchd 360 640 800 600 231 337
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

static void msleep(int ms) {
    if (ms <= 0) return;
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

static void emit(int fd, uint16_t type, uint16_t code, int32_t val) {
    struct input_event ev;
    memset(&ev, 0, sizeof(ev));
    gettimeofday(&ev.time, NULL);
    ev.type = type;
    ev.code = code;
    ev.value = val;
    if (write(fd, &ev, sizeof(ev)) != (ssize_t)sizeof(ev)) {
        /* ignore transient write errors */
    }
}

static void syn(int fd) {
    emit(fd, EV_SYN, SYN_REPORT, 0);
}

static int clamp_int(int v, int lo, int hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static int g_log_w = 360, g_log_h = 640;
static int g_phys_w = 360, g_phys_h = 640;
static int g_crop_x = 0, g_crop_w = 360;

static int map_x(int x) {
    x = clamp_int(x, 0, g_log_w - 1);
    int px = g_crop_x + (x * g_crop_w + g_log_w / 2) / g_log_w;
    return clamp_int(px, 0, g_phys_w - 1);
}

static int map_y(int y) {
    y = clamp_int(y, 0, g_log_h - 1);
    int py = (y * g_phys_h + g_log_h / 2) / g_log_h;
    return clamp_int(py, 0, g_phys_h - 1);
}

static int setup_uinput(int max_x, int max_y) {
    int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
    if (fd < 0) fd = open("/dev/input/uinput", O_WRONLY | O_NONBLOCK);
    if (fd < 0) {
        fprintf(stderr, "bx-touchd: open /dev/uinput failed: %s\n", strerror(errno));
        return -1;
    }

    ioctl(fd, UI_SET_EVBIT, EV_KEY);
    ioctl(fd, UI_SET_EVBIT, EV_ABS);
    ioctl(fd, UI_SET_EVBIT, EV_SYN);
    ioctl(fd, UI_SET_PROPBIT, INPUT_PROP_DIRECT);

    /* Enable all standard keyboard keys (1..127) + Android nav keys + BTN_TOUCH */
    for (int k = 1; k <= 127; k++) {
        ioctl(fd, UI_SET_KEYBIT, k);
    }
    int extra_keys[] = {
        BTN_TOUCH, KEY_BACK, KEY_HOMEPAGE, KEY_MENU, KEY_APPSELECT,
        KEY_VOLUMEUP, KEY_VOLUMEDOWN, KEY_POWER,
    };
    for (size_t i = 0; i < sizeof(extra_keys) / sizeof(extra_keys[0]); i++) {
        ioctl(fd, UI_SET_KEYBIT, extra_keys[i]);
    }

    ioctl(fd, UI_SET_ABSBIT, ABS_MT_SLOT);
    ioctl(fd, UI_SET_ABSBIT, ABS_MT_TRACKING_ID);
    ioctl(fd, UI_SET_ABSBIT, ABS_MT_POSITION_X);
    ioctl(fd, UI_SET_ABSBIT, ABS_MT_POSITION_Y);
    ioctl(fd, UI_SET_ABSBIT, ABS_MT_TOUCH_MAJOR);
    ioctl(fd, UI_SET_ABSBIT, ABS_X);
    ioctl(fd, UI_SET_ABSBIT, ABS_Y);

    struct uinput_user_dev udev;
    memset(&udev, 0, sizeof(udev));
    snprintf(udev.name, UINPUT_MAX_NAME_SIZE, "Bloodx86sim Virtual Touchscreen");
    udev.id.bustype = BUS_VIRTUAL;
    udev.id.vendor = 0x18d1;
    udev.id.product = 0x4ee7;
    udev.id.version = 2;

    udev.absmin[ABS_MT_SLOT] = 0;
    udev.absmax[ABS_MT_SLOT] = 9;
    udev.absmin[ABS_MT_TRACKING_ID] = 0;
    udev.absmax[ABS_MT_TRACKING_ID] = 65535;
    udev.absmin[ABS_MT_POSITION_X] = 0;
    udev.absmax[ABS_MT_POSITION_X] = max_x;
    udev.absmin[ABS_MT_POSITION_Y] = 0;
    udev.absmax[ABS_MT_POSITION_Y] = max_y;
    udev.absmin[ABS_MT_TOUCH_MAJOR] = 0;
    udev.absmax[ABS_MT_TOUCH_MAJOR] = 32;
    udev.absmin[ABS_X] = 0;
    udev.absmax[ABS_X] = max_x;
    udev.absmin[ABS_Y] = 0;
    udev.absmax[ABS_Y] = max_y;

    if (write(fd, &udev, sizeof(udev)) != (ssize_t)sizeof(udev)) {
        fprintf(stderr, "bx-touchd: write uinput_user_dev failed: %s\n", strerror(errno));
        close(fd);
        return -1;
    }
    if (ioctl(fd, UI_DEV_CREATE) < 0) {
        fprintf(stderr, "bx-touchd: UI_DEV_CREATE failed: %s\n", strerror(errno));
        close(fd);
        return -1;
    }
    msleep(120);
    return fd;
}

static int g_track_id = 1;

static void touch_down(int fd, int x, int y) {
    int tid = g_track_id++;
    if (g_track_id > 60000) g_track_id = 1;
    int px = map_x(x), py = map_y(y);
    emit(fd, EV_ABS, ABS_MT_SLOT, 0);
    emit(fd, EV_ABS, ABS_MT_TRACKING_ID, tid);
    emit(fd, EV_ABS, ABS_MT_POSITION_X, px);
    emit(fd, EV_ABS, ABS_MT_POSITION_Y, py);
    emit(fd, EV_ABS, ABS_MT_TOUCH_MAJOR, 8);
    emit(fd, EV_ABS, ABS_X, px);
    emit(fd, EV_ABS, ABS_Y, py);
    emit(fd, EV_KEY, BTN_TOUCH, 1);
    syn(fd);
}

static void touch_move(int fd, int x, int y) {
    int px = map_x(x), py = map_y(y);
    emit(fd, EV_ABS, ABS_MT_SLOT, 0);
    emit(fd, EV_ABS, ABS_MT_POSITION_X, px);
    emit(fd, EV_ABS, ABS_MT_POSITION_Y, py);
    emit(fd, EV_ABS, ABS_X, px);
    emit(fd, EV_ABS, ABS_Y, py);
    syn(fd);
}

static void touch_up(int fd) {
    emit(fd, EV_ABS, ABS_MT_SLOT, 0);
    emit(fd, EV_ABS, ABS_MT_TRACKING_ID, -1);
    emit(fd, EV_KEY, BTN_TOUCH, 0);
    syn(fd);
}

static void press_key(int fd, int code, int shift) {
    if (shift) {
        emit(fd, EV_KEY, KEY_LEFTSHIFT, 1);
        syn(fd);
    }
    emit(fd, EV_KEY, code, 1);
    syn(fd);
    msleep(16);
    emit(fd, EV_KEY, code, 0);
    syn(fd);
    if (shift) {
        emit(fd, EV_KEY, KEY_LEFTSHIFT, 0);
        syn(fd);
    }
}

static int map_key(const char *name) {
    /* Verified against Android-x86 /system/usr/keylayout/Generic.kl */
    if (strcmp(name, "home") == 0) return KEY_HOMEPAGE;   /* 172 -> HOME */
    if (strcmp(name, "back") == 0) return KEY_BACK;       /* 158 -> BACK */
    if (strcmp(name, "recents") == 0) return KEY_SCALE;   /* 120 -> APP_SWITCH */
    if (strcmp(name, "menu") == 0) return KEY_MENU;
    if (strcmp(name, "return") == 0 || strcmp(name, "enter") == 0) return KEY_ENTER;
    if (strcmp(name, "delete") == 0 || strcmp(name, "backspace") == 0) return KEY_BACKSPACE;
    if (strcmp(name, "power") == 0) return KEY_POWER;
    if (strcmp(name, "volup") == 0) return KEY_VOLUMEUP;
    if (strcmp(name, "voldown") == 0) return KEY_VOLUMEDOWN;
    return -1;
}

static int ascii_to_key(char c, int *shift) {
    *shift = 0;
    static const int letter_keys[26] = {
        KEY_A, KEY_B, KEY_C, KEY_D, KEY_E, KEY_F, KEY_G, KEY_H, KEY_I, KEY_J,
        KEY_K, KEY_L, KEY_M, KEY_N, KEY_O, KEY_P, KEY_Q, KEY_R, KEY_S, KEY_T,
        KEY_U, KEY_V, KEY_W, KEY_X, KEY_Y, KEY_Z,
    };
    if (c >= 'a' && c <= 'z') return letter_keys[c - 'a'];
    if (c >= 'A' && c <= 'Z') { *shift = 1; return letter_keys[c - 'A']; }
    if (c >= '1' && c <= '9') return KEY_1 + (c - '1');
    if (c == '0') return KEY_0;
    switch (c) {
        case ' ': return KEY_SPACE;
        case '.': return KEY_DOT;
        case ',': return KEY_COMMA;
        case '/': return KEY_SLASH;
        case '-': return KEY_MINUS;
        case '=': return KEY_EQUAL;
        case ';': return KEY_SEMICOLON;
        case '\'': return KEY_APOSTROPHE;
        case '[': return KEY_LEFTBRACE;
        case ']': return KEY_RIGHTBRACE;
        case '\\': return KEY_BACKSLASH;
        case ':': *shift = 1; return KEY_SEMICOLON;
        case '_': *shift = 1; return KEY_MINUS;
        case '+': *shift = 1; return KEY_EQUAL;
        case '?': *shift = 1; return KEY_SLASH;
        case '@': *shift = 1; return KEY_2;
        case '!': *shift = 1; return KEY_1;
        case '#': *shift = 1; return KEY_3;
        case '$': *shift = 1; return KEY_4;
        case '%': *shift = 1; return KEY_5;
        case '&': *shift = 1; return KEY_7;
        case '*': *shift = 1; return KEY_8;
        case '(': *shift = 1; return KEY_9;
        case ')': *shift = 1; return KEY_0;
        default: return -1;
    }
}

int main(int argc, char **argv) {
    if (argc > 2) {
        g_log_w = atoi(argv[1]);
        g_log_h = atoi(argv[2]);
    }
    if (g_log_w < 64) g_log_w = 360;
    if (g_log_h < 64) g_log_h = 640;
    g_phys_w = g_log_w;
    g_phys_h = g_log_h;
    g_crop_x = 0;
    g_crop_w = g_log_w;
    if (argc > 6) {
        g_phys_w = atoi(argv[3]);
        g_phys_h = atoi(argv[4]);
        g_crop_x = atoi(argv[5]);
        g_crop_w = atoi(argv[6]);
    }

    int fd = setup_uinput(g_phys_w - 1, g_phys_h - 1);
    if (fd < 0) return 1;

    setvbuf(stdout, NULL, _IOLBF, 0);
    printf("READY %d %d %d %d %d %d\n", g_log_w, g_log_h, g_phys_w, g_phys_h, g_crop_x, g_crop_w);

    char line[1024];
    while (fgets(line, sizeof(line), stdin) != NULL) {
        size_t n = strlen(line);
        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = '\0';
        char cmd[32] = {0};
        if (sscanf(line, "%31s", cmd) != 1) continue;

        if (strcmp(cmd, "ping") == 0) {
            printf("OK\n");
        } else if (strcmp(cmd, "quit") == 0) {
            printf("OK\n");
            break;
        } else if (strcmp(cmd, "tap") == 0) {
            int x = 0, y = 0;
            if (sscanf(line, "%*s %d %d", &x, &y) == 2) {
                touch_down(fd, x, y);
                msleep(24);
                touch_up(fd);
                printf("OK\n");
            } else {
                printf("ERR bad tap\n");
            }
        } else if (strcmp(cmd, "swipe") == 0) {
            int x1 = 0, y1 = 0, x2 = 0, y2 = 0, dur = 160;
            if (sscanf(line, "%*s %d %d %d %d %d", &x1, &y1, &x2, &y2, &dur) >= 4) {
                if (dur < 40) dur = 40;
                if (dur > 1500) dur = 1500;
                int steps = dur / 16;
                if (steps < 4) steps = 4;
                if (steps > 24) steps = 24;
                touch_down(fd, x1, y1);
                for (int i = 1; i <= steps; i++) {
                    msleep(dur / steps);
                    int cx = x1 + ((x2 - x1) * i) / steps;
                    int cy = y1 + ((y2 - y1) * i) / steps;
                    touch_move(fd, cx, cy);
                }
                msleep(12);
                touch_up(fd);
                printf("OK\n");
            } else {
                printf("ERR bad swipe\n");
            }
        } else if (strcmp(cmd, "key") == 0) {
            char kname[32] = {0};
            if (sscanf(line, "%*s %31s", kname) == 1) {
                int code = map_key(kname);
                if (code >= 0) {
                    press_key(fd, code, 0);
                    printf("OK\n");
                } else {
                    printf("ERR unknown key\n");
                }
            } else {
                printf("ERR bad key\n");
            }
        } else if (strcmp(cmd, "type") == 0) {
            const char *p = line + 4;
            if (*p == ' ') p++;
            for (; *p; p++) {
                int sh = 0;
                int code = ascii_to_key(*p, &sh);
                if (code >= 0) {
                    press_key(fd, code, sh);
                    msleep(6);
                }
            }
            printf("OK\n");
        } else {
            printf("ERR unknown cmd\n");
        }
    }

    ioctl(fd, UI_DEV_DESTROY);
    close(fd);
    return 0;
}
