
#include "transaction.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <limits.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>

#define JOURNAL_MAGIC 0x54584E31
#define JOURNAL_VERSION 1
#define JOURNAL_PREPARE 1
#define JOURNAL_COMMIT 2

typedef struct
{
    uint32_t magic;
    uint32_t version;
    uint32_t record_type;
    uint32_t reserved;
    Transaction transaction;
} JournalRecord;

typedef struct
{
    Transaction transaction;
    int committed;
} JournalEntry;

static char journal_filename[256];
static Database *global_db = NULL;

static pthread_mutex_t transaction_mutex =
    PTHREAD_MUTEX_INITIALIZER;

static uint64_t next_transaction_id = 1;

static JournalEntry *journal_entries = NULL;
static size_t journal_count = 0;
static size_t journal_capacity = 0;

static int storage_failed = 0;

/* Write all requested bytes, handling interrupted writes. */
static int write_all(int fd, const void *buffer, size_t length)
{
    const char *ptr = buffer;

    while (length > 0)
    {
        ssize_t n = write(fd, ptr, length);

        if (n < 0)
        {
            if (errno == EINTR)
                continue;

            return -1;
        }

        if (n == 0)
            return -1;

        ptr += n;
        length -= (size_t)n;
    }

    return 0;
}

/*
 * Read exactly one journal record.
 * Returns:
 *  1 = complete record
 *  0 = clean EOF
 * -1 = read error
 * -2 = incomplete final record
 */
static int read_record(int fd, JournalRecord *record)
{
    size_t received = 0;
    char *ptr = (char *)record;

    while (received < sizeof(*record))
    {
        ssize_t n = read(fd, ptr + received,
                         sizeof(*record) - received);

        if (n < 0)
        {
            if (errno == EINTR)
                continue;

            return -1;
        }

        if (n == 0)
        {
            if (received == 0)
                return 0;

            return -2;
        }

        received += (size_t)n;
    }

    return 1;
}

static int reserve_journal(size_t required)
{
    if (required <= journal_capacity)
        return 0;

    size_t new_capacity =
        journal_capacity == 0 ? 32 : journal_capacity * 2;

    while (new_capacity < required)
        new_capacity *= 2;

    JournalEntry *new_entries =
        realloc(journal_entries,
                new_capacity * sizeof(JournalEntry));

    if (new_entries == NULL)
        return -1;

    journal_entries = new_entries;
    journal_capacity = new_capacity;

    return 0;
}

static int append_entry(const Transaction *tx)
{
    if (reserve_journal(journal_count + 1) != 0)
        return -1;

    journal_entries[journal_count].transaction = *tx;
    journal_entries[journal_count].committed = 0;
    journal_count++;

    return 0;
}

static int find_entry(uint64_t transaction_id)
{
    for (size_t i = 0; i < journal_count; i++)
    {
        if (journal_entries[i].transaction.transaction_id ==
            transaction_id)
            return (int)i;
    }

    return -1;
}

static int append_record(uint32_t type, const Transaction *tx)
{
    int fd = open(journal_filename,
                  O_WRONLY | O_CREAT | O_APPEND,
                  0600);

    if (fd < 0)
        return -1;

    JournalRecord record;

    memset(&record, 0, sizeof(record));

    record.magic = JOURNAL_MAGIC;
    record.version = JOURNAL_VERSION;
    record.record_type = type;
    record.transaction = *tx;

    int result = write_all(fd, &record, sizeof(record));

    if (result == 0 && fsync(fd) != 0)
        result = -1;

    if (close(fd) != 0)
        result = -1;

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

    strftime(timestamp, 32, "%Y-%m-%d %H:%M:%S",
             &time_info);
}

/* Validate journal transaction contents. */
static int valid_transaction(const Transaction *tx)
{
    if (tx->transaction_id == 0 ||
        tx->amount_paise <= 0 ||
        tx->timestamp[sizeof(tx->timestamp) - 1] != '\0')
        return 0;

    if (tx->type < TRANSACTION_DEPOSIT ||
        tx->type > TRANSACTION_TRANSFER)
        return 0;

    if (tx->type == TRANSACTION_DEPOSIT)
    {
        return tx->destination_account != 0 &&
               tx->destination_balance_after >= 0;
    }

    if (tx->type == TRANSACTION_WITHDRAWAL)
    {
        return tx->source_account != 0 &&
               tx->source_balance_after >= 0;
    }

    return tx->source_account != 0 &&
           tx->destination_account != 0 &&
           tx->source_account != tx->destination_account &&
           tx->source_balance_after >= 0 &&
           tx->destination_balance_after >= 0;
}

/*
 * Apply the absolute after-balances recorded in a transaction.
 * Reapplying the same record produces the same balances.
 * Caller must hold db->mutex.
 */
static int apply_transaction(Database *db, const Transaction *tx)
{
    Account *source = NULL;
    Account *destination = NULL;

    if (tx->type == TRANSACTION_DEPOSIT)
    {
        destination =
            database_find_by_id(db, tx->destination_account);

        if (destination == NULL || !destination->active)
            return -1;

        destination->balance_paise =
            tx->destination_balance_after;
    }
    else if (tx->type == TRANSACTION_WITHDRAWAL)
    {
        source = database_find_by_id(db, tx->source_account);

        if (source == NULL || !source->active)
            return -1;

        source->balance_paise = tx->source_balance_after;
    }
    else
    {
        source = database_find_by_id(db, tx->source_account);

        destination =
            database_find_by_id(db, tx->destination_account);

        if (source == NULL || destination == NULL ||
            !source->active || !destination->active)
            return -1;

        source->balance_paise = tx->source_balance_after;

        destination->balance_paise =
            tx->destination_balance_after;
    }

    return 0;
}

/*
 * Load journal records, replay all prepared transactions,
 * and append missing commit records.
 */
int transaction_init(const char *filename, Database *db)
{
    if (filename == NULL || db == NULL ||
        filename[0] == '\0' ||
        strlen(filename) >= sizeof(journal_filename))
        return -1;

    pthread_mutex_lock(&transaction_mutex);

    strcpy(journal_filename, filename);
    global_db = db;
    next_transaction_id = 1;
    journal_count = 0;
    storage_failed = 0;

    int fd = open(journal_filename, O_RDWR | O_CREAT, 0600);

    if (fd < 0)
    {
        pthread_mutex_unlock(&transaction_mutex);
        return -1;
    }

    off_t valid_end = 0;
    uint64_t highest_id = 0;
    int result = 0;

    while (1)
    {
        JournalRecord record;
        int read_result = read_record(fd, &record);

        if (read_result == 0)
            break;

        if (read_result == -2)
        {
            /* Discard an incomplete final record. */
            if (ftruncate(fd, valid_end) != 0)
                result = -1;

            break;
        }

        if (read_result == -1)
        {
            result = -1;
            break;
        }

        if (record.magic != JOURNAL_MAGIC ||
            record.version != JOURNAL_VERSION ||
            (record.record_type != JOURNAL_PREPARE &&
             record.record_type != JOURNAL_COMMIT))
        {
            result = -1;
            break;
        }

        Transaction *tx = &record.transaction;

        if (!valid_transaction(tx))
        {
            result = -1;
            break;
        }

        int index = find_entry(tx->transaction_id);

        if (record.record_type == JOURNAL_PREPARE)
        {
            if (index >= 0)
            {
                result = -1;
                break;
            }

            if (append_entry(tx) != 0)
            {
                result = -1;
                break;
            }

            if (tx->transaction_id > highest_id)
                highest_id = tx->transaction_id;
        }
        else
        {
            if (index < 0 || journal_entries[index].committed)
            {
                result = -1;
                break;
            }

            journal_entries[index].committed = 1;
        }

        valid_end += (off_t)sizeof(record);
    }

    close(fd);

    if (result != 0)
    {
        pthread_mutex_unlock(&transaction_mutex);
        return -1;
    }

    if (highest_id == UINT64_MAX)
    {
        pthread_mutex_unlock(&transaction_mutex);
        return -1;
    }

    next_transaction_id = highest_id + 1;

    /*
     * Replay in original journal order.
     * This also safely replays already committed transactions.
     */
    pthread_mutex_lock(&db->mutex);

    for (size_t i = 0; i < journal_count; i++)
    {
        if (apply_transaction(db,
                              &journal_entries[i].transaction) != 0)
        {
            result = -1;
            break;
        }
    }

    if (result == 0 && database_save_locked(db) != 0)
        result = -1;

    pthread_mutex_unlock(&db->mutex);

    if (result == 0)
    {
        for (size_t i = 0; i < journal_count; i++)
        {
            if (!journal_entries[i].committed)
            {
                if (append_record(JOURNAL_COMMIT,
                                  &journal_entries[i].transaction) != 0)
                {
                    result = -1;
                    break;
                }

                journal_entries[i].committed = 1;
            }
        }
    }

    if (result != 0)
        storage_failed = 1;

    pthread_mutex_unlock(&transaction_mutex);

    return result;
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

    if (storage_failed || db != global_db)
    {
        pthread_mutex_unlock(&transaction_mutex);
        return TRANSACTION_STORAGE_ERROR;
    }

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

        if (destination->balance_paise > INT64_MAX - amount)
        {
            pthread_mutex_unlock(&db->mutex);
            pthread_mutex_unlock(&transaction_mutex);
            return TRANSACTION_INVALID;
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

        if (source->balance_paise < amount)
        {
            pthread_mutex_unlock(&db->mutex);
            pthread_mutex_unlock(&transaction_mutex);
            return TRANSACTION_INSUFFICIENT_FUNDS;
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

        if (destination->balance_paise > INT64_MAX - amount)
        {
            pthread_mutex_unlock(&db->mutex);
            pthread_mutex_unlock(&transaction_mutex);
            return TRANSACTION_INVALID;
        }
    }

    if (next_transaction_id == 0 ||
        next_transaction_id == UINT64_MAX)
    {
        pthread_mutex_unlock(&db->mutex);
        pthread_mutex_unlock(&transaction_mutex);
        return TRANSACTION_STORAGE_ERROR;
    }

    Transaction tx;
    memset(&tx, 0, sizeof(tx));

    tx.transaction_id = next_transaction_id++;
    tx.type = type;
    tx.amount_paise = amount;
    tx.committed = 0;

    if (type == TRANSACTION_DEPOSIT)
    {
        tx.destination_account = source_id;
        tx.destination_balance_after =
            destination->balance_paise + amount;
    }
    else if (type == TRANSACTION_WITHDRAWAL)
    {
        tx.source_account = source_id;
        tx.source_balance_after =
            source->balance_paise - amount;
    }
    else
    {
        tx.source_account = source_id;
        tx.destination_account = destination_id;

        tx.source_balance_after =
            source->balance_paise - amount;

        tx.destination_balance_after =
            destination->balance_paise + amount;
    }

    set_timestamp(tx.timestamp);

    /* Step 1: Persist the prepare record. */
    if (append_record(JOURNAL_PREPARE, &tx) != 0)
    {
        storage_failed = 1;

        pthread_mutex_unlock(&db->mutex);
        pthread_mutex_unlock(&transaction_mutex);

        return TRANSACTION_STORAGE_ERROR;
    }

    if (append_entry(&tx) != 0)
    {
        storage_failed = 1;

        pthread_mutex_unlock(&db->mutex);
        pthread_mutex_unlock(&transaction_mutex);

        return TRANSACTION_STORAGE_ERROR;
    }

    /* Step 2: Apply the transaction to account balances. */
    if (apply_transaction(db, &tx) != 0)
    {
        storage_failed = 1;

        pthread_mutex_unlock(&db->mutex);
        pthread_mutex_unlock(&transaction_mutex);

        return TRANSACTION_STORAGE_ERROR;
    }

    /* Step 3: Persist the updated database. */
    if (database_save_locked(db) != 0)
    {
        /*
         * The prepare record is durable.
         * Stop further transactions; restart recovery will replay it.
         */
        storage_failed = 1;

        pthread_mutex_unlock(&db->mutex);
        pthread_mutex_unlock(&transaction_mutex);

        return TRANSACTION_STORAGE_ERROR;
    }

    /* Step 4: Persist the commit record. */
    if (append_record(JOURNAL_COMMIT, &tx) != 0)
    {
        storage_failed = 1;

        pthread_mutex_unlock(&db->mutex);
        pthread_mutex_unlock(&transaction_mutex);

        return TRANSACTION_STORAGE_ERROR;
    }

    journal_entries[journal_count - 1].committed = 1;

    *transaction_id = tx.transaction_id;

    pthread_mutex_unlock(&db->mutex);
    pthread_mutex_unlock(&transaction_mutex);

    return TRANSACTION_SUCCESS;
}

TransactionStatus transaction_deposit(
    Database *db,
    uint64_t account_id,
    int64_t amount_paise,
    uint64_t *transaction_id)
{
    return execute_transaction(
        db, TRANSACTION_DEPOSIT,
        account_id, 0, amount_paise, transaction_id);
}

TransactionStatus transaction_withdraw(
    Database *db,
    uint64_t account_id,
    int64_t amount_paise,
    uint64_t *transaction_id)
{
    return execute_transaction(
        db, TRANSACTION_WITHDRAWAL,
        account_id, 0, amount_paise, transaction_id);
}

TransactionStatus transaction_transfer(
    Database *db,
    uint64_t source_account,
    uint64_t destination_account,
    int64_t amount_paise,
    uint64_t *transaction_id)
{
    return execute_transaction(
        db, TRANSACTION_TRANSFER,
        source_account, destination_account,
        amount_paise, transaction_id);
}

/* Return the latest transactions involving an account. */
int transaction_get_history(
    uint64_t account_id,
    Transaction *records,
    size_t capacity,
    size_t *record_count)
{
    if (account_id == 0 || records == NULL ||
        record_count == NULL || capacity == 0)
        return -1;

    pthread_mutex_lock(&transaction_mutex);

    size_t count = 0;

    for (size_t i = 0; i < journal_count; i++)
    {
        Transaction *tx = &journal_entries[i].transaction;

        if (tx->source_account != account_id &&
            tx->destination_account != account_id)
            continue;

        if (count < capacity)
        {
            records[count++] = *tx;
        }
        else
        {
            /* Keep the most recent records. */
            memmove(records, records + 1,
                    (capacity - 1) * sizeof(Transaction));

            records[capacity - 1] = *tx;
        }
    }

    *record_count = count;

    pthread_mutex_unlock(&transaction_mutex);

    return 0;
}

void transaction_close(void)
{
    pthread_mutex_lock(&transaction_mutex);

    free(journal_entries);
    journal_entries = NULL;

    journal_count = 0;
    journal_capacity = 0;

    global_db = NULL;

    pthread_mutex_unlock(&transaction_mutex);
}
