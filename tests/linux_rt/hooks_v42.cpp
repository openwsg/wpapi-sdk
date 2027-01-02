// Exercise the interposer through real dynamically linked calls in a child process.
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <malloc.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <sys/epoll.h>
#include <sys/mman.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <x86intrin.h>

static constexpr size_t kHookCount = 37;

using Callback = void (*)(const void *, int64_t, int64_t, void *, int64_t,
                          void *, const void *, void *, void *, const void *);
extern "C" {
void sf_rt_reset();
void sf_rt_set_phase(int);
void sf_rt_arm(int);
void sf_rt_get_phase_counts(int, uint64_t *, size_t);
uint64_t sf_rt_tsc_khz();
uint64_t sf_rt_call_process_timed(Callback, const void *, int64_t, int64_t, void *, int64_t,
                                  void *, const void *, void *, void *, const void *, uint32_t *, uint64_t *);
}

static void check(bool ok, const char *what) {
    if (!ok) {
        fprintf(stderr, "probe failed: %s\n", what);
        exit(1);
    }
}

// Print by name so that Python checks the actual counter ABI, including its order.
template<class Fn>
static void run(const char *name, Fn fn) {
    sf_rt_reset();
    sf_rt_set_phase(2);
    sf_rt_arm(1);
    fn();
    sf_rt_arm(0);
    sched_yield();  // calls outside the armed section do not count
    uint64_t counts[kHookCount];
    sf_rt_get_phase_counts(1, counts, kHookCount);
    for (auto count : counts) check(count == 0, "wrong phase");
    sf_rt_get_phase_counts(2, counts, kHookCount);
    printf("%s", name);
    for (auto count : counts) printf(" %llu", static_cast<unsigned long long>(count));
    puts("");
}

static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static bool ready;

static void *wake(void *) {
    pthread_mutex_lock(&mutex);
    sched_yield();  // this thread must not affect the audited thread's counts
    ready = true;
    pthread_cond_signal(&cond);
    pthread_mutex_unlock(&mutex);
    return nullptr;
}

static void process(const void *, int64_t, int64_t frames, void *out, int64_t,
                    void *, const void *, void *, void *, const void *) {
    *static_cast<uint32_t *>(out) = _mm_getcsr();
    if (frames == 1) _mm_setcsr(_mm_getcsr() ^ 0x8041u);
    else usleep(2000);
}

static void test_timer() {
    sf_rt_reset();
    const uint64_t khz = sf_rt_tsc_khz();
    check(khz > 0, "TSC calibration");
    uint32_t saved = _mm_getcsr(), caller = saved | 0x8040u;
    _mm_setcsr(caller);
    uint32_t seen = 0, delta = 0;
    uint64_t cpu = 0;
    auto timed = [&](int frames, uint32_t *leak) {
        auto result = sf_rt_call_process_timed(process, nullptr, 0, frames, &seen, 1,
                                              nullptr, nullptr, nullptr, nullptr, nullptr, leak, &cpu);
        check(_mm_getcsr() == caller, "host MXCSR not restored");
        check(seen == (leak ? caller & ~0x8040u : caller), "callback MXCSR on entry");
        check(result > 0 && cpu > 0 && cpu % 3 == 0, "non-positive callback time");
        return result;
    };
    timed(1, nullptr);
    timed(1, &delta);
    check(delta == 0x8041u, "lost MXCSR leak");
    auto elapsed = timed(8, &delta);
    check(!delta && elapsed >= khz * 19 / 10, "2ms callback too short or bad MXCSR");
    check(cpu < elapsed * 3000000 / khz / 2, "sleep charged as CPU time");
    _mm_setcsr(saved);
    uint64_t counts[kHookCount];
    sf_rt_get_phase_counts(1, counts, kHookCount);
    check(counts[23] == 1, "timed callback did not audit usleep");
}

int main() {
    test_timer();
    void *mem = nullptr;
    run("malloc", [&]{ mem = malloc(32); });
    run("realloc", [&]{ mem = realloc(mem, 64); });
    run("free", [&]{ free(mem); });
    run("calloc", [&]{ mem = calloc(8, 8); });
    free(mem);
    run("aligned_alloc", [&]{ mem = aligned_alloc(64, 64); });
    free(mem);
    run("posix_memalign", [&]{ check(posix_memalign(&mem, 64, 64) == 0, "posix_memalign"); });
    free(mem);
    run("memalign", [&]{ mem = memalign(64, 64); });
    free(mem);
    run("valloc", [&]{ mem = valloc(64); });
    free(mem);
    run("pvalloc", [&]{ mem = pvalloc(64); });
    free(mem);

    run("pthread_mutex_lock", []{ pthread_mutex_lock(&mutex); });
    pthread_t thread;
    check(!pthread_create(&thread, nullptr, wake, nullptr), "create helper");
    run("pthread_cond_wait", []{ while (!ready) pthread_cond_wait(&cond, &mutex); });
    const timespec zero{};
    run("pthread_cond_timedwait", [&]{
        check(pthread_cond_timedwait(&cond, &mutex, &zero) == ETIMEDOUT, "deadline");
    });
    pthread_mutex_unlock(&mutex);
    pthread_join(thread, nullptr);

    pthread_mutex_t tmutex = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&tmutex);
    pthread_t holder;
    auto try_timed = [](void *arg) -> void * {
        timespec ts{};
        (void)pthread_mutex_timedlock(static_cast<pthread_mutex_t *>(arg), &ts);
        return nullptr;
    };
    (void)try_timed;
    pthread_mutex_unlock(&tmutex);
    run("pthread_mutex_timedlock", [&]{ check(pthread_mutex_timedlock(&tmutex, &zero) == 0, "timedlock"); });
    pthread_mutex_unlock(&tmutex);
    (void)holder;

    pthread_spinlock_t spin;
    check(!pthread_spin_init(&spin, PTHREAD_PROCESS_PRIVATE), "spin_init");
    run("pthread_spin_lock", [&]{ check(!pthread_spin_lock(&spin), "spin_lock"); });
    pthread_spin_unlock(&spin);
    pthread_spin_destroy(&spin);

    pthread_rwlock_t rw = PTHREAD_RWLOCK_INITIALIZER;
    run("pthread_rwlock_rdlock", [&]{ pthread_rwlock_rdlock(&rw); });
    pthread_rwlock_unlock(&rw);
    run("pthread_rwlock_wrlock", [&]{ pthread_rwlock_wrlock(&rw); });
    pthread_rwlock_unlock(&rw);
    sem_t sem;
    check(!sem_init(&sem, 0, 1), "semaphore");
    run("sem_wait", [&]{ sem_wait(&sem); });
    run("sem_timedwait", [&]{ check(sem_timedwait(&sem, &zero) == -1 && errno == ETIMEDOUT, "sem_timedwait"); });
    sem_destroy(&sem);
    run("sched_yield", []{ sched_yield(); });

    int fd;
    run("open", [&]{ fd = open("/dev/null", O_RDWR); });
    char byte = 0;
    run("read", [&]{ check(read(fd, &byte, 1) == 0, "read"); });
    run("write", [&]{ check(write(fd, &byte, 1) == 1, "write"); });
    close(fd);
    run("openat", [&]{ fd = openat(AT_FDCWD, "mode.tmp", O_CREAT | O_RDWR, 0600); });
    check(fd >= 0, "create");
    close(fd);
    FILE *fp;
    run("fopen", [&]{ fp = fopen("/dev/null", "r"); });
    check(fp != nullptr, "fopen");
    fclose(fp);
    run("poll", []{ poll(nullptr, 0, 0); });
    run("ppoll", [&]{ ppoll(nullptr, 0, &zero, nullptr); });
    run("pselect", [&]{ pselect(0, nullptr, nullptr, nullptr, &zero, nullptr); });
    epoll_event ev{};
    fd = epoll_create1(0);
    run("epoll_wait", [&]{ epoll_wait(fd, &ev, 1, 0); });
    close(fd);
    run("socket", [&]{ fd = socket(AF_UNIX, SOCK_STREAM, 0); });
    close(fd);
    run("connect", []{ connect(-1, nullptr, 0); });
    run("mmap", [&]{ mem = mmap(nullptr, 4096, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); });
    check(mem != MAP_FAILED, "map");
    run("munmap", [&]{ check(!munmap(mem, 4096), "unmap"); });
    run("sleep", []{ sleep(0); });
    run("usleep", []{ usleep(0); });
    run("nanosleep", [&]{ nanosleep(&zero, nullptr); });
    run("clock_nanosleep", [&]{ clock_nanosleep(CLOCK_MONOTONIC, 0, &zero, nullptr); });
    run("__cxa_throw", []{ try { throw 42; } catch (int v) { check(v == 42, "catch"); } });
}
