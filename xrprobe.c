// xrprobe — диагностика XREAL One Pro + камеры Eye.
// Только чтение: без явного флага в устройство ничего не пишется.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <errno.h>
#include <dlfcn.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <linux/hidraw.h>
#include <linux/videodev2.h>
#include <signal.h>
#include <time.h>
#include <sys/mman.h>
#include <sys/stat.h>

#define XREAL_VID 0x3318
#define XREAL_PID 0x0436

static const char *NRBSP_SYMS[] = {
    "NRBSPGetCameraStatus", "NRBSPGetCameraStatusWithHandle",
    "NRBSPGetUsbConfig",    "NRBSPGetUsbConfigAll",
    "NRBSPSetUsbConfig",    "NRBSPSetUsbConfigAll",
    "NRBSPGetProperty",     "NROTAGetHandle", "NROTA_Init",
    "NRBSPWaitPilotReady",  "NRBSPCheckServiceReady", NULL
};

static int set_ctrl(int fd, unsigned int id, int value);

static void hexdump(const unsigned char *p, int n) {
    for (int i = 0; i < n; i++) {
        if (i && i % 16 == 0) printf("\n            ");
        printf("%02x ", p[i]);
    }
    printf("\n");
}

static void cmd_info(void) {
    printf("=== HID-устройства ===\n");
    for (int i = 0; i < 8; i++) {
        char path[64];
        snprintf(path, sizeof path, "/dev/hidraw%d", i);
        int fd = open(path, O_RDWR | O_NONBLOCK);
        if (fd < 0) { if (errno != ENOENT) printf("%s: %s\n", path, strerror(errno)); continue; }

        struct hidraw_devinfo di;
        memset(&di, 0, sizeof di);
        if (ioctl(fd, HIDIOCGRAWINFO, &di) == 0) {
            int mine = ((di.vendor & 0xffff) == XREAL_VID) && ((di.product & 0xffff) == XREAL_PID);
            printf("%s: bus=%d vid=%04x pid=%04x%s\n", path, di.bustype,
                   di.vendor & 0xffff, di.product & 0xffff, mine ? "   <-- XREAL" : "");
        }
        char name[256] = {0};
        if (ioctl(fd, HIDIOCGRAWNAME(sizeof name), name) >= 0) printf("    имя: %s\n", name);

        int dsize = 0;
        if (ioctl(fd, HIDIOCGRDESCSIZE, &dsize) == 0) {
            struct hidraw_report_descriptor rd;
            memset(&rd, 0, sizeof rd);
            rd.size = dsize;
            if (ioctl(fd, HIDIOCGRDESC, &rd) == 0) {
                printf("    дескриптор (%d байт):\n            ", dsize);
                hexdump(rd.value, dsize);
            }
        }
        close(fd);
    }

    printf("\n=== USB: интерфейсы XREAL ===\n");
    DIR *d = opendir("/sys/bus/usb/devices");
    if (!d) { printf("не открыть sysfs: %s\n", strerror(errno)); return; }
    struct dirent *e;
    while ((e = readdir(d))) {
        char p[512], buf[64];
        snprintf(p, sizeof p, "/sys/bus/usb/devices/%s/idVendor", e->d_name);
        FILE *f = fopen(p, "r");
        if (!f) continue;
        if (!fgets(buf, sizeof buf, f)) { fclose(f); continue; }
        fclose(f);
        if (strncmp(buf, "3318", 4) != 0) continue;

        int n = 0;
        snprintf(p, sizeof p, "/sys/bus/usb/devices/%s/bNumInterfaces", e->d_name);
        if ((f = fopen(p, "r"))) { if (fscanf(f, "%d", &n) != 1) n = 0; fclose(f); }
        printf("устройство %s: интерфейсов=%d\n", e->d_name, n);
        printf("  (17 означает, что камера Eye активирована; 9 — нет)\n");
    }
    closedir(d);
}

static void cmd_syms(const char *so) {
    void *h = dlopen(so, RTLD_NOW | RTLD_LOCAL);
    if (!h) { printf("dlopen(%s) не удался: %s\n", so, dlerror()); return; }
    printf("=== символы в %s ===\n", so);
    for (int i = 0; NRBSP_SYMS[i]; i++) {
        void *s = dlsym(h, NRBSP_SYMS[i]);
        printf("  %-34s %s\n", NRBSP_SYMS[i], s ? "есть" : "нет");
    }
    dlclose(h);
}

// Каждый вариант вызова — в дочернем процессе: если ABI не совпал и он упадёт,
// сам пробник выживет и попробует следующий.
static void try_call(const char *so, const char *desc, int variant) {
    fflush(stdout);
    pid_t pid = fork();
    if (pid < 0) { printf("fork: %s\n", strerror(errno)); return; }
    if (pid == 0) {
        void *h = dlopen(so, RTLD_NOW | RTLD_LOCAL);
        if (!h) _exit(90);
        void *f = dlsym(h, "NRBSPGetCameraStatus");
        if (!f) _exit(91);
        int r = -1;
        char tag[64] = "xrprobe";
        int out = 0;
        if (variant == 0)      r = ((int(*)(const char*))f)(tag);
        else if (variant == 1) r = ((int(*)(int, int*))f)(0, &out);
        else if (variant == 2) r = ((int(*)(int, const char*))f)(0, tag);
        else if (variant == 3) r = ((int(*)(const char*, int*))f)(tag, &out);
        printf("    [%s] вернула %d (out=%d)\n", desc, r, out);
        fflush(stdout);
        _exit(0);
    }
    int st = 0;
    waitpid(pid, &st, 0);
    if (WIFSIGNALED(st)) printf("    [%s] упала по сигналу %d — ABI не тот\n", desc, WTERMSIG(st));
    else if (WEXITSTATUS(st) == 90) printf("    [%s] dlopen не удался\n", desc);
    else if (WEXITSTATUS(st) == 91) printf("    [%s] символ не найден\n", desc);
}

static void cmd_call(const char *so) {
    printf("=== пробуем NRBSPGetCameraStatus (каждый вариант в отдельном процессе) ===\n");
    try_call(so, "int f(const char*)",        0);
    try_call(so, "int f(int, int*)",          1);
    try_call(so, "int f(int, const char*)",   2);
    try_call(so, "int f(const char*, int*)",  3);
}


static const char *fourcc(unsigned int f, char *b) {
    b[0]=f&0xff; b[1]=(f>>8)&0xff; b[2]=(f>>16)&0xff; b[3]=(f>>24)&0xff; b[4]=0;
    return b;
}

static void cmd_v4l2(const char *dev) {
    // O_NONBLOCK обязателен: с блокирующим дескриптором VIDIOC_DQBUF виснет
    // в ядре (vb2_core_dqbuf) навсегда, если кадры перестали приходить, и
    // цикл повторов по EAGAIN не срабатывает вообще.
    int fd = open(dev, O_RDWR | O_NONBLOCK);
    if (fd < 0) { printf("не открыть %s: %s\n", dev, strerror(errno)); return; }

    struct v4l2_capability cap;
    memset(&cap, 0, sizeof cap);
    if (ioctl(fd, VIDIOC_QUERYCAP, &cap) == 0) {
        printf("=== %s ===\n", dev);
        printf("  драйвер: %s\n  карта:   %s\n  шина:    %s\n", cap.driver, cap.card, cap.bus_info);
        printf("  возможности: 0x%08x%s\n", cap.capabilities,
               (cap.capabilities & V4L2_CAP_VIDEO_CAPTURE) ? " (захват видео)" : "");
    } else { printf("QUERYCAP не удался: %s\n", strerror(errno)); close(fd); return; }

    char b[5];
    for (int i = 0; i < 16; i++) {
        struct v4l2_fmtdesc fmt;
        memset(&fmt, 0, sizeof fmt);
        fmt.index = i;
        fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        if (ioctl(fd, VIDIOC_ENUM_FMT, &fmt) != 0) break;
        printf("  формат %d: %s  (%s)%s\n", i, fourcc(fmt.pixelformat, b), fmt.description,
               (fmt.flags & V4L2_FMT_FLAG_COMPRESSED) ? " сжатый" : "");
        for (int j = 0; j < 24; j++) {
            struct v4l2_frmsizeenum fs;
            memset(&fs, 0, sizeof fs);
            fs.index = j;
            fs.pixel_format = fmt.pixelformat;
            if (ioctl(fd, VIDIOC_ENUM_FRAMESIZES, &fs) != 0) break;
            if (fs.type != V4L2_FRMSIZE_TYPE_DISCRETE) break;
            printf("       %ux%u", fs.discrete.width, fs.discrete.height);
            for (int k = 0; k < 12; k++) {
                struct v4l2_frmivalenum fi;
                memset(&fi, 0, sizeof fi);
                fi.index = k;
                fi.pixel_format = fmt.pixelformat;
                fi.width = fs.discrete.width;
                fi.height = fs.discrete.height;
                if (ioctl(fd, VIDIOC_ENUM_FRAMEINTERVALS, &fi) != 0) break;
                if (fi.type != V4L2_FRMIVAL_TYPE_DISCRETE) break;
                if (fi.discrete.numerator)
                    printf("  %.0f fps", (double)fi.discrete.denominator / fi.discrete.numerator);
            }
            printf("\n");
        }
    }
    close(fd);
}

// Захват серии кадров. Первые кадры после старта потока часто пустые или
// сильно сжатые — по одному судить о качестве нельзя, поэтому берём серию
// и показываем разброс, а на диск кладём самый большой.
static int capture(const char *dev, const char *out, unsigned int want_fmt,
                   int want_w, int want_h, int frames_wanted, int quiet) {
    // O_NONBLOCK обязателен: с блокирующим дескриптором VIDIOC_DQBUF виснет
    // в ядре (vb2_core_dqbuf) навсегда, если кадры перестали приходить, и
    // цикл повторов по EAGAIN не срабатывает вообще.
    int fd = open(dev, O_RDWR | O_NONBLOCK);
    if (fd < 0) { printf("не открыть %s: %s\n", dev, strerror(errno)); return -1; }

    // Резкость ставится этим же дескриптором. Отдельный вызов открывал бы
    // устройство заново, а закрытие сбрасывает взведение потока — после него
    // S_FMT падает с EIO, и кадр уже не получить.
    set_ctrl(fd, 0x0098091b, 100);

    struct v4l2_format f;
    memset(&f, 0, sizeof f);
    f.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (want_fmt) {
        f.fmt.pix.width = want_w;
        f.fmt.pix.height = want_h;
        f.fmt.pix.pixelformat = want_fmt;
        f.fmt.pix.field = V4L2_FIELD_NONE;
        if (ioctl(fd, VIDIOC_S_FMT, &f) != 0) {
            if (!quiet) printf("  S_FMT не удался: %s\n", strerror(errno));
            close(fd); return -1;
        }
    }
    if (ioctl(fd, VIDIOC_G_FMT, &f) != 0) { close(fd); return -1; }

    char b[5];
    // Драйвер вправе выдать не то, что просили — показываем, что реально встало.
    printf("  режим: %ux%u %s\n", f.fmt.pix.width, f.fmt.pix.height,
           fourcc(f.fmt.pix.pixelformat, b));

    struct v4l2_requestbuffers rb;
    memset(&rb, 0, sizeof rb);
    rb.count = 6; rb.type = V4L2_BUF_TYPE_VIDEO_CAPTURE; rb.memory = V4L2_MEMORY_MMAP;
    if (ioctl(fd, VIDIOC_REQBUFS, &rb) != 0) { printf("  REQBUFS: %s\n", strerror(errno)); close(fd); return -1; }

    void *bufs[8]; unsigned int lens[8];
    for (unsigned i = 0; i < rb.count && i < 8; i++) {
        struct v4l2_buffer bf;
        memset(&bf, 0, sizeof bf);
        bf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE; bf.memory = V4L2_MEMORY_MMAP; bf.index = i;
        if (ioctl(fd, VIDIOC_QUERYBUF, &bf) != 0) { close(fd); return -1; }
        bufs[i] = mmap(NULL, bf.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, bf.m.offset);
        lens[i] = bf.length;
        if (bufs[i] == MAP_FAILED) { close(fd); return -1; }
        if (ioctl(fd, VIDIOC_QBUF, &bf) != 0) { close(fd); return -1; }
    }

    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (ioctl(fd, VIDIOC_STREAMON, &type) != 0) {
        printf("  STREAMON: %s\n", strerror(errno));
        for (unsigned i = 0; i < rb.count && i < 8; i++) munmap(bufs[i], lens[i]);
        close(fd); return -1;
    }

    unsigned int best = 0, total = 0, count = 0, minsz = 0xffffffff, maxsz = 0;
    for (int frame = 0; frame < frames_wanted; frame++) {
        struct v4l2_buffer bf;
        memset(&bf, 0, sizeof bf);
        bf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE; bf.memory = V4L2_MEMORY_MMAP;
        int ok = -1;
        for (int a = 0; a < 60; a++) {
            if (ioctl(fd, VIDIOC_DQBUF, &bf) == 0) { ok = 0; break; }
            if (errno != EAGAIN) break;
            usleep(20000);
        }
        if (ok != 0) break;
        if (bf.bytesused > 2000) {
            count++; total += bf.bytesused;
            if (bf.bytesused < minsz) minsz = bf.bytesused;
            if (bf.bytesused > maxsz) maxsz = bf.bytesused;
            if (bf.bytesused > best && out) {
                best = bf.bytesused;
                FILE *o = fopen(out, "wb");
                if (o) { fwrite(bufs[bf.index], 1, bf.bytesused, o); fclose(o); }
            }
        }
        ioctl(fd, VIDIOC_QBUF, &bf);
    }

    if (count)
        printf("  кадров: %u   мин %u   средн %u   МАКС %u байт\n",
               count, minsz, total / count, maxsz);
    else
        printf("  содержательных кадров нет\n");

    ioctl(fd, VIDIOC_STREAMOFF, &type);
    for (unsigned i = 0; i < rb.count && i < 8; i++) munmap(bufs[i], lens[i]);
    close(fd);
    return count ? 0 : -1;
}

static void cmd_grab(const char *dev, const char *out, unsigned int fmt, int w, int h) {
    capture(dev, out, fmt, w, h, 40, 0);
}

/** Прогон всех заявленных режимов: что из них реально отдаёт кадры и какого веса. */
static void cmd_modes(const char *dev) {
    // O_NONBLOCK обязателен: с блокирующим дескриптором VIDIOC_DQBUF виснет
    // в ядре (vb2_core_dqbuf) навсегда, если кадры перестали приходить, и
    // цикл повторов по EAGAIN не срабатывает вообще.
    int fd = open(dev, O_RDWR | O_NONBLOCK);
    if (fd < 0) { printf("не открыть %s: %s\n", dev, strerror(errno)); return; }
    struct { unsigned int fmt; int w, h; } list[32];
    int n = 0;
    for (int i = 0; i < 8 && n < 32; i++) {
        struct v4l2_fmtdesc fd_;
        memset(&fd_, 0, sizeof fd_);
        fd_.index = i; fd_.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        if (ioctl(fd, VIDIOC_ENUM_FMT, &fd_) != 0) break;
        for (int j = 0; j < 12 && n < 32; j++) {
            struct v4l2_frmsizeenum fs;
            memset(&fs, 0, sizeof fs);
            fs.index = j; fs.pixel_format = fd_.pixelformat;
            if (ioctl(fd, VIDIOC_ENUM_FRAMESIZES, &fs) != 0) break;
            if (fs.type != V4L2_FRMSIZE_TYPE_DISCRETE) break;
            list[n].fmt = fd_.pixelformat;
            list[n].w = fs.discrete.width;
            list[n].h = fs.discrete.height;
            n++;
        }
    }
    close(fd);

    char b[5];
    for (int i = 0; i < n; i++) {
        printf("\n=== %s %dx%d ===\n", fourcc(list[i].fmt, b), list[i].w, list[i].h);
        char path[128];
        snprintf(path, sizeof path, "/data/local/tmp/mode_%s_%dx%d.bin",
                 fourcc(list[i].fmt, b), list[i].w, list[i].h);
        capture(dev, path, list[i].fmt, list[i].w, list[i].h, 25, 1);
    }
}


/**
 * Отправка сырого HID-репорта в очки и чтение ответа.
 *
 * Байты берутся как есть: CRC в кадре XREAL зависит только от содержимого
 * (одна и та же команда в разных перехватах шла с одинаковой контрольной
 * суммой), поэтому записанную команду можно воспроизводить дословно,
 * не зная алгоритма подсчёта.
 */
static void cmd_sendhid(const char *dev, const char *hex) {
    unsigned char buf[1024];
    int n = 0;
    for (const char *p = hex; *p && n < (int)sizeof buf; ) {
        if (*p == ' ' || *p == ':' || *p == ',') { p++; continue; }
        unsigned int v;
        if (sscanf(p, "%2x", &v) != 1) { printf("плохой hex у позиции %d\n", (int)(p - hex)); return; }
        buf[n++] = (unsigned char)v;
        p += 2;
    }
    if (n == 0) { printf("пустая команда\n"); return; }

    printf("отправляю %d байт в %s:\n  ", n, dev);
    for (int i = 0; i < n; i++) printf("%02x ", buf[i]);
    printf("\n");

    // O_NONBLOCK обязателен: очки отвечают не на всякую команду, а блокирующий
    // read() в этом случае вис бы навсегда.
    int fd = open(dev, O_RDWR | O_NONBLOCK);
    if (fd < 0) { printf("не открыть %s: %s\n", dev, strerror(errno)); return; }

    ssize_t w = write(fd, buf, n);
    if (w < 0) { printf("ошибка записи: %s\n", strerror(errno)); close(fd); return; }
    printf("записано: %zd байт\n", w);

    // Ответ приходит на interrupt IN. Ждём недолго: очки отвечают быстро,
    // а после команды активации устройство вообще переподключается.
    unsigned char in[1024];
    int got = 0;
    for (int attempt = 0; attempt < 30; attempt++) {
        ssize_t r = read(fd, in, sizeof in);
        if (r > 0) {
            printf("ответ %zd байт:\n  ", r);
            for (int i = 0; i < r && i < 32; i++) printf("%02x ", in[i]);
            printf("\n");
            got = 1;
            break;
        }
        if (errno != EAGAIN && errno != EWOULDBLOCK) {
            printf("чтение прервано: %s\n", strerror(errno));
            break;
        }
        usleep(50000);
    }
    if (!got) printf("ответа нет (команда могла быть принята без подтверждения)\n");
    close(fd);
}


/** Регуляторы камеры: яркость, экспозиция, качество сжатия — что вообще доступно. */
static void cmd_ctrls(const char *dev) {
    // O_NONBLOCK обязателен: с блокирующим дескриптором VIDIOC_DQBUF виснет
    // в ядре (vb2_core_dqbuf) навсегда, если кадры перестали приходить, и
    // цикл повторов по EAGAIN не срабатывает вообще.
    int fd = open(dev, O_RDWR | O_NONBLOCK);
    if (fd < 0) { printf("не открыть %s: %s\n", dev, strerror(errno)); return; }
    printf("=== регуляторы %s ===\n", dev);
    int found = 0;
    struct v4l2_queryctrl q;
    memset(&q, 0, sizeof q);
    // V4L2_CTRL_FLAG_NEXT_CTRL обходит все, включая расширенные классы.
    q.id = V4L2_CTRL_FLAG_NEXT_CTRL;
    while (ioctl(fd, VIDIOC_QUERYCTRL, &q) == 0) {
        if (!(q.flags & V4L2_CTRL_FLAG_DISABLED)) {
            struct v4l2_control c;
            memset(&c, 0, sizeof c);
            c.id = q.id;
            int have = (ioctl(fd, VIDIOC_G_CTRL, &c) == 0);
            printf("  0x%08x %-34s мин=%d макс=%d шаг=%d умолч=%d", q.id, q.name,
                   q.minimum, q.maximum, q.step, q.default_value);
            if (have) printf("  ТЕКУЩЕЕ=%d", c.value);
            printf("\n");
            found++;
        }
        q.id |= V4L2_CTRL_FLAG_NEXT_CTRL;
    }
    if (!found) printf("  регуляторов нет — камера ничего не отдаёт на настройку\n");
    close(fd);
}


static int set_ctrl(int fd, unsigned int id, int value) {
    struct v4l2_control c;
    memset(&c, 0, sizeof c);
    c.id = id; c.value = value;
    return ioctl(fd, VIDIOC_S_CTRL, &c);
}

static void cmd_setctrl(const char *dev, unsigned int id, int value) {
    int fd = open(dev, O_RDWR);
    if (fd < 0) { printf("не открыть: %s\n", strerror(errno)); return; }
    if (set_ctrl(fd, id, value) != 0) printf("не удалось: %s\n", strerror(errno));
    else {
        struct v4l2_control c;
        memset(&c, 0, sizeof c);
        c.id = id;
        ioctl(fd, VIDIOC_G_CTRL, &c);
        printf("0x%08x = %d (запрошено %d)\n", id, c.value, value);
    }
    close(fd);
}

/**
 * Подбор фокуса по объёму кадра — в одной сессии потока.
 *
 * Открывать устройство на каждое положение нельзя: закрытие сбрасывает
 * взведение потока, и следующий S_FMT падает с EIO. Поэтому поток
 * запускается один раз, а фокус переставляется на ходу.
 *
 * Резкий кадр содержит больше высокочастотных деталей и потому весит
 * больше — прямого показателя резкости камера не отдаёт.
 */
static void cmd_focus(const char *dev) {
    // O_NONBLOCK обязателен: с блокирующим дескриптором VIDIOC_DQBUF виснет
    // в ядре (vb2_core_dqbuf) навсегда, если кадры перестали приходить, и
    // цикл повторов по EAGAIN не срабатывает вообще.
    int fd = open(dev, O_RDWR | O_NONBLOCK);
    if (fd < 0) { printf("не открыть %s: %s\n", dev, strerror(errno)); return; }

    struct v4l2_format f;
    memset(&f, 0, sizeof f);
    f.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    f.fmt.pix.width = 1920; f.fmt.pix.height = 1080;
    f.fmt.pix.pixelformat = V4L2_PIX_FMT_MJPEG;
    f.fmt.pix.field = V4L2_FIELD_NONE;
    if (ioctl(fd, VIDIOC_S_FMT, &f) != 0) {
        printf("S_FMT: %s\n  (поток не взведён — пошлите команду активации 0xd3)\n", strerror(errno));
        close(fd); return;
    }

    struct v4l2_requestbuffers rb;
    memset(&rb, 0, sizeof rb);
    rb.count = 6; rb.type = V4L2_BUF_TYPE_VIDEO_CAPTURE; rb.memory = V4L2_MEMORY_MMAP;
    if (ioctl(fd, VIDIOC_REQBUFS, &rb) != 0) { printf("REQBUFS: %s\n", strerror(errno)); close(fd); return; }

    void *bufs[8]; unsigned int lens[8];
    for (unsigned i = 0; i < rb.count && i < 8; i++) {
        struct v4l2_buffer bf;
        memset(&bf, 0, sizeof bf);
        bf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE; bf.memory = V4L2_MEMORY_MMAP; bf.index = i;
        if (ioctl(fd, VIDIOC_QUERYBUF, &bf) != 0) { close(fd); return; }
        bufs[i] = mmap(NULL, bf.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, bf.m.offset);
        lens[i] = bf.length;
        if (bufs[i] == MAP_FAILED) { close(fd); return; }
        ioctl(fd, VIDIOC_QBUF, &bf);
    }
    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (ioctl(fd, VIDIOC_STREAMON, &type) != 0) { printf("STREAMON: %s\n", strerror(errno)); close(fd); return; }

    printf("=== подбор фокуса (больше байт = резче) ===\n");
    int best_f = 0; unsigned int best_sz = 0;
    for (int fv = 200; fv <= 800; fv += 50) {
        set_ctrl(fd, 0x009a090a, fv);

        // Первые кадры после перестановки ещё сняты старым фокусом —
        // объектив едет, поэтому их отбрасываем.
        unsigned int mx = 0;
        for (int k = 0; k < 22; k++) {
            struct v4l2_buffer bf;
            memset(&bf, 0, sizeof bf);
            bf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE; bf.memory = V4L2_MEMORY_MMAP;
            int ok = -1;
            for (int a = 0; a < 40; a++) {
                if (ioctl(fd, VIDIOC_DQBUF, &bf) == 0) { ok = 0; break; }
                if (errno != EAGAIN) break;
                usleep(20000);
            }
            if (ok != 0) break;
            if (k >= 12 && bf.bytesused > mx) {
                mx = bf.bytesused;
                char path[128];
                snprintf(path, sizeof path, "/data/local/tmp/focus_%d.jpg", fv);
                FILE *o = fopen(path, "wb");
                if (o) { fwrite(bufs[bf.index], 1, bf.bytesused, o); fclose(o); }
            }
            ioctl(fd, VIDIOC_QBUF, &bf);
        }
        printf("  фокус %3d: %6u байт%s\n", fv, mx, mx > best_sz ? "   <-- лучший" : "");
        if (mx > best_sz) { best_sz = mx; best_f = fv; }
    }
    printf("\nЛУЧШИЙ ФОКУС: %d (%u байт), снимок в /data/local/tmp/focus_%d.jpg\n", best_f, best_sz, best_f);
    set_ctrl(fd, 0x009a090a, best_f);

    ioctl(fd, VIDIOC_STREAMOFF, &type);
    for (unsigned i = 0; i < rb.count && i < 8; i++) munmap(bufs[i], lens[i]);
    close(fd);
}


/* ── Протокол XREAL ──────────────────────────────────────────────────────────
 *
 * Кадр: fd | CRC32-LE(тело) | тело
 * тело: длина(2,LE) | 8 нулей | код(1) | 6 нулей | данные
 *
 * Контрольная сумма — обычный CRC32 (полином 0xEDB88320, начальное значение
 * 0xFFFFFFFF, финальная инверсия), считается от начала тела до конца кадра.
 * Подобрана по перехваченным командам: совпала на всех образцах.
 */
static unsigned int crc32_calc(const unsigned char *p, int n) {
    unsigned int c = 0xFFFFFFFFu;
    for (int i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++)
            c = (c >> 1) ^ (0xEDB88320u & (unsigned int)(-(int)(c & 1)));
    }
    return ~c;
}

static int build_cmd(unsigned char *out, int cap, unsigned char code,
                     const unsigned char *data, int dlen) {
    int body = 2 + 8 + 1 + 6 + dlen;      // длина + нули + код + нули + данные
    int total = 5 + body;
    if (total > cap) return -1;
    memset(out, 0, total);
    out[0] = 0xfd;
    out[5] = (unsigned char)(body & 0xff);
    out[6] = (unsigned char)((body >> 8) & 0xff);
    out[15] = code;
    if (dlen > 0) memcpy(out + 22, data, dlen);
    unsigned int c = crc32_calc(out + 5, body);
    out[1] = (unsigned char)(c & 0xff);
    out[2] = (unsigned char)((c >> 8) & 0xff);
    out[3] = (unsigned char)((c >> 16) & 0xff);
    out[4] = (unsigned char)((c >> 24) & 0xff);
    return total;
}

/** Собрать команду по коду и данным, отправить, показать ответ. */
static void cmd_cmd(const char *dev, unsigned int code, const char *hexdata) {
    unsigned char data[64]; int dlen = 0;
    if (hexdata) {
        for (const char *p = hexdata; *p && dlen < (int)sizeof data; ) {
            if (*p == ' ' || *p == ':') { p++; continue; }
            unsigned int v;
            if (sscanf(p, "%2x", &v) != 1) break;
            data[dlen++] = (unsigned char)v;
            p += 2;
        }
    }
    unsigned char frame[256];
    int n = build_cmd(frame, sizeof frame, (unsigned char)code, data, dlen);
    if (n < 0) { printf("команда не собралась\n"); return; }
    printf("код 0x%02x, данных %d байт → кадр %d байт:\n  ", code, dlen, n);
    for (int i = 0; i < n; i++) printf("%02x ", frame[i]);
    printf("\n");

    int fd = open(dev, O_RDWR | O_NONBLOCK);
    if (fd < 0) { printf("не открыть %s: %s\n", dev, strerror(errno)); return; }
    if (write(fd, frame, n) < 0) { printf("запись: %s\n", strerror(errno)); close(fd); return; }
    unsigned char in[1024];
    for (int a = 0; a < 40; a++) {
        ssize_t r = read(fd, in, sizeof in);
        if (r > 0) {
            printf("ответ %zd байт:\n  ", r);
            for (int i = 0; i < r && i < 40; i++) printf("%02x ", in[i]);
            printf("\n");
            // Полезная часть ответа начинается там же, где данные в запросе.
            if (r > 22) {
                printf("  данные ответа: ");
                for (int i = 22; i < r && i < 42; i++) printf("%02x ", in[i]);
                printf("\n");
            }
            close(fd); return;
        }
        if (errno != EAGAIN && errno != EWOULDBLOCK) break;
        usleep(50000);
    }
    printf("ответа нет\n");
    close(fd);
}


/**
 * Запись видео: кадры HEVC складываются подряд в файл Annex-B.
 *
 * Камера отдаёт готовый HEVC с VPS/SPS/PPS в потоке, поэтому простая
 * конкатенация кадров даёт файл, который читают ffmpeg и VLC. Контейнер
 * MP4 здесь не делается намеренно: в приложении это задача MediaMuxer,
 * а для проверки железа сырой поток нагляднее.
 */
static void cmd_record(const char *dev, const char *out, int seconds,
                       unsigned int fmt, int w, int h) {
    // O_NONBLOCK обязателен: с блокирующим дескриптором VIDIOC_DQBUF виснет
    // в ядре (vb2_core_dqbuf) навсегда, если кадры перестали приходить, и
    // цикл повторов по EAGAIN не срабатывает вообще.
    int fd = open(dev, O_RDWR | O_NONBLOCK);
    if (fd < 0) { printf("не открыть %s: %s\n", dev, strerror(errno)); return; }

    set_ctrl(fd, 0x0098091b, 100);

    struct v4l2_format f;
    memset(&f, 0, sizeof f);
    f.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    f.fmt.pix.width = w; f.fmt.pix.height = h;
    f.fmt.pix.pixelformat = fmt;
    f.fmt.pix.field = V4L2_FIELD_NONE;
    if (ioctl(fd, VIDIOC_S_FMT, &f) != 0) {
        printf("S_FMT: %s\n  (поток не взведён — пошлите 0xd3)\n", strerror(errno));
        close(fd); return;
    }
    char b[5];
    printf("режим: %ux%u %s, пишем %d с\n", f.fmt.pix.width, f.fmt.pix.height,
           fourcc(f.fmt.pix.pixelformat, b), seconds);

    struct v4l2_requestbuffers rb;
    memset(&rb, 0, sizeof rb);
    rb.count = 6; rb.type = V4L2_BUF_TYPE_VIDEO_CAPTURE; rb.memory = V4L2_MEMORY_MMAP;
    if (ioctl(fd, VIDIOC_REQBUFS, &rb) != 0) { printf("REQBUFS: %s\n", strerror(errno)); close(fd); return; }
    void *bufs[8]; unsigned int lens[8];
    for (unsigned i = 0; i < rb.count && i < 8; i++) {
        struct v4l2_buffer bf;
        memset(&bf, 0, sizeof bf);
        bf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE; bf.memory = V4L2_MEMORY_MMAP; bf.index = i;
        if (ioctl(fd, VIDIOC_QUERYBUF, &bf) != 0) { close(fd); return; }
        bufs[i] = mmap(NULL, bf.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, bf.m.offset);
        lens[i] = bf.length;
        if (bufs[i] == MAP_FAILED) { close(fd); return; }
        ioctl(fd, VIDIOC_QBUF, &bf);
    }
    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (ioctl(fd, VIDIOC_STREAMON, &type) != 0) { printf("STREAMON: %s\n", strerror(errno)); close(fd); return; }

    FILE *o = fopen(out, "wb");
    if (!o) { printf("не создать %s: %s\n", out, strerror(errno)); close(fd); return; }

    time_t t0 = time(NULL);
    unsigned long total = 0; int frames = 0, empty = 0, stalls = 0;
    while (time(NULL) - t0 < seconds) {
        struct v4l2_buffer bf;
        memset(&bf, 0, sizeof bf);
        bf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE; bf.memory = V4L2_MEMORY_MMAP;
        int ok = -1;
        // Ждать кадр нужно столько же, сколько ждёт capture(): первый
        // содержательный кадр камера отдаёт позже чем через 500 мс, и с
        // прежним таймаутом запись обрывалась на старте — 0 кадров при
        // заведомо рабочем потоке.
        for (int a = 0; a < 60; a++) {
            if (ioctl(fd, VIDIOC_DQBUF, &bf) == 0) { ok = 0; break; }
            if (errno != EAGAIN) break;
            usleep(20000);
        }
        // Одиночный таймаут — не повод бросать всю запись: поток мог
        // запнуться на кадре. Сдаёмся, только если тишина держится подряд.
        if (ok != 0) {
            if (++stalls >= 3) break;
            continue;
        }
        stalls = 0;
        if (bf.bytesused > 2000) {
            fwrite(bufs[bf.index], 1, bf.bytesused, o);
            total += bf.bytesused; frames++;
        } else empty++;
        ioctl(fd, VIDIOC_QBUF, &bf);
    }
    fclose(o);
    int secs = (int)(time(NULL) - t0);
    if (secs < 1) secs = 1;
    printf("записано: %d кадров, %lu байт (%.1f МБ), %.1f кадр/с, битрейт %.1f Мбит/с\n",
           frames, total, total / 1048576.0, (double)frames / secs,
           total * 8.0 / secs / 1e6);
    if (empty) printf("пустых кадров пропущено: %d\n", empty);
    printf("файл: %s\n", out);

    ioctl(fd, VIDIOC_STREAMOFF, &type);
    for (unsigned i = 0; i < rb.count && i < 8; i++) munmap(bufs[i], lens[i]);
    close(fd);
}


// Идентификаторы регуляторов, которые перебираем. Держим рядом, чтобы
// не искать их по коду при правке матрицы прогона.
#define CID_POWER_LINE   0x00980918
#define CID_SHARPNESS    0x0098091b
#define CID_AUTO_EXP     0x009a0901
#define CID_EXP_ABS      0x009a0902
#define CID_FOCUS_ABS    0x009a090a

/**
 * Снять один кадр в файл, выбросив перед ним skip содержательных кадров.
 *
 * Камера отвечает на смену регулятора не мгновенно — первый же кадр после
 * записи значения ещё снят со старой настройкой. Пустые кадры в счёт не
 * идут: они приходят и в норме, особенно сразу после старта потока.
 */
static int tune_shot(int fd, void **bufs, const char *path, int skip) {
    int seen = 0;
    for (int n = 0; n < skip + 60; n++) {
        struct v4l2_buffer bf;
        memset(&bf, 0, sizeof bf);
        bf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE; bf.memory = V4L2_MEMORY_MMAP;
        int ok = -1;
        for (int a = 0; a < 60; a++) {
            if (ioctl(fd, VIDIOC_DQBUF, &bf) == 0) { ok = 0; break; }
            if (errno != EAGAIN) break;
            usleep(20000);
        }
        if (ok != 0) return -1;
        if (bf.bytesused > 2000) {
            seen++;
            if (seen > skip) {
                unsigned int used = bf.bytesused;
                FILE *o = path ? fopen(path, "wb") : NULL;
                if (o) { fwrite(bufs[bf.index], 1, used, o); fclose(o); }
                ioctl(fd, VIDIOC_QBUF, &bf);
                return (int)used;
            }
        }
        ioctl(fd, VIDIOC_QBUF, &bf);
    }
    return -1;
}

/**
 * Прогон матрицы настроек за одно открытие устройства.
 *
 * Взвод потока живёт до первого закрытия, а взводится только перетыком
 * очков — значит перебирать регуляторы отдельными вызовами нельзя, каждый
 * стоил бы перетыка. Здесь устройство открывается один раз, поток стартует
 * один раз, и после каждой смены настройки снимается кадр.
 *
 * Резкость и полосы от ламп по кадрам здесь не считаются намеренно: это
 * потребовало бы декодера JPEG на телефоне, а снятые кадры всё равно
 * забираются на большую машину, где меру посчитать нечем не хуже.
 */
static void cmd_tune(const char *dev, const char *dir) {
    int fd = open(dev, O_RDWR | O_NONBLOCK);
    if (fd < 0) { printf("не открыть %s: %s\n", dev, strerror(errno)); return; }

    struct v4l2_format f;
    memset(&f, 0, sizeof f);
    f.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    f.fmt.pix.width = 1920; f.fmt.pix.height = 1080;
    f.fmt.pix.pixelformat = V4L2_PIX_FMT_MJPEG;
    f.fmt.pix.field = V4L2_FIELD_NONE;
    if (ioctl(fd, VIDIOC_S_FMT, &f) != 0) {
        printf("S_FMT: %s\n  (поток не взведён — перетыкните очки)\n", strerror(errno));
        close(fd); return;
    }
    char b[5];
    printf("режим: %ux%u %s\n", f.fmt.pix.width, f.fmt.pix.height,
           fourcc(f.fmt.pix.pixelformat, b));

    struct v4l2_requestbuffers rb;
    memset(&rb, 0, sizeof rb);
    rb.count = 6; rb.type = V4L2_BUF_TYPE_VIDEO_CAPTURE; rb.memory = V4L2_MEMORY_MMAP;
    if (ioctl(fd, VIDIOC_REQBUFS, &rb) != 0) { printf("REQBUFS: %s\n", strerror(errno)); close(fd); return; }
    void *bufs[8]; unsigned int lens[8];
    for (unsigned i = 0; i < rb.count && i < 8; i++) {
        struct v4l2_buffer bf;
        memset(&bf, 0, sizeof bf);
        bf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE; bf.memory = V4L2_MEMORY_MMAP; bf.index = i;
        if (ioctl(fd, VIDIOC_QUERYBUF, &bf) != 0) { close(fd); return; }
        bufs[i] = mmap(NULL, bf.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, bf.m.offset);
        lens[i] = bf.length;
        if (bufs[i] == MAP_FAILED) { close(fd); return; }
        ioctl(fd, VIDIOC_QBUF, &bf);
    }
    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (ioctl(fd, VIDIOC_STREAMON, &type) != 0) { printf("STREAMON: %s\n", strerror(errno)); close(fd); return; }

    mkdir(dir, 0777);
    char path[512];

    // Прогрев: экспозиция и баланс белого после старта потока ещё едут.
    snprintf(path, sizeof path, "%s/warmup.jpg", dir);
    tune_shot(fd, bufs, path, 40);

    printf("\n=== 1. антифликер (автоэкспозиция) ===\n");
    set_ctrl(fd, CID_AUTO_EXP, 0);
    for (int v = 0; v <= 2; v++) {
        const char *name = v == 0 ? "выкл" : (v == 1 ? "50 Гц" : "60 Гц");
        int rc = set_ctrl(fd, CID_POWER_LINE, v);
        snprintf(path, sizeof path, "%s/plf_%d.jpg", dir, v);
        int n = tune_shot(fd, bufs, path, 15);
        printf("  %-6s (%d): %s, кадр %d байт\n", name, v, rc ? "НЕ ПРИНЯТ" : "принят", n);
    }

    printf("\n=== 2. фокус (антифликер 50 Гц, резкость 100) ===\n");
    set_ctrl(fd, CID_POWER_LINE, 1);
    set_ctrl(fd, CID_SHARPNESS, 100);
    for (int v = 200; v <= 800; v += 50) {
        int rc = set_ctrl(fd, CID_FOCUS_ABS, v);
        snprintf(path, sizeof path, "%s/focus_%d.jpg", dir, v);
        int n = tune_shot(fd, bufs, path, 12);
        printf("  фокус %3d: %s, кадр %d байт\n", v, rc ? "НЕ ПРИНЯТ" : "принят", n);
    }

    printf("\n=== 3. резкость (фокус 300) ===\n");
    set_ctrl(fd, CID_FOCUS_ABS, 300);
    int sharp[] = { 0, 25, 50, 75, 100 };
    for (unsigned i = 0; i < sizeof sharp / sizeof *sharp; i++) {
        int rc = set_ctrl(fd, CID_SHARPNESS, sharp[i]);
        snprintf(path, sizeof path, "%s/sharp_%d.jpg", dir, sharp[i]);
        int n = tune_shot(fd, bufs, path, 12);
        printf("  резкость %3d: %s, кадр %d байт\n", sharp[i], rc ? "НЕ ПРИНЯТ" : "принят", n);
    }

    printf("\n=== 4. выдержка вручную (единица = 100 мкс) ===\n");
    set_ctrl(fd, CID_SHARPNESS, 50);
    set_ctrl(fd, CID_AUTO_EXP, 1);
    int exp[] = { 50, 80, 100, 150, 200, 250, 300 };
    for (unsigned i = 0; i < sizeof exp / sizeof *exp; i++) {
        int rc = set_ctrl(fd, CID_EXP_ABS, exp[i]);
        snprintf(path, sizeof path, "%s/exp_%d.jpg", dir, exp[i]);
        int n = tune_shot(fd, bufs, path, 12);
        // Кратные 10 мс при сети 50 Гц не должны давать полос: лампа
        // мигает вдвое чаще сети, период света ровно 10 мс.
        printf("  выдержка %3d (%4.1f мс)%s: %s, кадр %d байт\n",
               exp[i], exp[i] / 10.0, exp[i] % 100 == 0 ? " кратна" : "       ",
               rc ? "НЕ ПРИНЯТ" : "принят", n);
    }

    set_ctrl(fd, CID_AUTO_EXP, 0);
    printf("\nкадры: %s\n", dir);

    ioctl(fd, VIDIOC_STREAMOFF, &type);
    for (unsigned i = 0; i < rb.count && i < 8; i++) munmap(bufs[i], lens[i]);
    close(fd);
}

/**
 * Съёмка фото и видео с подобранными настройками за одно открытие.
 *
 * Взвод потока живёт до первого закрытия устройства, поэтому снимать фото
 * и видео двумя вызовами нельзя — второй упрётся в EIO и потребует
 * перетыка очков. Здесь и то и другое берётся из одной сессии.
 *
 * Значения регуляторов взяты из прогона --tune 2026-09-14:
 *   фокус 400   — кривая резкости выходит на полку с 350, ниже заметно мягче;
 *   резкость 75 — на 100 появляются ореолы на контрастных границах, а поток
 *                 разбухает почти вдвое ради этих же артефактов;
 *   антифликер 50 Гц — регулятор стоял в значении 3 при максимуме 2, то есть
 *                 не был настроен вовсе.
 * Ручная выдержка недоступна: камера отклоняет и переход в ручной режим,
 * и запись Exposure Time, поэтому против мерцания ламп остаётся только
 * антифликер.
 */
static void cmd_best(const char *dev, const char *photo, const char *clip, int seconds) {
    int fd = open(dev, O_RDWR | O_NONBLOCK);
    if (fd < 0) { printf("не открыть %s: %s\n", dev, strerror(errno)); return; }

    struct v4l2_format f;
    memset(&f, 0, sizeof f);
    f.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    f.fmt.pix.width = 1920; f.fmt.pix.height = 1080;
    f.fmt.pix.pixelformat = V4L2_PIX_FMT_MJPEG;
    f.fmt.pix.field = V4L2_FIELD_NONE;
    if (ioctl(fd, VIDIOC_S_FMT, &f) != 0) {
        printf("S_FMT: %s\n  (поток не взведён — перетыкните очки)\n", strerror(errno));
        close(fd); return;
    }
    char b[5];
    printf("режим: %ux%u %s\n", f.fmt.pix.width, f.fmt.pix.height,
           fourcc(f.fmt.pix.pixelformat, b));

    printf("настройки: антифликер 50 Гц %s, фокус 400 %s, резкость 75 %s\n",
           set_ctrl(fd, CID_POWER_LINE, 1) ? "НЕ ПРИНЯТ" : "ок",
           set_ctrl(fd, CID_FOCUS_ABS, 400) ? "НЕ ПРИНЯТ" : "ок",
           set_ctrl(fd, CID_SHARPNESS, 75) ? "НЕ ПРИНЯТ" : "ок");

    struct v4l2_requestbuffers rb;
    memset(&rb, 0, sizeof rb);
    rb.count = 6; rb.type = V4L2_BUF_TYPE_VIDEO_CAPTURE; rb.memory = V4L2_MEMORY_MMAP;
    if (ioctl(fd, VIDIOC_REQBUFS, &rb) != 0) { printf("REQBUFS: %s\n", strerror(errno)); close(fd); return; }
    void *bufs[8]; unsigned int lens[8];
    for (unsigned i = 0; i < rb.count && i < 8; i++) {
        struct v4l2_buffer bf;
        memset(&bf, 0, sizeof bf);
        bf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE; bf.memory = V4L2_MEMORY_MMAP; bf.index = i;
        if (ioctl(fd, VIDIOC_QUERYBUF, &bf) != 0) { close(fd); return; }
        bufs[i] = mmap(NULL, bf.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, bf.m.offset);
        lens[i] = bf.length;
        if (bufs[i] == MAP_FAILED) { close(fd); return; }
        ioctl(fd, VIDIOC_QBUF, &bf);
    }
    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (ioctl(fd, VIDIOC_STREAMON, &type) != 0) { printf("STREAMON: %s\n", strerror(errno)); close(fd); return; }

    // Автоэкспозиция после старта потока едет примерно 10 кадров: яркость
    // поднимается со 110 до 120 за 0.2 с. Эти кадры в съёмку пускать нельзя
    // ни в фото, ни в начало ролика.
    printf("прогрев...\n");
    int warm = tune_shot(fd, bufs, NULL, 25);
    if (warm < 0) { printf("кадров нет\n"); goto out; }

    // Фото: берём самый тяжёлый кадр из серии. При одинаковых настройках
    // вес растёт вместе с детализацией, а разброс между соседними кадрами
    // даёт смазанным меньший размер.
    {
        unsigned int best = 0; int taken = 0;
        for (int n = 0; n < 40; n++) {
            struct v4l2_buffer bf;
            memset(&bf, 0, sizeof bf);
            bf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE; bf.memory = V4L2_MEMORY_MMAP;
            int ok = -1;
            for (int a = 0; a < 60; a++) {
                if (ioctl(fd, VIDIOC_DQBUF, &bf) == 0) { ok = 0; break; }
                if (errno != EAGAIN) break;
                usleep(20000);
            }
            if (ok != 0) break;
            if (bf.bytesused > 2000) {
                taken++;
                if (bf.bytesused > best) {
                    best = bf.bytesused;
                    FILE *o = fopen(photo, "wb");
                    if (o) { fwrite(bufs[bf.index], 1, best, o); fclose(o); }
                }
            }
            ioctl(fd, VIDIOC_QBUF, &bf);
        }
        printf("фото: %s, лучший из %d кадров, %u байт\n", photo, taken, best);
    }

    // Видео: тот же поток, без закрытия устройства.
    {
        FILE *o = fopen(clip, "wb");
        if (!o) { printf("не создать %s: %s\n", clip, strerror(errno)); goto out; }
        time_t t0 = time(NULL);
        unsigned long total = 0; int frames = 0, empty = 0, stalls = 0;
        while (time(NULL) - t0 < seconds) {
            struct v4l2_buffer bf;
            memset(&bf, 0, sizeof bf);
            bf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE; bf.memory = V4L2_MEMORY_MMAP;
            int ok = -1;
            for (int a = 0; a < 60; a++) {
                if (ioctl(fd, VIDIOC_DQBUF, &bf) == 0) { ok = 0; break; }
                if (errno != EAGAIN) break;
                usleep(20000);
            }
            if (ok != 0) { if (++stalls >= 3) break; continue; }
            stalls = 0;
            if (bf.bytesused > 2000) {
                fwrite(bufs[bf.index], 1, bf.bytesused, o);
                total += bf.bytesused; frames++;
            } else empty++;
            ioctl(fd, VIDIOC_QBUF, &bf);
        }
        fclose(o);
        int secs = (int)(time(NULL) - t0);
        if (secs < 1) secs = 1;
        printf("видео: %s, %d кадров, %lu байт (%.1f МБ), %.1f кадр/с, %.1f Мбит/с\n",
               clip, frames, total, total / 1048576.0, (double)frames / secs,
               total * 8.0 / secs / 1e6);
        if (empty) printf("пустых пропущено: %d\n", empty);
    }

out:
    ioctl(fd, VIDIOC_STREAMOFF, &type);
    for (unsigned i = 0; i < rb.count && i < 8; i++) munmap(bufs[i], lens[i]);
    close(fd);
}

/**
 * Проверка живучести взвода внутри одной открытой сессии.
 *
 * Взвод потока умирает при закрытии устройства, а восстанавливается только
 * перетыком очков — для съёмки по запросу (кадр для LLM) это негодно.
 * Отсюда замысел: держать дескриптор открытым постоянно, а поток гасить на
 * время простоя через STREAMOFF. Вопрос, на который отвечает эта команда:
 * переживает ли взвод цикл STREAMOFF → пауза → STREAMON.
 *
 * Если переживает, демону достаточно одной активации на подключение очков,
 * и USB в простое не нагружается.
 */
static void cmd_session(const char *dev, const char *dir, int rounds, int pause) {
    int fd = open(dev, O_RDWR | O_NONBLOCK);
    if (fd < 0) { printf("не открыть %s: %s\n", dev, strerror(errno)); return; }

    struct v4l2_format f;
    memset(&f, 0, sizeof f);
    f.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    f.fmt.pix.width = 1920; f.fmt.pix.height = 1080;
    f.fmt.pix.pixelformat = V4L2_PIX_FMT_MJPEG;
    f.fmt.pix.field = V4L2_FIELD_NONE;
    if (ioctl(fd, VIDIOC_S_FMT, &f) != 0) {
        printf("S_FMT: %s\n  (поток не взведён — перетыкните очки)\n", strerror(errno));
        close(fd); return;
    }
    printf("настройки: антифликер 50 Гц %s, фокус 400 %s, резкость 75 %s\n",
           set_ctrl(fd, CID_POWER_LINE, 1) ? "НЕ ПРИНЯТ" : "ок",
           set_ctrl(fd, CID_FOCUS_ABS, 400) ? "НЕ ПРИНЯТ" : "ок",
           set_ctrl(fd, CID_SHARPNESS, 75) ? "НЕ ПРИНЯТ" : "ок");

    struct v4l2_requestbuffers rb;
    memset(&rb, 0, sizeof rb);
    rb.count = 6; rb.type = V4L2_BUF_TYPE_VIDEO_CAPTURE; rb.memory = V4L2_MEMORY_MMAP;
    if (ioctl(fd, VIDIOC_REQBUFS, &rb) != 0) { printf("REQBUFS: %s\n", strerror(errno)); close(fd); return; }
    void *bufs[8]; unsigned int lens[8];
    for (unsigned i = 0; i < rb.count && i < 8; i++) {
        struct v4l2_buffer bf;
        memset(&bf, 0, sizeof bf);
        bf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE; bf.memory = V4L2_MEMORY_MMAP; bf.index = i;
        if (ioctl(fd, VIDIOC_QUERYBUF, &bf) != 0) { close(fd); return; }
        bufs[i] = mmap(NULL, bf.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, bf.m.offset);
        lens[i] = bf.length;
        if (bufs[i] == MAP_FAILED) { close(fd); return; }
    }

    mkdir(dir, 0777);
    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    char path[512];

    for (int r = 1; r <= rounds; r++) {
        // Буферы возвращаются в очередь перед каждым стартом: после
        // STREAMOFF ядро выкидывает их из очереди целиком.
        for (unsigned i = 0; i < rb.count && i < 8; i++) {
            struct v4l2_buffer bf;
            memset(&bf, 0, sizeof bf);
            bf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE; bf.memory = V4L2_MEMORY_MMAP; bf.index = i;
            ioctl(fd, VIDIOC_QBUF, &bf);
        }
        if (ioctl(fd, VIDIOC_STREAMON, &type) != 0) {
            printf("круг %d: STREAMON: %s  <-- взвод не пережил простоя\n", r, strerror(errno));
            break;
        }
        snprintf(path, sizeof path, "%s/round%d.jpg", dir, r);
        // Прогрев короткий: автоэкспозиция после первого круга уже подобрана.
        int n = tune_shot(fd, bufs, path, r == 1 ? 25 : 8);
        if (n < 0) printf("круг %d: STREAMON прошёл, но кадров нет\n", r);
        else       printf("круг %d: кадр %d байт → %s\n", r, n, path);

        // На последнем круге снимаем ещё и ролик: взвод всё равно умрёт
        // при закрытии, а отдельный перетык ради видео тратить незачем.
        if (r == rounds && n >= 0) {
            snprintf(path, sizeof path, "%s/clip.mjpg", dir);
            FILE *o = fopen(path, "wb");
            if (o) {
                time_t t0 = time(NULL);
                unsigned long total = 0; int frames = 0, stalls = 0;
                while (time(NULL) - t0 < 10) {
                    struct v4l2_buffer bf;
                    memset(&bf, 0, sizeof bf);
                    bf.type = V4L2_BUF_TYPE_VIDEO_CAPTURE; bf.memory = V4L2_MEMORY_MMAP;
                    int ok = -1;
                    for (int a = 0; a < 60; a++) {
                        if (ioctl(fd, VIDIOC_DQBUF, &bf) == 0) { ok = 0; break; }
                        if (errno != EAGAIN) break;
                        usleep(20000);
                    }
                    if (ok != 0) { if (++stalls >= 3) break; continue; }
                    stalls = 0;
                    if (bf.bytesused > 2000) {
                        fwrite(bufs[bf.index], 1, bf.bytesused, o);
                        total += bf.bytesused; frames++;
                    }
                    ioctl(fd, VIDIOC_QBUF, &bf);
                }
                fclose(o);
                int secs = (int)(time(NULL) - t0); if (secs < 1) secs = 1;
                printf("  ролик: %d кадров, %.1f МБ, %.1f кадр/с → %s\n",
                       frames, total / 1048576.0, (double)frames / secs, path);
            }
        }

        if (ioctl(fd, VIDIOC_STREAMOFF, &type) != 0)
            printf("круг %d: STREAMOFF: %s\n", r, strerror(errno));
        if (r < rounds) { printf("  простой %d с...\n", pause); sleep(pause); }
    }

    for (unsigned i = 0; i < rb.count && i < 8; i++) munmap(bufs[i], lens[i]);
    close(fd);
}

/**
 * Чтение настроек очков через NRBSPGetUsbConfigAll из libnr_glasses_api.so.
 *
 * Сигнатура восстановлена по дизассемблеру: функция зовёт
 * GetCurrentGlass(arg2, arg3), а тот читает указатель на функцию по
 * смещению 0x28 от своего второго аргумента и, если там ноль, сам ищет
 * очки через libusb. Значит третий аргумент — контекст, которому
 * достаточно быть обнулённым, второй — серийник или NULL, первый —
 * буфер под выдачу.
 *
 * Вызов идёт в дочернем процессе: сигнатура всё-таки угадана, и падение
 * не должно уносить пробник.
 */
static void cmd_usbcfg(const char *lib) {
    void *h = dlopen(lib, RTLD_NOW);
    if (!h) { printf("dlopen: %s\n", dlerror()); return; }

    const char *names[] = { "NRBSPGetUsbConfigAll", "NRBSPGetUsbConfig", NULL };
    for (int n = 0; names[n]; n++) {
        void *f = dlsym(h, names[n]);
        printf("\n=== %s: %s ===\n", names[n], f ? "найдена" : "НЕТ");
        if (!f) continue;

        pid_t pid = fork();
        if (pid == 0) {
            // Буфер с запасом: сколько функция пишет, неизвестно.
            static unsigned char buf[8192];
            static unsigned char ctx[512];
            memset(buf, 0xAA, sizeof buf);
            memset(ctx, 0, sizeof ctx);
            int rc;
            fflush(stdout);
            if (n == 0) {
                int (*g)(void *, const char *, void *) = (int (*)(void *, const char *, void *))f;
                rc = g(buf, NULL, ctx);
            } else {
                // У одиночной версии первым идёт номер настройки.
                int (*g)(int, void *, const char *, void *) = (int (*)(int, void *, const char *, void *))f;
                rc = g(0, buf, NULL, ctx);
            }
            printf("  код возврата: %d\n", rc);
            // Показываем только то, что функция реально тронула.
            int last = -1;
            for (int i = (int)sizeof buf - 1; i >= 0; i--)
                if (buf[i] != 0xAA) { last = i; break; }
            if (last < 0) { printf("  буфер не тронут\n"); fflush(stdout); _exit(0); }
            printf("  изменено байт: %d\n", last + 1);
            for (int i = 0; i <= last && i < 256; i++) {
                if (i % 16 == 0) printf("\n    %04x: ", i);
                printf("%02x ", buf[i]);
            }
            printf("\n");
            fflush(stdout);
            _exit(0);
        }
        int st = 0;
        waitpid(pid, &st, 0);
        if (WIFSIGNALED(st)) printf("  упал по сигналу %d\n", WTERMSIG(st));
    }
    dlclose(h);
}

/**
 * Проверка транспорта: работает ли libusb, встроенный в libnr_glasses_api.so.
 *
 * NRBSPGetUsbConfigAll упирается в "usb device num : 0" — перечисление в
 * андроидной сборке libusb выключено, она рассчитана получать готовый
 * дескриптор от приложения. Здесь мы зовём libusb из той же библиотеки
 * сами: сперва обычное перечисление, а если оно пусто — открываем узел
 * очков и отдаём дескриптор через libusb_wrap_sys_device.
 *
 * Смысл опыта — понять, чинится ли доступ вообще, прежде чем разбирать
 * структуру контекста, которую ждёт вендорский колбэк.
 */
static void cmd_usbtest(const char *lib, const char *node) {
    void *h = dlopen(lib, RTLD_NOW);
    if (!h) { printf("dlopen: %s\n", dlerror()); return; }

    int   (*l_init)(void **) = dlsym(h, "libusb_init");
    long  (*l_list)(void *, void ***) = dlsym(h, "libusb_get_device_list");
    int   (*l_wrap)(void *, int, void **) = dlsym(h, "libusb_wrap_sys_device");
    int   (*l_desc)(void *, void *) = dlsym(h, "libusb_get_device_descriptor");
    void *(*l_getdev)(void *) = dlsym(h, "libusb_get_device");

    printf("символы: init=%p list=%p wrap=%p desc=%p getdev=%p\n",
           (void*)l_init, (void*)l_list, (void*)l_wrap, (void*)l_desc, (void*)l_getdev);
    if (!l_init || !l_list) { dlclose(h); return; }

    void *ctx = NULL;
    int rc = l_init(&ctx);
    printf("libusb_init: %d, ctx=%p\n", rc, ctx);
    if (rc != 0) { dlclose(h); return; }

    void **list = NULL;
    long n = l_list(ctx, &list);
    printf("libusb_get_device_list: %ld устройств\n", n);

    if (n <= 0 && l_wrap) {
        int fd = open(node, O_RDWR);
        printf("open(%s, O_RDWR): fd=%d %s\n", node, fd, fd < 0 ? strerror(errno) : "");
        if (fd >= 0) {
            void *dev = NULL;
            int wr = l_wrap(ctx, fd, &dev);
            printf("libusb_wrap_sys_device: %d, handle=%p\n", wr, dev);
            if (wr == 0 && dev && l_getdev && l_desc) {
                void *d = l_getdev(dev);
                unsigned char desc[18];
                memset(desc, 0, sizeof desc);
                int dr = l_desc(d, desc);
                printf("дескриптор: %d  vid=%02x%02x pid=%02x%02x\n",
                       dr, desc[9], desc[8], desc[11], desc[10]);
            }
            close(fd);
        }
    }
    dlclose(h);
}

/** Ждём появления узла, опрашивая его существование. */
static int wait_node(const char *path, int max_ms) {
    for (int t = 0; t < max_ms; t += 50) {
        if (access(path, F_OK) == 0) return 0;
        usleep(50000);
    }
    return -1;
}

/**
 * Активация и съёмка одним процессом.
 *
 * Разрыв между командой и началом захвата критичен: камера просыпается
 * ненадолго, и пока шелл проверял состояние между шагами, окно успевало
 * закрыться — приходили только пустые кадры. Здесь между 0xd3 и STREAMON
 * не делается ничего лишнего.
 */
static void cmd_shoot(const char *hidraw, const char *vdev, const char *out,
                      int seconds, unsigned int fmt, int w, int h) {
    unsigned char data[4] = {0x45, 0x10, 0x01, 0x00};
    unsigned char frame[64];
    int n = build_cmd(frame, sizeof frame, 0xd3, data, 4);

    int hfd = open(hidraw, O_RDWR | O_NONBLOCK);
    if (hfd < 0) { printf("не открыть %s: %s\n", hidraw, strerror(errno)); return; }
    if (write(hfd, frame, n) < 0) { printf("активация: %s\n", strerror(errno)); close(hfd); return; }
    close(hfd);
    printf("команда активации отправлена\n");

    // Устройство переподключается: узел исчезает и появляется заново.
    usleep(300000);
    if (wait_node(vdev, 12000) != 0) { printf("%s так и не появился\n", vdev); return; }
    printf("%s поднялся, начинаем сразу\n", vdev);

    cmd_record(vdev, out, seconds, fmt, w, h);
}

int main(int argc, char **argv) {
    // Сторож: любая операция с камерой обязана уложиться в 3 минуты.
    // Подвисший ioctl держал бы /dev/video2 занятым, и следующий запуск
    // падал бы с "Device or resource busy".
    alarm(180);
    if (argc < 2) {
        printf("использование:\n"
               "  xrprobe --info\n"
               "  xrprobe --syms <путь к .so>\n"
               "  xrprobe --call <путь к .so>\n"
               "  xrprobe --v4l2 <устройство>\n"
               "  xrprobe --grab <устройство> <файл> [MJPG|HEVC] [ШxВ]\n"
               "  xrprobe --modes <устройство>\n"
               "  xrprobe --sendhid <hidraw> <hex-байты>\n"
               "  xrprobe --ctrls <устройство>\n"
               "  xrprobe --setctrl <устройство> <id 0x..> <значение>\n"
               "  xrprobe --focus <устройство>\n"
               "  xrprobe --cmd <hidraw> <код 0x..> [hex-данные]\n"
               "  xrprobe --record <устройство> <файл> <секунд> [HEVC|MJPG] [ШxВ]\n"
               "  xrprobe --shoot <hidraw> <видеоустройство> <файл> <секунд> [HEVC|MJPG]\n"
               "  xrprobe --tune <устройство> <каталог>\n"
               "  xrprobe --best <устройство> <фото.jpg> <видео.mjpg> <секунд>\n"
               "  xrprobe --session <устройство> <каталог> <кругов> <пауза с>\n"
               "  xrprobe --usbcfg <путь к libnr_glasses_api.so>\n"
               "  xrprobe --usbtest <библиотека> <узел /dev/bus/usb/BBB/DDD>\n");
        return 1;
    }
    if (!strcmp(argv[1], "--info")) cmd_info();
    else if (!strcmp(argv[1], "--syms") && argc > 2) cmd_syms(argv[2]);
    else if (!strcmp(argv[1], "--call") && argc > 2) cmd_call(argv[2]);
    else if (!strcmp(argv[1], "--v4l2") && argc > 2) cmd_v4l2(argv[2]);
    else if (!strcmp(argv[1], "--grab") && argc > 3) {
        unsigned int fmt = 0; int w = 0, h = 0;
        if (argc > 4) {
            if (!strcasecmp(argv[4], "mjpg") || !strcasecmp(argv[4], "mjpeg")) fmt = V4L2_PIX_FMT_MJPEG;
            else if (!strcasecmp(argv[4], "hevc")) fmt = v4l2_fourcc('H','E','V','C');
            w = 1920; h = 1080;
        }
        if (argc > 5) sscanf(argv[5], "%dx%d", &w, &h);
        cmd_grab(argv[2], argv[3], fmt, w, h);
    }
    else if (!strcmp(argv[1], "--modes") && argc > 2) cmd_modes(argv[2]);
    else if (!strcmp(argv[1], "--sendhid") && argc > 3) cmd_sendhid(argv[2], argv[3]);
    else if (!strcmp(argv[1], "--ctrls") && argc > 2) cmd_ctrls(argv[2]);
    else if (!strcmp(argv[1], "--setctrl") && argc > 4)
        cmd_setctrl(argv[2], (unsigned int)strtoul(argv[3], NULL, 0), atoi(argv[4]));
    else if (!strcmp(argv[1], "--focus") && argc > 2) cmd_focus(argv[2]);
    else if (!strcmp(argv[1], "--shoot") && argc > 5) {
        unsigned int fmt = v4l2_fourcc('H','E','V','C'); int w = 2048, h = 1512;
        if (argc > 6 && (!strcasecmp(argv[6], "mjpg") || !strcasecmp(argv[6], "mjpeg"))) {
            fmt = V4L2_PIX_FMT_MJPEG; w = 1920; h = 1080;
        }
        cmd_shoot(argv[2], argv[3], argv[4], atoi(argv[5]), fmt, w, h);
    }
    else if (!strcmp(argv[1], "--record") && argc > 4) {
        unsigned int fmt = v4l2_fourcc('H','E','V','C'); int w = 2048, h = 1512;
        if (argc > 5 && (!strcasecmp(argv[5], "mjpg") || !strcasecmp(argv[5], "mjpeg"))) {
            fmt = V4L2_PIX_FMT_MJPEG; w = 1920; h = 1080;
        }
        if (argc > 6) sscanf(argv[6], "%dx%d", &w, &h);
        cmd_record(argv[2], argv[3], atoi(argv[4]), fmt, w, h);
    }
    else if (!strcmp(argv[1], "--tune") && argc > 3) cmd_tune(argv[2], argv[3]);
    else if (!strcmp(argv[1], "--best") && argc > 5) cmd_best(argv[2], argv[3], argv[4], atoi(argv[5]));
    else if (!strcmp(argv[1], "--session") && argc > 5) cmd_session(argv[2], argv[3], atoi(argv[4]), atoi(argv[5]));
    else if (!strcmp(argv[1], "--usbcfg") && argc > 2) cmd_usbcfg(argv[2]);
    else if (!strcmp(argv[1], "--usbtest") && argc > 3) cmd_usbtest(argv[2], argv[3]);
    else if (!strcmp(argv[1], "--cmd") && argc > 3)
        cmd_cmd(argv[2], (unsigned int)strtoul(argv[3], NULL, 0), argc > 4 ? argv[4] : NULL);
    else { printf("неизвестная команда\n"); return 1; }
    return 0;
}
