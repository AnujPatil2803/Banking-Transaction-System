
#ifndef DATABASE_H
#define DATABASE_H

#include <stdint.h>
#include <stddef.h>
#include <pthread.h>

/* Account information */
#define NAME_SIZE 64
#define USERNAME_SIZE 32
#define HASH_SIZE 65

#define ACCOUNT_FILE "accounts.dat"

/* Account structure */
typedef struct
{
    uint64_t account_id;

    char holder_name[NAME_SIZE];
    char username[USERNAME_SIZE];

    /* Store password hash, never plaintext password */
    char password_hash[HASH_SIZE];

    /* Balance stored in paise to avoid floating-point errors */
    int64_t balance_paise;

    int active;

} Account;

/* Database structure */
typedef struct
{
    Account *accounts;

    size_t count;
    size_t capacity;

    char filename[256];

    /* Protects shared account data */
    pthread_mutex_t mutex;

} Database;

/* Database initialization and shutdown */
int database_init(Database *db, const char *filename);

void database_close(Database *db);

/* Account management */
int database_create_account(
    Database *db,
    const char *holder_name,
    const char *username,
    const char *password_hash,
    uint64_t *new_account_id
);

/* Account lookup */
Account *database_find_by_id(
    Database *db,
    uint64_t account_id
);

Account *database_find_by_username(
    Database *db,
    const char *username
);

/* Authentication */
int database_authenticate(
    Database *db,
    const char *username,
    const char *password_hash,
    uint64_t *account_id
);

/* Persistence */
int database_save_locked(Database *db);

#endif

