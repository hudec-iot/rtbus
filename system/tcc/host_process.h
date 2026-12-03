/* SPDX-License-Identifier: MPL-2.0 */
#ifndef RTBUS_HOST_PROCESS_H
#define RTBUS_HOST_PROCESS_H

#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

static int rtbus_run_process(char **args, const char *output_path)
{
#ifdef _WIN32
    char command[32768], *out = command;
    size_t remaining = sizeof(command);
    STARTUPINFOA startup;
    PROCESS_INFORMATION process;
    DWORD code;
    HANDLE output = INVALID_HANDLE_VALUE;
    int i;
    /* Quote according to the Windows argv rules, including trailing slashes. */
    for (i = 0; args[i]; ++i) {
        const char *p = args[i];
        size_t slashes = 0;
        if (strlen(p) * 2 + 4 >= remaining) return 1;
        *out++ = '"';
        while (*p) {
            if (*p == '\\') { ++slashes; ++p; continue; }
            if (*p == '"') {
                size_t n = slashes * 2 + 1;
                while (n--) *out++ = '\\';
            } else {
                while (slashes) { *out++ = '\\'; --slashes; }
            }
            slashes = 0;
            *out++ = *p++;
        }
        while (slashes) { *out++ = '\\'; *out++ = '\\'; --slashes; }
        *out++ = '"'; *out++ = ' ';
        remaining = sizeof(command) - (size_t)(out - command);
    }
    *out = 0;
    memset(&startup, 0, sizeof(startup));
    memset(&process, 0, sizeof(process));
    startup.cb = sizeof(startup);
    if (output_path) {
        SECURITY_ATTRIBUTES access = { sizeof(access), NULL, TRUE };

        output = CreateFileA(output_path, GENERIC_WRITE, FILE_SHARE_READ,
                             &access, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (output == INVALID_HANDLE_VALUE) return 1;
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
        startup.hStdOutput = output;
        startup.hStdError = output;
    }
    if (!CreateProcessA(args[0], command, NULL, NULL, TRUE, 0, NULL, NULL,
                        &startup, &process)) {
        if (output != INVALID_HANDLE_VALUE) CloseHandle(output);
        fprintf(stderr, "Cannot start %s (Windows error %lu)\n", args[0],
                (unsigned long)GetLastError());
        return 1;
    }
    if (output != INVALID_HANDLE_VALUE) CloseHandle(output);
    WaitForSingleObject(process.hProcess, INFINITE);
    if (!GetExitCodeProcess(process.hProcess, &code)) code = 1;
    CloseHandle(process.hThread); CloseHandle(process.hProcess);
    return code == 0 ? 0 : 1;
#else
    int status;
    pid_t pid = fork();
    if (pid < 0) return 1;
    if (!pid) {
        if (output_path) {
            int fd = open(output_path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
            if (fd < 0 || dup2(fd, STDOUT_FILENO) < 0 || dup2(fd, STDERR_FILENO) < 0)
                _exit(127);
            if (fd > STDERR_FILENO) close(fd);
        }
        execv(args[0], args);
        perror(args[0]);
        _exit(127);
    }
    if (waitpid(pid, &status, 0) < 0) return 1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
#endif
}

#endif
