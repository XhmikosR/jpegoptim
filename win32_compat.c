/* win32_compat.c
 *
 * Windows specific worker process handling
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * This file is part of JPEGoptim.
 *
 * JPEGoptim is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * JPEGoptim is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with JPEGoptim. If not, see <https://www.gnu.org/licenses/>.
 */

#ifdef WIN32

#if !defined(_WIN32_WINNT) || _WIN32_WINNT < 0x0600
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdlib.h>
#include <string.h>

#include "win32_compat.h"

#if WIN32_MAX_WORKERS > MAXIMUM_WAIT_OBJECTS
#error "WIN32_MAX_WORKERS is too large for WaitForMultipleObjects()"
#endif

#define PIPE_SIZE 65536
#define DRAIN_INTERVAL 50 /* ms */

#define WIDEN_(s) L ## s
#define WIDEN(s) WIDEN_(s)


static void close_handle(HANDLE *h)
{
	if (*h)
		CloseHandle(*h);
	*h = NULL;
}


/* Same values for all names of a file, or zeros if it cannot be opened. */
void win32_file_id(const char *name, uint64_t *dev, uint64_t *ino)
{
	BY_HANDLE_FILE_INFORMATION info;
	HANDLE h = CreateFileA(name, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
			NULL, OPEN_EXISTING, 0, NULL);

	*dev = 0;
	*ino = 0;
	if (h == INVALID_HANDLE_VALUE)
		return;
	if (GetFileInformationByHandle(h, &info)) {
		*dev = info.dwVolumeSerialNumber;
		*ino = ((uint64_t)info.nFileIndexHigh << 32) | info.nFileIndexLow;
	}
	CloseHandle(h);
}


static const wchar_t *program_path(void)
{
	static wchar_t *path = NULL;
	wchar_t *p;
	DWORD size, len;

	if (path)
		return path;

	for (size = 1024; size <= 32768; size *= 2) {
		if (!(p = realloc(path, size * sizeof(wchar_t))))
			break;
		path = p;
		len = GetModuleFileNameW(NULL, path, size);
		if (len == 0)
			break;
		/* truncated if len == size */
		if (len < size)
			return path;
	}
	free(path);
	path = NULL;

	return NULL;
}


static HANDLE inheritable_stderr(void)
{
	SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
	HANDLE self = GetCurrentProcess();
	HANDLE h = GetStdHandle(STD_ERROR_HANDLE);
	HANDLE dup = NULL;

	/* INVALID_HANDLE_VALUE is also the pseudo handle of this process,
	   duplicating it would give the worker full access to us. */
	if (h && h != INVALID_HANDLE_VALUE &&
		DuplicateHandle(self, h, self, &dup, 0, TRUE, DUPLICATE_SAME_ACCESS))
		return dup;

	h = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
			&sa, OPEN_EXISTING, 0, NULL);

	return (h == INVALID_HANDLE_VALUE ? NULL : h);
}


/* Start a copy of this program as a worker and send it the job. Returns zero
   if successful, otherwise a Windows error code.

   The command line is constant, everything that depends on user input goes
   through the pipe and needs no quoting or character set conversions. */
unsigned long win32_start_worker(struct win32_worker *w, const void *job, size_t job_size)
{
	wchar_t cmdline[] = L"jpegoptim " WIDEN(WIN32_WORKER_ARG);
	const wchar_t *program = program_path();
	const char *p = job;
	LPPROC_THREAD_ATTRIBUTE_LIST attrs = NULL;
	STARTUPINFOEXW si;
	PROCESS_INFORMATION pi;
	HANDLE job_read = NULL, job_write = NULL;
	HANDLE out_read = NULL, out_write = NULL;
	HANDLE handles[3] = { NULL, NULL, NULL };
	SIZE_T attrs_size = 0;
	DWORD flags = EXTENDED_STARTUPINFO_PRESENT;
	DWORD n, err = 0;

	memset(w, 0, sizeof(*w));
	memset(&si, 0, sizeof(si));
	memset(&pi, 0, sizeof(pi));

	if (!program)
		return ERROR_NOT_ENOUGH_MEMORY;

	/* Only the worker's ends of the pipes are made inheritable. */
	if (!CreatePipe(&job_read, &job_write, NULL, PIPE_SIZE) ||
		!CreatePipe(&out_read, &out_write, NULL, PIPE_SIZE) ||
		!SetHandleInformation(job_read, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT) ||
		!SetHandleInformation(out_write, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT) ||
		!(handles[2] = inheritable_stderr())) {
		err = GetLastError();
		goto done;
	}
	handles[0] = job_read;
	handles[1] = out_write;

	/* Without an explicit list worker would get every inheritable handle we
	   have, including any opened with fopen(). */
	InitializeProcThreadAttributeList(NULL, 1, 0, &attrs_size);
	if (!(attrs = malloc(attrs_size))) {
		err = ERROR_NOT_ENOUGH_MEMORY;
		goto done;
	}
	if (!InitializeProcThreadAttributeList(attrs, 1, 0, &attrs_size)) {
		err = GetLastError();
		free(attrs);
		attrs = NULL;
		goto done;
	}

	si.StartupInfo.cb = sizeof(si);
	si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
	si.StartupInfo.hStdInput = handles[0];
	si.StartupInfo.hStdOutput = handles[1];
	si.StartupInfo.hStdError = handles[2];
	si.lpAttributeList = attrs;

	/* if we have no console, each worker would open a new one */
	if (GetConsoleCP() == 0)
		flags |= DETACHED_PROCESS;

	if (!UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
					handles, sizeof(handles), NULL, NULL) ||
		!CreateProcessW(program, cmdline, NULL, NULL, TRUE,
				flags, NULL, NULL,
				&si.StartupInfo, &pi)) {
		err = GetLastError();
		goto done;
	}
	CloseHandle(pi.hThread);

	w->process = pi.hProcess;
	w->pid = pi.dwProcessId;
	w->pipe = out_read;
	out_read = NULL;

	/* Must be closed before writing, or a write to a dead worker could hang. */
	close_handle(&job_read);

	/* Write errors are not checked for, as a worker that does not get a
	   complete job exits with an error. */
	while (job_size > 0) {
		if (!WriteFile(job_write, p, (DWORD)job_size, &n, NULL) || n == 0)
			break;
		p += n;
		job_size -= n;
	}

done:
	if (attrs) {
		DeleteProcThreadAttributeList(attrs);
		free(attrs);
	}
	close_handle(&job_read);
	close_handle(&job_write);
	close_handle(&out_read);
	close_handle(&out_write);
	close_handle(&handles[2]);

	return err;
}


static int read_output(struct win32_worker *w, int until_eof)
{
	DWORD avail, n;
	size_t size;
	char *p;

	for (;;) {
		if (w->out_size - w->out_len < PIPE_SIZE) {
			size = (w->out_size ? w->out_size * 2 : PIPE_SIZE * 2);
			if (size <= w->out_size || !(p = realloc(w->out, size)))
				return -1;
			w->out = p;
			w->out_size = size;
		}
		if (!until_eof) {
			/* don't block if there is nothing to read */
			if (!PeekNamedPipe(w->pipe, NULL, 0, NULL, &avail, NULL) || avail == 0)
				return 0;
		}
		if (!ReadFile(w->pipe, w->out + w->out_len, PIPE_SIZE, &n, NULL))
			return 0;
		w->out_len += n;
	}
}


/* Wait for any of the workers to exit. Returns index of the worker, or -1 if
   an error occurred. Caller must free the collected output (w->out). */
int win32_wait_worker(struct win32_worker **list, int count, unsigned long *status)
{
	HANDLE processes[WIN32_MAX_WORKERS];
	struct win32_worker *w;
	DWORD res, exitcode;

	if (count < 1 || count > WIN32_MAX_WORKERS)
		return -1;
	for (int i = 0; i < count; i++)
		processes[i] = list[i]->process;

	/* It's not possible to wait for pipes, so empty them periodically. Worker
	   cannot exit if it is blocked writing to a full pipe. */
	while ((res = WaitForMultipleObjects(count, processes, FALSE,
							DRAIN_INTERVAL)) == WAIT_TIMEOUT) {
		for (int i = 0; i < count; i++) {
			if (read_output(list[i], 0))
				return -1;
		}
	}
	if (res >= WAIT_OBJECT_0 + (DWORD)count)
		return -1;

	w = list[res - WAIT_OBJECT_0];
	if (!GetExitCodeProcess(w->process, &exitcode) || read_output(w, 1))
		return -1;
	*status = exitcode;
	close_handle(&w->process);
	close_handle(&w->pipe);

	return (int)(res - WAIT_OBJECT_0);
}

#else
typedef int win32_compat_not_used;
#endif /* WIN32 */

/* eof :-) */
