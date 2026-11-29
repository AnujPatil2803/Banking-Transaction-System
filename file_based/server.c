
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <pthread.h>

#define PORT 8080
#define BUFFER_SIZE 1024
#define MAX_CLIENTS 10

/* Read one newline-terminated message */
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

/* Send all bytes, even if send() sends only part */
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

/* Function executed by each client thread */
void *handle_client(void *arg)
{
    int client_socket = *(int *)arg;
    free(arg);

    char buffer[BUFFER_SIZE];

    printf("Client connected. Socket: %d\n", client_socket);

    send_all(client_socket,
             "Welcome to Banking Transaction System!\n");

    while (1)
    {
        int bytes = receive_line(client_socket,
                                 buffer,
                                 BUFFER_SIZE);

        if (bytes <= 0)
            break;

        printf("Client %d: %s\n", client_socket, buffer);

        if (strcmp(buffer, "exit") == 0)
        {
            send_all(client_socket,
                     "Disconnected from server.\n");
            break;
        }

        send_all(client_socket,
                 "Server received: ");

        send_all(client_socket, buffer);
        send_all(client_socket, "\n");
    }

    printf("Client disconnected. Socket: %d\n",
           client_socket);

    close(client_socket);

    return NULL;
}

int main()
{
    int server_socket;
    int *client_socket;

    struct sockaddr_in server_address;
    struct sockaddr_in client_address;

    socklen_t client_length = sizeof(client_address);

    pthread_t thread_id;

    /* Create TCP socket */
    server_socket = socket(AF_INET, SOCK_STREAM, 0);

    if (server_socket < 0)
    {
        perror("Socket creation failed");
        return 1;
    }

    /* Allow reuse of the server port */
    int opt = 1;

    setsockopt(server_socket,
               SOL_SOCKET,
               SO_REUSEADDR,
               &opt,
               sizeof(opt));

    /* Configure server address */
    memset(&server_address, 0, sizeof(server_address));

    server_address.sin_family = AF_INET;
    server_address.sin_addr.s_addr = INADDR_ANY;
    server_address.sin_port = htons(PORT);

    /* Bind socket to port */
    if (bind(server_socket,
             (struct sockaddr *)&server_address,
             sizeof(server_address)) < 0)
    {
        perror("Bind failed");
        close(server_socket);
        return 1;
    }

    /* Start listening */
    if (listen(server_socket, MAX_CLIENTS) < 0)
    {
        perror("Listen failed");
        close(server_socket);
        return 1;
    }

    printf("Banking server started on port %d\n", PORT);
    printf("Waiting for clients...\n");

    /* Accept multiple clients */
    while (1)
    {
        client_socket = malloc(sizeof(int));

        if (client_socket == NULL)
        {
            perror("Memory allocation failed");
            continue;
        }

        *client_socket = accept(
            server_socket,
            (struct sockaddr *)&client_address,
            &client_length
        );

        if (*client_socket < 0)
        {
            perror("Accept failed");
            free(client_socket);
            continue;
        }

        /* Create a separate thread for each client */
        if (pthread_create(&thread_id,
                           NULL,
                           handle_client,
                           client_socket) != 0)
        {
            perror("Thread creation failed");
            close(*client_socket);
            free(client_socket);
            continue;
        }

        pthread_detach(thread_id);
    }

    close(server_socket);
    return 0;
}
