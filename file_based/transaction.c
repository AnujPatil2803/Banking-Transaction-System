
#include "transaction.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <limits.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>

#define JOURNAL_MAGIC 0x54584E31
#define JOURNAL_PREPARE 1
#define JOURNAL_COMMIT  2

typedef struct
{
    uint32_t magic;
    uint32_t record_type;
    Transaction transaction;
} JournalRecord;

static char journal_filename[256];
static Database *global_db = NULL;
static pthread_mutex_t transaction_mutex = PTHREAD_MUTEX_INITIALIZER;
static uint64_t next_transaction_id = 1;

static int write_all(int fd, const void *buffer, size_t length)
{
    const char *ptr = buffer;

    while (length > 0)
    {
        ssize_t written = write(fd, ptr, length);

        if (written < 0)
        {
            if (errno == EINTR)
                continue;

            return -1;
        }

        ptr += written;
        length -= (size_t)written;
    }

    return 0;
}

static int append_record(uint32_t record_type,
                         const Transaction *transaction)
{
    int fd = open(journal_filename,
                  O_WRONLY | O_CREAT | O_APPEND,
                  0600);

    if (fd < 0)
        return -1;

    JournalRecord record;

    memset(&record, 0, sizeof(record));
    record.magic = JOURNAL_MAGIC;
    record.record_type = record_type;
    record.transaction = *transaction;

    int result = write_all(fd, &record, sizeof(record));

    if (result == 0 && fsync(fd) != 0)
        result = -1;

    close(fd);
    return result;
}

static void set_timestamp(char timestamp[32])
{
    time_t now = time(NULL);
    struct tm time_info;

    if (localtime_r(&now, &time_info) == NULL)
    {
        strcpy(timestamp, "unknown");
        return;
    }

    strftime(timestamp, 32, "%Y-%m-%d %H:%M:%S", &time_info);
}

static TransactionStatus execute_transaction(
    Database *db,
    TransactionType type,
    uint64_t source_id,
    uint64_t destination_id,
    int64_t amount,
    uint64_t *transaction_id)
{
    if (db == NULL || amount <= 0 || transaction_id == NULL)
        return TRANSACTION_INVALID;

    pthread_mutex_lock(&transaction_mutex);
    pthread_mutex_lock(&db->mutex);

    Account *source = NULL;
    Account *destination = NULL;

    if (type == TRANSACTION_DEPOSIT)
    {
        destination = database_find_by_id(db, source_id);

        if (destination == NULL || !destination->active)
        {
            pthread_mutex_unlock(&db->mutex);
            pthread_mutex_unlock(&transaction_mutex);
            return TRANSACTION_ACCOUNT_NOT_FOUND;
        }
    }
    else
    {
        source = database_find_by_id(db, source_id);

        if (source == NULL || !source->active)
        {
            pthread_mutex_unlock(&db->mutex);
            pthread_mutex_unlock(&transaction_mutex);
            return TRANSACTION_ACCOUNT_NOT_FOUND;
        }
    }

    if (type == TRANSACTION_TRANSFER)
    {
        destination = database_find_by_id(db, destination_id);

        if (destination == NULL || !destination->active ||
            source_id == destination_id)
        {
            pthread_mutex_unlock(&db->mutex);
            pthread_mutex_unlock(&transaction_mutex);
            return TRANSACTION_INVALID;
        }
    }

    if (type != TRANSACTION_DEPOSIT &&
        source->balance_paise < amount)
    {
        pthread_mutex_unlock(&db->mutex);
        pthread_mutex_unlock(&transaction_mutex);
        return TRANSACTION_INSUFFICIENT_FUNDS;
    }

    if (type == TRANSACTION_DEPOSIT &&
        destination->balance_paise > INT64_MAX - amount)
    {
        pthread_mutex_unlock(&db->mutex);
        pthread_mutex_unlock(&transaction_mutex);
        return TRANSACTION_INVALID;
    }

    if (type == TRANSACTION_TRANSFER &&
        destination->balance_paise > INT64_MAX - amount)
    {
        pthread_mutex_unlock(&db->mutex);
        pthread_mutex_unlock(&transaction_mutex);
        return TRANSACTION_INVALID;
    }

    Transaction tx;
    memset(&tx, 0, sizeof(tx));

    tx.transaction_id = next_transaction_id++;
    tx.type = type;
    tx.source_account = source_id;
    tx.destination_account = destination_id;
    tx.amount_paise = amount;
    tx.committed = 0;
    set_timestamp(tx.timestamp);

    if (type == TRANSACTION_DEPOSIT)
    {
        tx.destination_balance_after =
            destination->balance_paise + amount;
    }
    else if (type == TRANSACTION_WITHDRAWAL)
    {
        tx.source_balance_after = source->balance_paise - amount;
    }
    else
    {
        tx.source_balance_after = source->balance_paise - amount;
        tx.destination_balance_after =
            destination->balance_paise + amount;
    }

    /*
     * Write-ahead logging:
     * Persist the transaction intent before changing account balances.
     */
    if (append_record(JOURNAL_PREPARE, &tx) != 0)
    {
        pthread_mutex_unlock(&db->mutex);
        pthread_mutex_unlock(&transaction_mutex);
        return TRANSACTION_STORAGE_ERROR;
    }

    if (type == TRANSACTION_DEPOSIT)
    {
        destination->balance_paise = tx.destination_balance_after;
    }
    else if (type == TRANSACTION_WITHDRAWAL)
    {
        source->balance_paise = tx.source_balance_after;
    }
    else
    {
        source->balance_paise = tx.source_balance_after;
        destination->balance_paise = tx.destination_balance_after;
    }

    /*
     * Save the updated database before writing the commit record.
     */
    if (database_save_locked(db) != 0)
    {
        pthread_mutex_unlock(&db->mutex);
        pthread_mutex_unlock(&transaction_mutex);
        return TRANSACTION_STORAGE_ERROR;
    }

    tx.committed = 1;

    if (append_record(JOURNAL_COMMIT, &tx) != 0)
    {
        /*
         * The transaction may already be durable in the database.
         * Startup recovery will reconcile the journal.
         */
        pthread_mutex_unlock(&db->mutex);
        pthread_mutex_unlock(&transaction_mutex);
        return TRANSACTION_STORAGE_ERROR;
    }

    *transaction_id = tx.transaction_id;

    pthread_mutex_unlock(&db->mutex);
    pthread_mutex_unlock(&transaction_mutex);

    return TRANSACTION_SUCCESS;
}

int transaction_init(const char *filename, Database *db)
{
    if (filename == NULL || db == NULL ||
        strlen(filename) >= sizeof(journal_filename))
        return -1;

    strcpy(journal_filename, filename);
    global_db = db;

    int fd = open(journal_filename, O_RDWR | O_CREAT, 0600);

    if (fd < 0)
        return -1;

    JournalRecord record;
    uint64_t highest_id = 0;

    while (1)
    {
        ssize_t bytes = read(fd, &record, sizeof(record));

        if (bytes == 0)
            break;

        if (bytes < 0)
        {
            if (errno == EINTR)
                continue;

            close(fd);
            return -1;
        }

        if ((size_t)bytes != sizeof(record))
        {
            /*
             * An incomplete final record can result from a crash
             * during journal writing. Discard the incomplete tail.
             */
            off_t valid_end = lseek(fd, 0, SEEK_CUR);

            if (valid_end < 0 ||
                ftruncate(fd, valid_end - bytes) != 0)
            {
                close(fd);
                return -1;
            }

            break;
        }

        if (record.magic != JOURNAL_MAGIC ||
            (record.record_type != JOURNAL_PREPARE &&
             record.record_type != JOURNAL_COMMIT))
        {
            close(fd);
            return -1;
        }

        if (record.transaction.transaction_id > highest_id)
            highest_id = record.transaction.transaction_id;
    }

    close(fd);

    next_transaction_id = highest_id + 1;

    if (next_transaction_id == 0)
        return -1;

    return 0;
}

TransactionStatus transaction_deposit(
    Database *db,
    uint64_t account_id,
    int64_t amount_paise,
    uint64_t *transaction_id)
{
    return execute_transaction(db, TRANSACTION_DEPOSIT,
                               account_id, 0,
                               amount_paise, transaction_id);
}

TransactionStatus transaction_withdraw(
    Database *db,
    uint64_t account_id,
    int64_t amount_paise,
    uint64_t *transaction_id)
{
    return execute_transaction(db, TRANSACTION_WITHDRAWAL,
                               account_id, 0,
                               amount_paise, transaction_id);
}

TransactionStatus transaction_transfer(
    Database *db,
    uint64_t source_account,
    uint64_t destination_account,
    int64_t amount_paise,
    uint64_t *transaction_id)
{
    return execute_transaction(db, TRANSACTION_TRANSFER,
                               source_account,
                               destination_account,
                               amount_paise,
                               transaction_id);
}

void transaction_close(void)
{
    global_db = NULL;
}

