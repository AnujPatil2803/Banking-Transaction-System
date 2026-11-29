
#include "database.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stdint.h>
#include <limits.h>
#include <unistd.h>

/* Database file format information */
#define DB_MAGIC 0x42414E4B
#define DB_VERSION 1
#define MAX_ACCOUNTS 100000

typedef struct
{
    uint32_t magic;
    uint32_t version;
    uint64_t count;
} DatabaseHeader;


/* Check whether a string is non-empty and fits its field */
static int valid_text(const char *text, size_t max_length)
{
    if (text == NULL || text[0] == '\0')
        return 0;

    return strlen(text) < max_length;
}


/* Validate a 64-character hexadecimal SHA-256 hash */
static int valid_hash(const char *hash)
{
    if (hash == NULL || strlen(hash) != 64)
        return 0;

    for (int i = 0; i < 64; i++)
    {
        if (!isxdigit((unsigned char)hash[i]))
            return 0;
    }

    return 1;
}


/* Find account by ID - caller must hold db->mutex */
Account *database_find_by_id(Database *db, uint64_t account_id)
{
    if (db == NULL || account_id == 0)
        return NULL;

    for (size_t i = 0; i < db->count; i++)
    {
        if (db->accounts[i].active &&
            db->accounts[i].account_id == account_id)
        {
            return &db->accounts[i];
        }
    }

    return NULL;
}


/* Find account by username - caller must hold db->mutex */
Account *database_find_by_username(Database *db, const char *username)
{
    if (db == NULL || username == NULL)
        return NULL;

    for (size_t i = 0; i < db->count; i++)
    {
        if (db->accounts[i].active &&
            strcmp(db->accounts[i].username, username) == 0)
        {
            return &db->accounts[i];
        }
    }

    return NULL;
}


/*
 * Save database to a temporary file and atomically replace
 * the existing database file.
 *
 * Caller must hold db->mutex.
 */
int database_save_locked(Database *db)
{
    if (db == NULL || db->filename[0] == '\0')
        return -1;

    char temp_filename[300];

    int written = snprintf(temp_filename,
                           sizeof(temp_filename),
                           "%s.tmp",
                           db->filename);

    if (written < 0 || (size_t)written >= sizeof(temp_filename))
        return -1;

    FILE *file = fopen(temp_filename, "wb");

    if (file == NULL)
    {
        perror("Unable to open temporary database");
        return -1;
    }

    DatabaseHeader header;

    header.magic = DB_MAGIC;
    header.version = DB_VERSION;
    header.count = db->count;

    int success = 1;

    if (fwrite(&header, sizeof(header), 1, file) != 1)
        success = 0;

    if (success && db->count > 0)
    {
        if (fwrite(db->accounts,
                   sizeof(Account),
                   db->count,
                   file) != db->count)
        {
            success = 0;
        }
    }

    if (success && fflush(file) != 0)
        success = 0;

    if (success && fsync(fileno(file)) != 0)
        success = 0;

    if (fclose(file) != 0)
        success = 0;

    if (!success)
    {
        perror("Database write failed");
        unlink(temp_filename);
        return -1;
    }

    if (rename(temp_filename, db->filename) != 0)
    {
        perror("Database replacement failed");
        unlink(temp_filename);
        return -1;
    }

    return 0;
}


/* Load database records from disk */
static int database_load(Database *db)
{
    FILE *file = fopen(db->filename, "rb");

    /* A missing database means a new, empty database */
    if (file == NULL)
    {
        if (access(db->filename, F_OK) != 0)
            return 0;

        perror("Unable to open database");
        return -1;
    }

    DatabaseHeader header;

    if (fread(&header, sizeof(header), 1, file) != 1)
    {
        fprintf(stderr, "Invalid database header\n");
        fclose(file);
        return -1;
    }

    if (header.magic != DB_MAGIC ||
        header.version != DB_VERSION ||
        header.count > MAX_ACCOUNTS)
    {
        fprintf(stderr, "Invalid or unsupported database file\n");
        fclose(file);
        return -1;
    }

    if (header.count > 0)
    {
        db->accounts = calloc((size_t)header.count, sizeof(Account));

        if (db->accounts == NULL)
        {
            perror("Memory allocation failed");
            fclose(file);
            return -1;
        }

        if (fread(db->accounts,
                  sizeof(Account),
                  (size_t)header.count,
                  file) != (size_t)header.count)
        {
            fprintf(stderr, "Incomplete account records\n");
            free(db->accounts);
            db->accounts = NULL;
            fclose(file);
            return -1;
        }
    }

    /* Reject unexpected trailing data */
    if (fgetc(file) != EOF)
    {
        fprintf(stderr, "Unexpected data in database file\n");
        free(db->accounts);
        db->accounts = NULL;
        fclose(file);
        return -1;
    }

    db->count = (size_t)header.count;
    db->capacity = db->count;

    fclose(file);

    return 0;
}


/* Initialize database and load existing accounts */
int database_init(Database *db, const char *filename)
{
    if (db == NULL || !valid_text(filename, sizeof(db->filename)))
        return -1;

    memset(db, 0, sizeof(Database));

    strcpy(db->filename, filename);

    if (pthread_mutex_init(&db->mutex, NULL) != 0)
    {
        fprintf(stderr, "Mutex initialization failed\n");
        return -1;
    }

    if (database_load(db) != 0)
    {
        free(db->accounts);
        db->accounts = NULL;
        pthread_mutex_destroy(&db->mutex);
        return -1;
    }

    printf("Database initialized. Accounts loaded: %zu\n",
           db->count);

    return 0;
}


/* Create a new account */
int database_create_account(
    Database *db,
    const char *holder_name,
    const char *username,
    const char *password_hash,
    uint64_t *new_account_id)
{
    if (db == NULL || new_account_id == NULL ||
        !valid_text(holder_name, NAME_SIZE) ||
        !valid_text(username, USERNAME_SIZE) ||
        !valid_hash(password_hash))
    {
        return -1;
    }

    *new_account_id = 0;

    pthread_mutex_lock(&db->mutex);

    /* Prevent duplicate usernames */
    if (database_find_by_username(db, username) != NULL)
    {
        pthread_mutex_unlock(&db->mutex);
        return -2;
    }

    if (db->count >= MAX_ACCOUNTS)
    {
        pthread_mutex_unlock(&db->mutex);
        return -1;
    }

    /* Find the next available account ID */
    uint64_t next_id = 1000000001ULL;

    for (size_t i = 0; i < db->count; i++)
    {
        if (db->accounts[i].account_id >= next_id)
        {
            if (db->accounts[i].account_id == UINT64_MAX)
            {
                pthread_mutex_unlock(&db->mutex);
                return -1;
            }

            next_id = db->accounts[i].account_id + 1;
        }
    }

    /* Expand memory when required */
    if (db->count == db->capacity)
    {
        size_t new_capacity =
            (db->capacity == 0) ? 10 : db->capacity * 2;

        if (new_capacity > MAX_ACCOUNTS)
            new_capacity = MAX_ACCOUNTS;

        Account *temp = realloc(
            db->accounts,
            new_capacity * sizeof(Account)
        );

        if (temp == NULL)
        {
            pthread_mutex_unlock(&db->mutex);
            return -1;
        }

        db->accounts = temp;
        db->capacity = new_capacity;
    }

    Account new_account;

    memset(&new_account, 0, sizeof(new_account));

    new_account.account_id = next_id;

    strcpy(new_account.holder_name, holder_name);
    strcpy(new_account.username, username);
    strcpy(new_account.password_hash, password_hash);

    new_account.balance_paise = 0;
    new_account.active = 1;

    db->accounts[db->count] = new_account;
    db->count++;

    /* Persist the new account */
    if (database_save_locked(db) != 0)
    {
        db->count--;
        pthread_mutex_unlock(&db->mutex);
        return -1;
    }

    *new_account_id = next_id;

    pthread_mutex_unlock(&db->mutex);

    return 0;
}


/* Authenticate user */
int database_authenticate(
    Database *db,
    const char *username,
    const char *password_hash,
    uint64_t *account_id)
{
    if (db == NULL || username == NULL ||
        !valid_hash(password_hash) || account_id == NULL)
    {
        return -1;
    }

    *account_id = 0;

    pthread_mutex_lock(&db->mutex);

    Account *account =
        database_find_by_username(db, username);

    if (account == NULL ||
        strcmp(account->password_hash, password_hash) != 0)
    {
        pthread_mutex_unlock(&db->mutex);
        return -1;
    }

    *account_id = account->account_id;

    pthread_mutex_unlock(&db->mutex);

    return 0;
}


/* Release database resources */
void database_close(Database *db)
{
    if (db == NULL)
        return;

    pthread_mutex_lock(&db->mutex);

    free(db->accounts);
    db->accounts = NULL;

    db->count = 0;
    db->capacity = 0;

    pthread_mutex_unlock(&db->mutex);

    pthread_mutex_destroy(&db->mutex);
}

