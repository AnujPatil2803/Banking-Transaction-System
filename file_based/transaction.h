
#ifndef TRANSACTION_H
#define TRANSACTION_H

#include <stdint.h>
#include <stddef.h>

#include "database.h"

typedef enum
{
    TRANSACTION_DEPOSIT = 1,
    TRANSACTION_WITHDRAWAL = 2,
    TRANSACTION_TRANSFER = 3
} TransactionType;

typedef enum
{
    TRANSACTION_SUCCESS = 0,
    TRANSACTION_INVALID = -1,
    TRANSACTION_INSUFFICIENT_FUNDS = -2,
    TRANSACTION_ACCOUNT_NOT_FOUND = -3,
    TRANSACTION_STORAGE_ERROR = -4,
    TRANSACTION_DUPLICATE = -5
} TransactionStatus;

typedef struct
{
    uint64_t transaction_id;
    TransactionType type;

    uint64_t source_account;
    uint64_t destination_account;

    int64_t amount_paise;

    int64_t source_balance_after;
    int64_t destination_balance_after;

    char timestamp[32];

    int committed;
} Transaction;

/* Initialize journal and recover pending transactions. */
int transaction_init(const char *journal_filename, Database *db);

/* Banking operations. */
TransactionStatus transaction_deposit(
    Database *db,
    uint64_t account_id,
    int64_t amount_paise,
    uint64_t *transaction_id
);

TransactionStatus transaction_withdraw(
    Database *db,
    uint64_t account_id,
    int64_t amount_paise,
    uint64_t *transaction_id
);

TransactionStatus transaction_transfer(
    Database *db,
    uint64_t source_account,
    uint64_t destination_account,
    int64_t amount_paise,
    uint64_t *transaction_id
);

/* Retrieve transaction history for an account. */
int transaction_get_history(
    uint64_t account_id,
    Transaction *records,
    size_t capacity,
    size_t *record_count
);

void transaction_close(void);

#endif
