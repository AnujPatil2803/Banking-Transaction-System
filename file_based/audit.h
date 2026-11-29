
#ifndef AUDIT_H
#define AUDIT_H

#include <stdint.h>

#define AUDIT_EVENT_SIZE 32
#define AUDIT_USERNAME_SIZE 32
#define AUDIT_DETAILS_SIZE 128

/*
 * Initialize the audit log.
 * Creates the log file if it does not exist.
 */
int audit_init(const char *filename);

/*
 * Record an event in the audit log.
 *
 * event       : Event type (LOGIN, DEPOSIT, WITHDRAW, etc.)
 * username    : User performing the operation
 * account_id  : Related account ID
 * transaction_id : Related transaction ID (0 if not applicable)
 * details     : Additional information
 */
int audit_log(
    const char *event,
    const char *username,
    uint64_t account_id,
    uint64_t transaction_id,
    const char *details
);

/* Release audit module resources. */
void audit_close(void);

#endif

