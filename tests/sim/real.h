// The functions of libc that wraps.txt puts ours in the place of, under the names that the linker gives them
#pragma once
#include <dirent.h>
#include <fcntl.h>
#include <ftw.h>
#include <netdb.h>
#include <poll.h>
#include <pthread.h>
#include <pwd.h>
#include <signal.h>
#include <spawn.h>
#include <sys/eventfd.h>
#include <sys/file.h>
#include <sys/inotify.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/random.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/timerfd.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
long sim_syscall(long n, long a, long b, long c, long d, long e, long f); // guard.c: the one place from which the kernel may be asked for anything
#define REAL(f) extern __typeof__(f) __real_##f; extern __typeof__(f) __wrap_##f
REAL(pthread_create); REAL(pthread_join); REAL(pthread_detach); REAL(pthread_mutex_lock); REAL(pthread_mutex_trylock); REAL(pthread_mutex_unlock);
REAL(pthread_cond_wait); REAL(pthread_cond_timedwait); REAL(pthread_cond_signal); REAL(pthread_cond_broadcast);
REAL(pthread_rwlock_rdlock); REAL(pthread_rwlock_wrlock); REAL(pthread_rwlock_unlock); REAL(pthread_once); REAL(pthread_sigmask);
REAL(clock_gettime); REAL(time); REAL(nanosleep); REAL(usleep); REAL(poll);
REAL(open); REAL(close); REAL(read); REAL(write); REAL(pread); REAL(pwrite); REAL(fsync); REAL(fdatasync); REAL(ftruncate); REAL(fallocate); REAL(fstat); REAL(stat); REAL(lstat); REAL(fstatat);
REAL(access); REAL(mkdir); REAL(rename); REAL(unlink); REAL(unlinkat); REAL(fchmod); REAL(chmod); REAL(utimensat); REAL(opendir); REAL(fdopendir); REAL(readdir); REAL(closedir); REAL(dirfd);
REAL(realpath); REAL(flock); REAL(fcntl); REAL(mmap); REAL(munmap); REAL(madvise); REAL(mincore); REAL(fopen); REAL(getrandom);
REAL(socket); REAL(connect); REAL(send); REAL(recv); REAL(setsockopt); REAL(getsockopt); REAL(getaddrinfo); REAL(freeaddrinfo);
REAL(eventfd); REAL(pipe); REAL(timerfd_create); REAL(timerfd_settime); REAL(inotify_init1); REAL(inotify_add_watch);
REAL(getpid); REAL(gettid); REAL(getuid); REAL(geteuid); REAL(getgid); REAL(getpwuid); REAL(gethostname); REAL(kill); REAL(signal); REAL(sigaction); REAL(exit); REAL(sysconf);
void polls_look(void);

// ── Descriptors: they die with the program ──────────────────────
typedef enum { FD_FREE, FD_FILE, FD_WIRE, FD_EVENT, FD_PIPE_R, FD_PIPE_W, FD_TIMER, FD_WATCH } FdKind;
typedef struct { FdKind kind; int flags, ino, wire, peer; off_t at; u64 count; i64 due, every; } Fd;
enum { FD_FIRST = 100, FDS = 400 };
Fd *fd_of(int fd);                 // NULL, and errno: it is none
int fd_new(FdKind kind);
int disk_flock(Fd *f, int how);
ssize_t disk_pread(Fd *f, void *p, size_t n, off_t at);
ssize_t disk_pwrite(Fd *f, const void *p, size_t n, off_t at);
int disk_allocate(Fd *f, off_t to); int disk_sync(Fd *f);
int disk_truncate(Fd *f, off_t n);
void disk_closed(Fd *f);
void disk_stat(int ino, struct stat *st);
ssize_t sock_recv(Fd *f, void *p, size_t n, int flags);
ssize_t sock_send(Fd *f, const void *p, size_t n);
short sock_ready(Fd *f, short want);
void sock_closed(Fd *f);
