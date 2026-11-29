
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <limits.h>
#include <pthread.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <openssl/evp.h>

#include "database.h"
#include "transaction.h"
#include "audit.h"

#define PORT 8080
#define BUFFER_SIZE 1024
#define MAX_CLIENTS 20

static Database db;
static pthread_mutex_t client_count_mutex = PTHREAD_MUTEX_INITIALIZER;
static int active_clients = 0;

typedef struct
{
    int socket_fd;
} ClientInfo;

static int send_all(int fd, const char *message)
{
    size_t length = strlen(message);
    size_t sent = 0;

    while (sent < length)
    {
        ssize_t n = send(fd, message + sent,
                         length - sent, MSG_NOSIGNAL);

        if (n < 0)
        {
            if (errno == EINTR)
                continue;

            return -1;
        }

        if (n == 0)
            return -1;

        sent += (size_t)n;
    }

    return 0;
}

static int receive_line(int fd, char *buffer, size_t size)
{
    size_t position = 0;

    if (size < 2)
        return -1;

    while (position < size - 1)
    {
        char ch;
        ssize_t n = recv(fd, &ch, 1, 0);

        if (n == 0)
            return 0;

        if (n < 0)
        {
            if (errno == EINTR)
                continue;

            return -1;
        }

        if (ch == '\n')
        {
            buffer[position] = '\0';
            return 1;
        }

        if (ch == '\r')
            continue;

        buffer[position++] = ch;
    }

    buffer[position] = '\0';
    return -1;
}

/*
 * Demonstration password hashing.
 * SHA-256 is not a production password-storage algorithm.
 * Upgrade to PBKDF2 or Argon2id before using real credentials.
 */
static int hash_password(const char *password, char output[HASH_SIZE])
{
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int digest_length = 0;

    if (EVP_Digest(password, strlen(password), digest,
                   &digest_length, EVP_sha256(), NULL) != 1)
        return -1;

    if (digest_length != 32)
        return -1;

    for (unsigned int i = 0; i < digest_length; i++)
    {
        snprintf(output + (i * 2), 3, "%02x", digest[i]);
    }

    output[64] = '\0';
    return 0;
}

static int valid_field(const char *value, size_t max_length)
{
    if (value == NULL || value[0] == '\0' ||
        strlen(value) >= max_length)
        return 0;

    if (strchr(value, '|') != NULL ||
        strchr(value, '\n') != NULL ||
        strchr(value, '\r') != NULL)
        return 0;

    return 1;
}

static int parse_amount(const char *value, int64_t *amount)
{
    char *end;
    long long parsed;

    if (value == NULL || value[0] == '\0')
        return -1;

    errno = 0;
    parsed = strtoll(value, &end, 10);

    if (errno != 0 || *end != '\0' || parsed <= 0)
        return -1;

    *amount = (int64_t)parsed;
    return 0;
}

static void send_error(int fd, const char *message)
{
    char response[256];

    snprintf(response, sizeof(response), "ERROR|%s\n", message);
    send_all(fd, response);
}

static int send_balance(int fd, uint64_t account_id)
{
    char response[128];
    int64_t balance = 0;
    int found = 0;

    pthread_mutex_lock(&db.mutex);

    Account *account = database_find_by_id(&db, account_id);

    if (account != NULL && account->active)
    {
        balance = account->balance_paise;
        found = 1;
    }

    pthread_mutex_unlock(&db.mutex);

    if (!found)
        return send_error(fd, "Account not found");

    snprintf(response, sizeof(response),
             "OK|BALANCE|%llu|%lld\n",
             (unsigned long long)account_id,
             (long long)balance);

    return send_all(fd, response);
}

static void handle_request(
    int fd,
    char *request,
    uint64_t *logged_in_account,
    char *logged_in_username)
{
    char *saveptr;
    char *command = strtok_r(request, "|", &saveptr);

    if (command == NULL)
    {
        send_error(fd, "Empty request");
        return;
    }

    /* Account registration */
    if (strcmp(command, "REGISTER") == 0)
    {
        char *name = strtok_r(NULL, "|", &saveptr);
        char *username = strtok_r(NULL, "|", &saveptr);
        char *password = strtok_r(NULL, "|", &saveptr);

        if (*logged_in_account != 0)
        {
            send_error(fd, "Logout before registering");
            return;
        }

        if (!valid_field(name, NAME_SIZE) ||
            !valid_field(username, USERNAME_SIZE) ||
            !valid_field(password, 128))
        {
            send_error(fd, "Invalid registration details");
            return;
        }

        char password_hash[HASH_SIZE];

        if (hash_password(password, password_hash) != 0)
        {
            send_error(fd, "Password processing failed");
            return;
        }

        uint64_t new_id;

        if (database_create_account(&db, name, username,
                                    password_hash, &new_id) != 0)
        {
            send_error(fd, "Account creation failed");
            return;
        }

        audit_log("REGISTER", username, new_id, 0,
                  "Account created");

        char response[128];

        snprintf(response, sizeof(response),
                 "OK|REGISTERED|%llu\n",
                 (unsigned long long)new_id);

        send_all(fd, response);
        return;
    }

    /* Login */
    if (strcmp(command, "LOGIN") == 0)
    {
        char *username = strtok_r(NULL, "|", &saveptr);
        char *password = strtok_r(NULL, "|", &saveptr);

        if (*logged_in_account != 0)
        {
            send_error(fd, "Already logged in");
            return;
        }

        if (!valid_field(username, USERNAME_SIZE) ||
            !valid_field(password, 128))
        {
            send_error(fd, "Invalid login details");
            return;
        }

        char password_hash[HASH_SIZE];
        uint64_t account_id;

        if (hash_password(password, password_hash) != 0)
        {
            send_error(fd, "Password processing failed");
            return;
        }

        if (database_authenticate(&db, username,
                                  password_hash, &account_id) != 0)
        {
            audit_log("LOGIN_FAILED", username, 0, 0,
                      "Authentication failed");

            send_error(fd, "Invalid username or password");
            return;
        }

        *logged_in_account = account_id;
        snprintf(logged_in_username, USERNAME_SIZE, "%s", username);

        audit_log("LOGIN", username, account_id, 0,
                  "Login successful");

        char response[128];

        snprintf(response, sizeof(response),
                 "OK|LOGIN|%llu\n",
                 (unsigned long long)account_id);

        send_all(fd, response);
        return;
    }

    /* All remaining banking operations require login. */
    if (*logged_in_account == 0)
    {
        send_error(fd, "Please login first");
        return;
    }

    /* Balance enquiry */
    if (strcmp(command, "BALANCE") == 0)
    {
        send_balance(fd, *logged_in_account);
        return;
    }

    /* Deposit */
    if (strcmp(command, "DEPOSIT") == 0)
    {
        char *amount_text = strtok_r(NULL, "|", &saveptr);
        int64_t amount;
        uint64_t tx_id = 0;

        if (parse_amount(amount_text, &amount) != 0)
        {
            send_error(fd, "Invalid amount in paise");
            return;
        }

        TransactionStatus status =
            transaction_deposit(&db, *logged_in_account,
                                amount, &tx_id);

        if (status != TRANSACTION_SUCCESS)
        {
            send_error(fd, "Deposit failed");
            return;
        }

        audit_log("DEPOSIT", logged_in_username,
                  *logged_in_account, tx_id,
                  "Deposit successful");

        char response[128];

        snprintf(response, sizeof(response),
                 "OK|DEPOSIT|%llu\n",
                 (unsigned long long)tx_id);

        send_all(fd, response);
        return;
    }

    /* Withdrawal */
    if (strcmp(command, "WITHDRAW") == 0)
    {
        char *amount_text = strtok_r(NULL, "|", &saveptr);
        int64_t amount;
        uint64_t tx_id = 0;

        if (parse_amount(amount_text, &amount) != 0)
        {
            send_error(fd, "Invalid amount in paise");
            return;
        }

        TransactionStatus status =
            transaction_withdraw(&db, *logged_in_account,
                                 amount, &tx_id);

        if (status != TRANSACTION_SUCCESS)
        {
            if (status == TRANSACTION_INSUFFICIENT_FUNDS)
                send_error(fd, "Insufficient balance");
            else
                send_error(fd, "Withdrawal failed");

            return;
        }

        audit_log("WITHDRAW", logged_in_username,
                  *logged_in_account, tx_id,
                  "Withdrawal successful");

        char response[128];

        snprintf(response, sizeof(response),
                 "OK|WITHDRAW|%llu\n",
                 (unsigned long long)tx_id);

        send_all(fd, response);
        return;
    }

    /* Transfer */
    if (strcmp(command, "TRANSFER") == 0)
    {
        char *destination_text = strtok_r(NULL, "|", &saveptr);
        char *amount_text = strtok_r(NULL, "|", &saveptr);

        char *end;
        errno = 0;

        unsigned long long destination =
            destination_text ? strtoull(destination_text, &end, 10) : 0;

        if (destination_text == NULL || errno != 0 ||
            *end != '\0' || destination == 0)
        {
            send_error(fd, "Invalid destination account");
            return;
        }

        int64_t amount;
        uint64_t tx_id = 0;

        if (parse_amount(amount_text, &amount) != 0)
        {
            send_error(fd, "Invalid amount in paise");
            return;
        }

        TransactionStatus status =
            transaction_transfer(&db, *logged_in_account,
                                 (uint64_t)destination,
                                 amount, &tx_id);

        if (status != TRANSACTION_SUCCESS)
        {
            if (status == TRANSACTION_INSUFFICIENT_FUNDS)
                send_error(fd, "Insufficient balance");
            else
                send_error(fd, "Transfer failed");

            return;
        }

        audit_log("TRANSFER", logged_in_username,
                  *logged_in_account, tx_id,
                  "Transfer successful");

        char response[128];

        snprintf(response, sizeof(response),
                 "OK|TRANSFER|%llu\n",
                 (unsigned long long)tx_id);

        send_all(fd, response);
        return;
    }

    /* Logout */
    if (strcmp(command, "LOGOUT") == 0)
    {
        audit_log("LOGOUT", logged_in_username,
                  *logged_in_account, 0,
                  "User logged out");

        *logged_in_account = 0;
        logged_in_username[0] = '\0';

        send_all(fd, "OK|LOGOUT\n");
        return;
    }

    send_error(fd, "Unknown command");
}

static void *handle_client(void *argument)
{
    ClientInfo *info = argument;
    int client_fd = info->socket_fd;

    free(info);

    uint64_t logged_in_account = 0;
    char logged_in_username[USERNAME_SIZE] = {0};

    send_all(client_fd, "OK|CONNECTED|BANKING_SERVER\n");

    char buffer[BUFFER_SIZE];

    while (1)
    {
        int result = receive_line(client_fd, buffer, sizeof(buffer));

        if (result <= 0)
            break;

        handle_request(client_fd, buffer,
                       &logged_in_account,
                       logged_in_username);
    }

    if (logged_in_account != 0)
    {
        audit_log("DISCONNECT", logged_in_username,
                  logged_in_account, 0,
                  "Client disconnected");
    }

    close(client_fd);

    pthread_mutex_lock(&client_count_mutex);
    active_clients--;
    pthread_mutex_unlock(&client_count_mutex);

    return NULL;
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);

    if (database_init(&db, ACCOUNT_FILE) != 0)
    {
        fprintf(stderr, "Database initialization failed\n");
        return 1;
    }

    if (transaction_init("transaction_journal.dat", &db) != 0)
    {
        fprintf(stderr, "Transaction journal initialization failed\n");
        database_close(&db);
        return 1;
    }

    if (audit_init("audit.log") != 0)
    {
        fprintf(stderr, "Audit initialization failed\n");
        transaction_close();
        database_close(&db);
        return 1;
    }

    int server_fd = socket(AF_INET, SOCK_STREAM, 0);

    if (server_fd < 0)
    {
        perror("socket");
        audit_close();
        transaction_close();
        database_close(&db);
        return 1;
    }

    int option = 1;

    setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR,
               &option, sizeof(option));

    struct sockaddr_in server_address;

    memset(&server_address, 0, sizeof(server_address));

    server_address.sin_family = AF_INET;
    server_address.sin_port = htons(PORT);

    /* Localhost only for initial testing. */
    server_address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    if (bind(server_fd, (struct sockaddr *)&server_address,
             sizeof(server_address)) < 0)
    {
        perror("bind");
        close(server_fd);
        audit_close();
        transaction_close();
        database_close(&db);
        return 1;
    }

    if (listen(server_fd, MAX_CLIENTS) < 0)
    {
        perror("listen");
        close(server_fd);
        audit_close();
        transaction_close();
        database_close(&db);
        return 1;
    }

    printf("Banking server listening on 127.0.0.1:%d\n", PORT);
    printf("Waiting for client connections...\n");

    while (1)
    {
        struct sockaddr_in client_address;
        socklen_t client_length = sizeof(client_address);

        int client_fd = accept(
            server_fd,
            (struct sockaddr *)&client_address,
            &client_length
        );

        if (client_fd < 0)
        {
            if (errno == EINTR)
                continue;

            perror("accept");
            continue;
        }

        pthread_mutex_lock(&client_count_mutex);

        if (active_clients >= MAX_CLIENTS)
        {
            pthread_mutex_unlock(&client_count_mutex);
            send_error(client_fd, "Server is full");
            close(client_fd);
            continue;
        }

        active_clients++;
        pthread_mutex_unlock(&client_count_mutex);

        ClientInfo *info = malloc(sizeof(ClientInfo));

        if (info == NULL)
        {
            close(client_fd);

            pthread_mutex_lock(&client_count_mutex);
            active_clients--;
            pthread_mutex_unlock(&client_count_mutex);

            continue;
        }

        info->socket_fd = client_fd;

        pthread_t thread;

        if (pthread_create(&thread, NULL, handle_client, info) != 0)
        {
            free(info);
            close(client_fd);

            pthread_mutex_lock(&client_count_mutex);
            active_clients--;
            pthread_mutex_unlock(&client_count_mutex);

            continue;
        }

        pthread_detach(thread);
    }

    close(server_fd);
    audit_close();
    transaction_close();
    database_close(&db);

    return 0;
}
