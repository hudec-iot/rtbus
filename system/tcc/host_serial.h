/* SPDX-License-Identifier: MPL-2.0 */
#ifndef RTBUS_HOST_SERIAL_H
#define RTBUS_HOST_SERIAL_H

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/select.h>
#include <sys/time.h>
#include <termios.h>
#include <unistd.h>
#endif

#define SERIAL_READ_SLICE_MS 20

struct serial_port {
#ifdef _WIN32
    HANDLE handle;
#else
    int fd;
#endif
};

static inline int64_t now_ms(void)
{
#ifdef _WIN32
    return (int64_t)GetTickCount();
#else
    struct timeval tv;

    if (gettimeofday(&tv, NULL) != 0) {
        return 0;
    }
    return ((int64_t)tv.tv_sec * 1000) + (tv.tv_usec / 1000);
#endif
}

static inline void sleep_ms(unsigned int ms)
{
#ifdef _WIN32
    Sleep(ms);
#else
    struct timeval tv;

    tv.tv_sec = (time_t)(ms / 1000U);
    tv.tv_usec = (suseconds_t)((ms % 1000U) * 1000U);
    (void)select(0, NULL, NULL, NULL, &tv);
#endif
}

#ifdef _WIN32
static inline char *windows_port_name(const char *port)
{
    static char name[64];

    if (strncmp(port, "\\\\.\\", 4) == 0) {
        return (char *)port;
    }

    snprintf(name, sizeof(name), "\\\\.\\%s", port);
    return name;
}
#endif

static inline int serial_open(struct serial_port *serial, const char *port, int baud)
{
#ifdef _WIN32
    DCB dcb;
    COMMTIMEOUTS timeouts;

    serial->handle = CreateFileA(windows_port_name(port), GENERIC_READ | GENERIC_WRITE,
                                 0, NULL, OPEN_EXISTING, 0, NULL);
    if (serial->handle == INVALID_HANDLE_VALUE) {
        fprintf(stderr, "open serial failed: %s\n", port);
        return -1;
    }

    memset(&dcb, 0, sizeof(dcb));
    dcb.DCBlength = sizeof(dcb);
    if (!GetCommState(serial->handle, &dcb)) {
        fprintf(stderr, "GetCommState failed\n");
        CloseHandle(serial->handle);
        return -1;
    }

    dcb.BaudRate = (DWORD)baud;
    dcb.ByteSize = 8;
    dcb.Parity = NOPARITY;
    dcb.StopBits = ONESTOPBIT;
    dcb.fBinary = TRUE;
    dcb.fDtrControl = DTR_CONTROL_ENABLE;
    dcb.fRtsControl = RTS_CONTROL_ENABLE;
    if (!SetCommState(serial->handle, &dcb)) {
        fprintf(stderr, "SetCommState failed\n");
        CloseHandle(serial->handle);
        return -1;
    }

    memset(&timeouts, 0, sizeof(timeouts));
    timeouts.ReadIntervalTimeout = MAXDWORD;
    timeouts.ReadTotalTimeoutConstant = SERIAL_READ_SLICE_MS;
    timeouts.WriteTotalTimeoutConstant = 5000;
    if (!SetCommTimeouts(serial->handle, &timeouts)) {
        fprintf(stderr, "SetCommTimeouts failed\n");
        CloseHandle(serial->handle);
        return -1;
    }

    PurgeComm(serial->handle, PURGE_RXCLEAR | PURGE_TXCLEAR);
    return 0;
#else
    struct termios tio;
    speed_t speed = B115200;

    serial->fd = open(port, O_RDWR | O_NOCTTY | O_SYNC);
    if (serial->fd < 0) {
        fprintf(stderr, "open serial failed: %s: %s\n", port, strerror(errno));
        return -1;
    }

    switch (baud) {
    case 9600:
        speed = B9600;
        break;
    case 57600:
        speed = B57600;
        break;
    case 115200:
        speed = B115200;
        break;
#ifdef B230400
    case 230400:
        speed = B230400;
        break;
#endif
    default:
        fprintf(stderr, "unsupported baud: %d\n", baud);
        close(serial->fd);
        return -1;
    }

    memset(&tio, 0, sizeof(tio));
    if (tcgetattr(serial->fd, &tio) != 0) {
        fprintf(stderr, "tcgetattr failed: %s\n", strerror(errno));
        close(serial->fd);
        return -1;
    }

    cfsetispeed(&tio, speed);
    cfsetospeed(&tio, speed);
    tio.c_cflag &= ~(CSIZE | PARENB | CSTOPB);
#ifdef CRTSCTS
    tio.c_cflag &= ~CRTSCTS;
#endif
    tio.c_cflag |= CS8;
    tio.c_cflag |= CLOCAL | CREAD;
    tio.c_iflag = 0;
    tio.c_oflag = 0;
    tio.c_lflag = 0;
    tio.c_cc[VMIN] = 0;
    tio.c_cc[VTIME] = 1;

    if (tcsetattr(serial->fd, TCSANOW, &tio) != 0) {
        fprintf(stderr, "tcsetattr failed: %s\n", strerror(errno));
        close(serial->fd);
        return -1;
    }

    tcflush(serial->fd, TCIOFLUSH);
    return 0;
#endif
}

static inline void serial_close(struct serial_port *serial)
{
#ifdef _WIN32
    CloseHandle(serial->handle);
#else
    close(serial->fd);
#endif
}

static inline int serial_write_all(struct serial_port *serial, const uint8_t *data,
                            size_t len)
{
    size_t written_total = 0;

    while (written_total < len) {
#ifdef _WIN32
        DWORD written = 0;

        if (!WriteFile(serial->handle, data + written_total,
                       (DWORD)(len - written_total), &written, NULL)) {
            return -1;
        }
#else
        ssize_t written;

        written = write(serial->fd, data + written_total, len - written_total);
        if (written < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
#endif
        if (written == 0) {
            return -1;
        }
        written_total += (size_t)written;
    }

    return 0;
}

static inline int serial_read_byte(struct serial_port *serial, uint8_t *byte,
                            int timeout_ms)
{
    int64_t deadline = now_ms() + timeout_ms;

    while (now_ms() < deadline) {
#ifdef _WIN32
        DWORD got = 0;

        if (!ReadFile(serial->handle, byte, 1, &got, NULL)) {
            return -1;
        }
        if (got == 1) {
            return 0;
        }
#else
        ssize_t got;

        got = read(serial->fd, byte, 1);
        if (got == 1) {
            return 0;
        }
        if (got < 0 && errno != EINTR && errno != EAGAIN) {
            return -1;
        }
#endif
        sleep_ms(1);
    }

    return -1;
}

#endif
