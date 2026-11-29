
#ifndef TRANSACTION_H
#define TRANSACTION_H

#include <stdint.h>
#include "database.h"

/* Transaction types */
typedef enum
{
    TRANSACTION_DEPOSIT = 1,
    TRANSACTION_WITHDRAWAL = 2,
    TRANSACTION_TRANSFER = 3

} TransactionType;


/* Transaction status */
typedef enum
{
    TRANSACTION_SUCCESS = 0,
    TRANSACTION_INVALID = -1,
    TRANSACTION_INSUFFICIENT_FUNDS = -2,
    TRANSACTION_ACCOUNT_NOT_FOUND = -3,
    TRANSACTION_STORAGE_ERROR = -4,
    TRANSACTION_DUPLICATE = -5

} TransactionStatus;


/* Transaction record */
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


/* Initialize transaction system and recover pending operations */
int transaction_init(const char *journal_filename,
                     Database *db);

/* Deposit money */
TransactionStatus transaction_deposit(
    Database *db,
    uint64_t account_id,
    int64_t amount_paise,
    uint64_t *transaction_id
);

/* Withdraw money */
TransactionStatus transaction_withdraw(
    Database *db,
    uint64_t account_id,
    int64_t amount_paise,
    uint64_t *transaction_id
);

/* Transfer money between accounts */
TransactionStatus transaction_transfer(
    Database *db,
    uint64_t source_account,
    uint64_t destination_account,
    int64_t amount_paise,
    uint64_t *transaction_id
);

/* Shutdown transaction system */
void transaction_close(void);

#endif

