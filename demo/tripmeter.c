/*
 * tripmeter: a small instrument-cluster program to try Thaw on.
 *
 * It is an ordinary QNX program and knows nothing about Thaw:
 *
 *   - a "physics" thread woken 50 times a second by a timer pulse on its own
 *     channel (timer_create + MsgReceive) moves a simulated car along,
 *   - a "logger" thread appends one line per second to a log file,
 *   - the main thread redraws a text dashboard ten times a second,
 *   - a mutex guards the shared state.
 *
 * The only unusual thing it does is look at its own process id and host
 * name on every tick: when they change although the program never
 * restarted, it has been frozen and thawed, and it says so on screen. It
 * also says so when it got no tick for a second or more and is still the
 * same process: then it was held still and let go again.
 *
 *   tripmeter [LOGFILE]          (default /tmp/trip.log)
 */
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/neutrino.h>
#include <sys/siginfo.h>

#define TICK_HZ   50
#define TICK_CODE (_PULSE_CODE_MINAVAIL + 7)

static struct {
    pthread_mutex_t lock;
    long   ticks;               /* simulation time, in 1/50 s */
    double speed, rpm, odo_km, fuel, coolant;
    int    gear;
    long   log_lines;
    char   log_last[96];
    pid_t  pid;
    char   host[64];
    int    moves, holds;
    double last_gap;            /* seconds without a tick around the last move, by the wall clock */
    char   move_note[200], hold_note[80];
    double last_tick_at;        /* wall clock of the previous tick */
    double last_tick_mono;      /* and the clock that nobody sets: for a pause without a move */
} car = { .lock = PTHREAD_MUTEX_INITIALIZER, .fuel = 68.0 };

static const char *log_path = "/tmp/trip.log";

static double clock_s(clockid_t id) {
    struct timespec ts;
    clock_gettime(id, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

/* Called with the lock held, once per tick. */
static void drive_one_tick(void) {
    char host[64] = "?";
    pid_t pid = getpid();
    double now = clock_s(CLOCK_REALTIME), mono = clock_s(CLOCK_MONOTONIC), t;
    gethostname(host, sizeof host - 1);

    if (car.pid && (pid != car.pid || strcmp(host, car.host) != 0)) {
        car.moves++;
        int n = snprintf(car.move_note, sizeof car.move_note, "%s pid %d -> %s pid %d", car.host, (int)car.pid, host, (int)pid);
        /* the two readings may come from the clocks of two machines */
        car.last_gap = now - car.last_tick_at;
        if (car.last_gap >= 0) snprintf(car.move_note + n, sizeof car.move_note - n, ", frozen for %.1f s", car.last_gap);
    } else if (car.pid && mono - car.last_tick_mono >= 1.0) {
        car.holds++;
        snprintf(car.hold_note, sizeof car.hold_note, "%.1f s on %s", mono - car.last_tick_mono, host);
    }
    car.pid = pid;
    snprintf(car.host, sizeof car.host, "%s", host);
    car.last_tick_at = now;
    car.last_tick_mono = mono;

    car.ticks++;
    t = car.ticks / (double)TICK_HZ;
    car.speed = 72.0 + 46.0 * sin(t / 9.0) + 14.0 * sin(t / 2.3);
    if (car.speed < 0) car.speed = 0;
    car.gear = car.speed < 18 ? 1 : car.speed < 38 ? 2 : car.speed < 62 ? 3 : car.speed < 92 ? 4 : 5;
    static const double top[] = { 0, 30, 55, 85, 120, 170 };
    car.rpm = 900.0 + 3600.0 * car.speed / top[car.gear];
    car.odo_km += car.speed / 3600.0 / TICK_HZ;
    car.fuel = 68.0 - car.odo_km * 1.4;
    if (car.fuel < 3) car.fuel = 3;
    car.coolant = 88.0 + 4.0 * sin(t / 31.0);
}

static void *physics(void *arg) {
    struct sigevent ev;
    struct itimerspec period = { { 0, 1000000000L / TICK_HZ }, { 0, 1000000000L / TICK_HZ } };
    timer_t timer;
    (void)arg;
    pthread_setname_np(pthread_self(), "physics");
    int chid = ChannelCreate(0);
    int coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
    SIGEV_PULSE_INIT(&ev, coid, SIGEV_PULSE_PRIO_INHERIT, TICK_CODE, 0);
    if (chid == -1 || coid == -1 || timer_create(CLOCK_MONOTONIC, &ev, &timer) == -1 ||
        timer_settime(timer, 0, &period, NULL) == -1) {
        perror("tripmeter: timer");
        exit(1);
    }
    for (;;) {
        struct _pulse pulse;
        if (MsgReceive(chid, &pulse, sizeof pulse, NULL) != 0 || pulse.code != TICK_CODE) continue;
        pthread_mutex_lock(&car.lock);
        drive_one_tick();
        pthread_mutex_unlock(&car.lock);
    }
    return NULL;
}

static void *logger(void *arg) {
    struct timespec second = { 1, 0 };
    (void)arg;
    pthread_setname_np(pthread_self(), "logger");
    int fd = open(log_path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd == -1) { perror(log_path); exit(1); }
    for (;;) {
        char line[160];
        nanosleep(&second, NULL);
        pthread_mutex_lock(&car.lock);
        long s = car.ticks / TICK_HZ;
        int n = snprintf(line, sizeof line, "seq=%ld trip=%02ld:%02ld:%02ld odo=%.3f km speed=%.0f km/h host=%s pid=%d\n",
                         car.log_lines + 1, s / 3600, s / 60 % 60, s % 60, car.odo_km, car.speed, car.host, (int)car.pid);
        pthread_mutex_unlock(&car.lock);
        if (write(fd, line, n) == n) {
            pthread_mutex_lock(&car.lock);
            car.log_lines++;
            snprintf(car.log_last, sizeof car.log_last, "%.*s", (int)(strcspn(line, " ") + 0), line);
            pthread_mutex_unlock(&car.lock);
        }
    }
    return NULL;
}

static int bar(char *out, double value, double full) {
    int width = 44, filled = (int)(value / full * width + 0.5), n = 0;
    if (filled > width) filled = width;
    if (filled < 0) filled = 0;
    out[n++] = '[';
    for (int i = 0; i < width; i++) out[n++] = i < filled ? '#' : '.';
    out[n++] = ']';
    out[n] = 0;
    return n;
}

int main(int argc, char **argv) {
    pthread_t th;
    struct timespec frame = { 0, 100 * 1000000L };
    int fancy = isatty(STDOUT_FILENO), frames = 0;
    if (argc > 1) log_path = argv[1];
    pthread_create(&th, NULL, physics, NULL);
    pthread_create(&th, NULL, logger, NULL);
    if (fancy) (void)!write(STDOUT_FILENO, "\033[2J", 4);

    for (;;) {
        char buf[2400], b1[64], b2[64];
        int n = 0;
        nanosleep(&frame, NULL);
        pthread_mutex_lock(&car.lock);
        long s = car.ticks / TICK_HZ;
        if (!fancy) {
            /* not a terminal: one plain line per second */
            if (++frames % 10 == 0)
                n = snprintf(buf, sizeof buf, "tripmeter host=%s pid=%d ticks=%ld odo=%.3f log=%ld moves=%d gap=%.2f holds=%d\n",
                             car.host, (int)car.pid, car.ticks, car.odo_km, car.log_lines, car.moves, car.last_gap, car.holds);
        } else {
            bar(b1, car.speed, 160.0);
            bar(b2, car.rpm, 6000.0);
#define LINE(...) n += snprintf(buf + n, sizeof buf - n, __VA_ARGS__), n += snprintf(buf + n, sizeof buf - n, "\033[K\r\n")
            n += snprintf(buf + n, sizeof buf - n, "\033[H");
            LINE("\033[7m  TRIPMETER %30s running on %-8s pid %-9d\033[0m", "", car.host, (int)car.pid);
            LINE(" ");
            LINE("   speed   \033[32m%s\033[0m  %3.0f km/h", b1, car.speed);
            LINE("   rpm     \033[33m%s\033[0m  %4.0f", b2, car.rpm);
            LINE(" ");
            LINE("   gear %d          fuel %4.1f %%          coolant %3.0f C", car.gear, car.fuel, car.coolant);
            LINE("   odometer  %8.3f km      trip time  %02ld:%02ld:%02ld      ticks %ld", car.odo_km, s / 3600, s / 60 % 60,
                 s % 60, car.ticks);
            LINE("   log       %s   %ld lines written, last %s", log_path, car.log_lines, car.log_last);
            LINE(" ");
            LINE("   This process started %02ld:%02ld:%02ld ago and has not been restarted since.", s / 3600, s / 60 % 60, s % 60);
            if (car.moves) {
                LINE("   \033[1;36mIt has been frozen and thawed %d time(s). Last:\033[0m", car.moves);
                LINE("   \033[1;36m%s\033[0m", car.move_note);
            } else {
                LINE("   It has not been moved yet.");
                LINE(" ");
            }
            if (car.holds)
                LINE("   \033[1;33mHeld still %d time(s) and let go again, the same process. Last: %s\033[0m", car.holds, car.hold_note);
            else
                LINE(" ");
            LINE(" ");
#undef LINE
        }
        pthread_mutex_unlock(&car.lock);
        if (n > 0) (void)!write(STDOUT_FILENO, buf, n);
    }
}
