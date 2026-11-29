
#include "audit.h"

#include <stdio.h>
#include <string.h>
#include <time.h>
#include <pthread.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>

static char audit_filename[256];
static pthread_mutex_t audit_mutex = PTHREAD_MUTEX_INITIALIZER;
static int audit_initialized = 0;

int audit_init(const char *filename)
{
    if (filename == NULL || filename[0] == '\0' ||
        strlen(filename) >= sizeof(audit_filename))
    {
        return -1;
    }

    pthread_mutex_lock(&audit_mutex);

    strcpy(audit_filename, filename);

    int fd = open(audit_filename, O_WRONLY | O_CREAT | O_APPEND, 0600);

    if (fd < 0)
    {
        pthread_mutex_unlock(&audit_mutex);
        return -1;
    }

    if (close(fd) != 0)
    {
        pthread_mutex_unlock(&audit_mutex);
        return -1;
    }

    audit_initialized = 1;

    pthread_mutex_unlock(&audit_mutex);

    return 0;
}

int audit_log(
    const char *event,
    const char *username,
    uint64_t account_id,
    uint64_t transaction_id,
    const char *details)
{
    if (event == NULL || username == NULL || details == NULL)
        return -1;

    if (strchr(event, '\n') != NULL ||
        strchr(event, '\r') != NULL ||
        strchr(username, '\n') != NULL ||
        strchr(username, '\r') != NULL ||
        strchr(details, '\n') != NULL ||
        strchr(details, '\r') != NULL)
    {
        return -1;
    }

    pthread_mutex_lock(&audit_mutex);

    if (!audit_initialized)
    {
        pthread_mutex_unlock(&audit_mutex);
        return -1;
    }

    int fd = open(audit_filename, O_WRONLY | O_APPEND);

    if (fd < 0)
    {
        pthread_mutex_unlock(&audit_mutex);
        return -1;
    }

    time_t now = time(NULL);
    struct tm time_info;
    char timestamp[32];

    if (localtime_r(&now, &time_info) == NULL)
    {
        close(fd);
        pthread_mutex_unlock(&audit_mutex);
        return -1;
    }

    if (strftime(timestamp, sizeof(timestamp),
                 "%Y-%m-%d %H:%M:%S", &time_info) == 0)
    {
        close(fd);
        pthread_mutex_unlock(&audit_mutex);
        return -1;
    }

    char buffer[512];

    int length = snprintf(
        buffer,
        sizeof(buffer),
        "%s | EVENT=%s | USER=%s | ACCOUNT=%llu | TXN=%llu | DETAILS=%s\n",
        timestamp,
        event,
        username,
        (unsigned long long)account_id,
        (unsigned long long)transaction_id,
        details
    );

    if (length < 0 || (size_t)length >= sizeof(buffer))
    {
        close(fd);
        pthread_mutex_unlock(&audit_mutex);
        return -1;
    }

    size_t written = 0;

    while (written < (size_t)length)
    {
        ssize_t result = write(fd, buffer + written,
                               (size_t)length - written);

        if (result < 0)
        {
            if (errno == EINTR)
                continue;

            close(fd);
            pthread_mutex_unlock(&audit_mutex);
            return -1;
        }

        written += (size_t)result;
    }

    int status = fsync(fd);

    if (close(fd) != 0)
        status = -1;

    pthread_mutex_unlock(&audit_mutex);

    return status == 0 ? 0 : -1;
}

void audit_close(void)
{
    pthread_mutex_lock(&audit_mutex);
    audit_initialized = 0;
    audit_filename[0] = '\0';
    pthread_mutex_unlock(&audit_mutex);
}

