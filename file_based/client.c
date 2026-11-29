
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <errno.h>
#include <arpa/inet.h>
#include <sys/socket.h>

#define PORT 8080
#define BUFFER_SIZE 1024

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

        if (ch != '\r')
            buffer[position++] = ch;
    }

    buffer[position] = '\0';
    return -1;
}

static int send_request(int socket_fd, const char *request)
{
    char response[BUFFER_SIZE];

    if (send_all(socket_fd, request) != 0 ||
        send_all(socket_fd, "\n") != 0)
    {
        printf("Connection lost while sending request.\n");
        return -1;
    }

    int result = receive_line(socket_fd, response, sizeof(response));

    if (result <= 0)
    {
        printf("Server disconnected or response was invalid.\n");
        return -1;
    }

    printf("\nServer response: %s\n", response);

    return strncmp(response, "OK|", 3) == 0 ? 1 : 0;
}

static void clear_input_buffer(void)
{
    int ch;

    while ((ch = getchar()) != '\n' && ch != EOF)
    {
    }
}

static int read_number(const char *prompt, int *value)
{
    printf("%s", prompt);

    if (scanf("%d", value) != 1)
    {
        clear_input_buffer();
        printf("Invalid input.\n");
        return -1;
    }

    clear_input_buffer();
    return 0;
}

static int read_text(const char *prompt, char *buffer, size_t size)
{
    printf("%s", prompt);

    if (fgets(buffer, size, stdin) == NULL)
        return -1;

    buffer[strcspn(buffer, "\n")] = '\0';

    if (buffer[0] == '\0' ||
        strchr(buffer, '|') != NULL)
    {
        printf("Invalid or empty input.\n");
        return -1;
    }

    return 0;
}

static int read_amount(int64_t *amount)
{
    char input[64];
    char *end;
    long long value;

    if (read_text("Enter amount in paise: ",
                  input, sizeof(input)) != 0)
        return -1;

    errno = 0;
    value = strtoll(input, &end, 10);

    if (errno != 0 || *end != '\0' || value <= 0)
    {
        printf("Enter a valid positive amount in paise.\n");
        return -1;
    }

    *amount = (int64_t)value;
    return 0;
}

static void show_menu(void)
{
    printf("\n");
    printf("====================================\n");
    printf("       BANKING TRANSACTION SYSTEM\n");
    printf("====================================\n");
    printf("1. Register Account\n");
    printf("2. Login\n");
    printf("3. Check Balance\n");
    printf("4. Deposit\n");
    printf("5. Withdraw\n");
    printf("6. Transfer\n");
    printf("7. Logout\n");
    printf("8. Exit\n");
    printf("------------------------------------\n");
}

int main(int argc, char *argv[])
{
    const char *server_ip =
        argc > 1 ? argv[1] : "127.0.0.1";

    int socket_fd = socket(AF_INET, SOCK_STREAM, 0);

    if (socket_fd < 0)
    {
        perror("socket");
        return 1;
    }

    struct sockaddr_in server_address;

    memset(&server_address, 0, sizeof(server_address));

    server_address.sin_family = AF_INET;
    server_address.sin_port = htons(PORT);

    if (inet_pton(AF_INET, server_ip,
                  &server_address.sin_addr) != 1)
    {
        printf("Invalid server IP address.\n");
        close(socket_fd);
        return 1;
    }

    if (connect(socket_fd,
                (struct sockaddr *)&server_address,
                sizeof(server_address)) < 0)
    {
        perror("connect");
        close(socket_fd);
        return 1;
    }

    char response[BUFFER_SIZE];

    if (receive_line(socket_fd, response, sizeof(response)) <= 0)
    {
        printf("Could not receive server welcome message.\n");
        close(socket_fd);
        return 1;
    }

    printf("%s\n", response);

    int running = 1;

    while (running)
    {
        int choice;

        show_menu();

        if (read_number("Enter your choice: ", &choice) != 0)
            continue;

        char request[BUFFER_SIZE];
        char name[64];
        char username[32];
        char password[128];
        int64_t amount;
        int success;

        switch (choice)
        {
            case 1:
                if (read_text("Enter full name: ",
                              name, sizeof(name)) != 0)
                    break;

                if (read_text("Enter username: ",
                              username, sizeof(username)) != 0)
                    break;

                if (read_text("Enter password: ",
                              password, sizeof(password)) != 0)
                    break;

                snprintf(request, sizeof(request),
                         "REGISTER|%s|%s|%s",
                         name, username, password);

                success = send_request(socket_fd, request);

                memset(password, 0, sizeof(password));

                if (success < 0)
                    running = 0;

                break;

            case 2:
                if (read_text("Enter username: ",
                              username, sizeof(username)) != 0)
                    break;

                if (read_text("Enter password: ",
                              password, sizeof(password)) != 0)
                    break;

                snprintf(request, sizeof(request),
                         "LOGIN|%s|%s",
                         username, password);

                success = send_request(socket_fd, request);

                memset(password, 0, sizeof(password));

                if (success < 0)
                    running = 0;

                break;

            case 3:
                if (send_request(socket_fd, "BALANCE") < 0)
                    running = 0;

                break;

            case 4:
                if (read_amount(&amount) != 0)
                    break;

                snprintf(request, sizeof(request),
                         "DEPOSIT|%lld",
                         (long long)amount);

                if (send_request(socket_fd, request) < 0)
                    running = 0;

                break;

            case 5:
                if (read_amount(&amount) != 0)
                    break;

                snprintf(request, sizeof(request),
                         "WITHDRAW|%lld",
                         (long long)amount);

                if (send_request(socket_fd, request) < 0)
                    running = 0;

                break;

            case 6:
            {
                char destination[32];
                char *end;
                unsigned long long destination_id;

                if (read_text("Enter destination account ID: ",
                              destination, sizeof(destination)) != 0)
                    break;

                errno = 0;
                destination_id = strtoull(destination, &end, 10);

                if (errno != 0 || *end != '\0' ||
                    destination_id == 0)
                {
                    printf("Invalid account ID.\n");
                    break;
                }

                if (read_amount(&amount) != 0)
                    break;

                snprintf(request, sizeof(request),
                         "TRANSFER|%llu|%lld",
                         destination_id, (long long)amount);

                if (send_request(socket_fd, request) < 0)
                    running = 0;

                break;
            }

            case 7:
                success = send_request(socket_fd, "LOGOUT");

                if (success < 0)
                    running = 0;

                break;

            case 8:
                running = 0;
                break;

            default:
                printf("Invalid menu choice.\n");
        }
    }

    close(socket_fd);

    printf("\nClient disconnected.\n");

    return 0;
}
