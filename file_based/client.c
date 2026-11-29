
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <sys/socket.h>

#define PORT 8080
#define BUFFER_SIZE 1024

/* Send all bytes to the server */
int send_all(int socket_fd, const char *message)
{
    int total = 0;
    int length = strlen(message);

    while (total < length)
    {
        int n = send(socket_fd,
                     message + total,
                     length - total,
                     0);

        if (n <= 0)
            return -1;

        total += n;
    }

    return total;
}

/* Receive one newline-terminated message */
int receive_line(int socket_fd, char *buffer, int size)
{
    int i = 0;
    char ch;

    while (i < size - 1)
    {
        int n = recv(socket_fd, &ch, 1, 0);

        if (n <= 0)
            return n;

        if (ch == '\n')
            break;

        buffer[i++] = ch;
    }

    buffer[i] = '\0';
    return i;
}

int main(int argc, char *argv[])
{
    int client_socket;
    char buffer[BUFFER_SIZE];

    struct sockaddr_in server_address;

    /* Use supplied IP, or localhost by default */
    const char *server_ip = "127.0.0.1";

    if (argc >= 2)
    {
        server_ip = argv[1];
    }

    /* Create TCP socket */
    client_socket = socket(AF_INET, SOCK_STREAM, 0);

    if (client_socket < 0)
    {
        perror("Socket creation failed");
        return 1;
    }

    /* Configure server address */
    memset(&server_address, 0, sizeof(server_address));

    server_address.sin_family = AF_INET;
    server_address.sin_port = htons(PORT);

    if (inet_pton(AF_INET,
                  server_ip,
                  &server_address.sin_addr) <= 0)
    {
        printf("Invalid server IP address\n");
        close(client_socket);
        return 1;
    }

    /* Connect to the server */
    if (connect(client_socket,
                (struct sockaddr *)&server_address,
                sizeof(server_address)) < 0)
    {
        perror("Connection failed");
        close(client_socket);
        return 1;
    }

    printf("Connected to banking server: %s\n", server_ip);

    /* Receive welcome message */
    int bytes = receive_line(client_socket,
                             buffer,
                             BUFFER_SIZE);

    if (bytes <= 0)
    {
        printf("Server disconnected.\n");
        close(client_socket);
        return 1;
    }

    printf("%s\n", buffer);

    /* Send messages to server */
    while (1)
    {
        printf("\nEnter message (type exit to quit): ");

        if (fgets(buffer, BUFFER_SIZE, stdin) == NULL)
            break;

        int exit_requested =
            (strcmp(buffer, "exit\n") == 0 ||
             strcmp(buffer, "exit") == 0);

        /* Ensure message ends with newline */
        int length = strlen(buffer);

        if (length > 0 && buffer[length - 1] != '\n')
        {
            if (send_all(client_socket, buffer) < 0 ||
                send_all(client_socket, "\n") < 0)
            {
                perror("Send failed");
                break;
            }
        }
        else
        {
            if (send_all(client_socket, buffer) < 0)
            {
                perror("Send failed");
                break;
            }
        }

        /* Receive server response */
        bytes = receive_line(client_socket,
                             buffer,
                             BUFFER_SIZE);

        if (bytes <= 0)
        {
            printf("Server disconnected.\n");
            break;
        }

        printf("Server: %s\n", buffer);

        if (exit_requested)
            break;
    }

    close(client_socket);

    printf("Client closed.\n");

    return 0;
}

