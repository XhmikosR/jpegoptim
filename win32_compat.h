/* win32_compat.h
 *
 * compatibility stuff for Windows
 *
 * Thanks to Javier Gutiérrez Chamorro for Windows support.
 */

#ifndef WIN32_COMPAT_H
#define WIN32_COMPAT_H 1

#ifdef	__cplusplus
extern "C" {
#endif


#include <stdint.h>
#include <process.h>
#include <errno.h>
#include <io.h> /* _findfirst and _findnext set errno iff they return -1 */
#include <fcntl.h>
#include <sys/utime.h>

/* Only old MSVC versions (before VS2015) lack C99 snprintf(). Do not use
   _snprintf() as substitute, since it does not null-terminate the buffer on
   truncation and returns -1 (instead of the needed length), which would
   defeat truncation checks. _snprintf_s() with _TRUNCATE always
   null-terminates and returns -1 on truncation... */
#if defined(_MSC_VER) && _MSC_VER < 1900
#define snprintf(buf, size, ...) _snprintf_s((buf), (size), _TRUNCATE, __VA_ARGS__)
#endif
#define lstat stat

#define realpath(N,R) _fullpath((R),(N),MAXPATHLEN)

#define set_filemode_binary(file) _setmode(_fileno(file), _O_BINARY)

#define round(x) ((int) (x))
#define getuid(x) 0
#define geteuid() 0
#define chown(outfname,st_uid,st_gid) 0

#ifndef S_ISREG
#define S_ISREG(mode)  (((mode) & S_IFMT) == S_IFREG)
#endif

#ifndef S_ISDIR
#define S_ISDIR(mode)  (((mode) & S_IFMT) == S_IFDIR)
#endif

typedef unsigned int uid_t;
typedef unsigned int gid_t;
#ifndef __MINGW32__
typedef unsigned int mode_t;
#endif

#ifndef HOST_TYPE
#if _WIN64
#define HOST_TYPE "Win64"
#elif WIN32
#define HOST_TYPE "Win32"
#endif
#endif


/* limited by WaitForMultipleObjects() */
#define WIN32_MAX_WORKERS 64

/* internal use only: start as a worker and read the job from stdin */
#define WIN32_WORKER_ARG "--internal-worker"

struct win32_worker {
	void *process;
	void *pipe;
	unsigned long pid;
	char *out;
	size_t out_len;
	size_t out_size;
};

/* win32_compat.c */
void win32_file_id(const char *name, uint64_t *dev, uint64_t *ino);
unsigned long win32_start_worker(struct win32_worker *w, const void *job, size_t job_size);
int win32_wait_worker(struct win32_worker **list, int count, unsigned long *status);


#ifdef	__cplusplus
}
#endif

#endif /* WIN32_COMPAT_H */
