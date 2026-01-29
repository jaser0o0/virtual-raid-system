#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdio.h>
#include <errno.h>
#include <err.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <arpa/inet.h>
#include "net.h"
#include "jbod.h"

/* Socket descriptor for server connection */
int cli_sd = -1;

/**
 * Reads exactly the requested number of bytes from a file descriptor
 * Retries until all bytes are read or an error occurs
 * @param fd File descriptor to read from
 * @param size Number of bytes to read
 * @param dest Buffer to store the data
 * @return true if all bytes were read, false on error
 */
static bool read_exact_bytes(int fd, int size, uint8_t *dest) {
    int received = 0;
    
    /* Continue until we've got all the data */
    while (received < size) {
        /* Read remaining bytes */
        int current = read(fd, dest + received, size - received);
        
        /* Check for error or connection closed */
        if (current <= 0) {
            return false;
        }
        
        /* Update counter */
        received += current;
    }
    
    return true;
}

/**
 * Writes exactly the requested number of bytes to a file descriptor
 * Retries until all bytes are written or an error occurs
 * @param fd File descriptor to write to
 * @param size Number of bytes to write
 * @param src Buffer containing the data
 * @return true if all bytes were written, false on error
 */
static bool write_all_bytes(int fd, int size, uint8_t *src) {
    int sent = 0;
    
    /* Continue until all data is sent */
    while (sent < size) {
        /* Write remaining bytes */
        int current = write(fd, src + sent, size - sent);
        
        /* Check for error */
        if (current <= 0) {
            return false;
        }
        
        /* Update counter */
        sent += current;
    }
    
    return true;
}

/**
 * Extracts header fields from raw packet data
 * @param header_data Raw header buffer
 * @param out_len Output parameter for packet length
 * @param out_op Output parameter for operation code
 * @param out_ret Output parameter for return code
 */
static void parse_header(uint8_t *header_data, uint16_t *out_len, 
                          uint32_t *out_op, uint16_t *out_ret) {
    /* Extract fields using memory offsets */
    uint16_t net_len;
    uint32_t net_op;
    uint16_t net_ret;
    
    /* Copy from buffer to variables */
    memcpy(&net_len, header_data, sizeof(net_len));
    memcpy(&net_op, header_data + sizeof(net_len), sizeof(net_op));
    memcpy(&net_ret, header_data + sizeof(net_len) + sizeof(net_op), sizeof(net_ret));
    
    /* Convert from network to host byte order */
    *out_len = ntohs(net_len);
    *out_op = ntohl(net_op);
    *out_ret = ntohs(net_ret);
}

/**
 * Creates a packet from command parameters
 * @param with_block True if packet should include block data
 * @param operation JBOD operation code
 * @param blk Block data (or NULL if no block)
 * @param out_packet Output buffer for the complete packet
 * @return Size of the packet in bytes
 */
static uint16_t build_packet(bool with_block, uint32_t operation, 
                             uint8_t *blk, uint8_t *out_packet) {
    /* Calculate packet size */
    uint16_t packet_size = HEADER_LEN;
    if (with_block) {
        packet_size += JBOD_BLOCK_SIZE;
    }
    
    /* Format header fields in network byte order */
    uint16_t net_size = htons(packet_size);
    uint32_t net_op = htonl(operation);
    uint16_t net_ret = htons(0);  /* Always 0 for requests */
    
    /* Assemble header */
    uint8_t *ptr = out_packet;
    memcpy(ptr, &net_size, sizeof(net_size));
    ptr += sizeof(net_size);
    
    memcpy(ptr, &net_op, sizeof(net_op));
    ptr += sizeof(net_op);
    
    memcpy(ptr, &net_ret, sizeof(net_ret));
    ptr += sizeof(net_ret);
    
    /* Add block data if needed */
    if (with_block && blk != NULL) {
        memcpy(ptr, blk, JBOD_BLOCK_SIZE);
    }
    
    return packet_size;
}

/**
 * Receives and processes a JBOD response packet
 * @param sd Socket to read from
 * @param op Pointer to store operation code
 * @param ret Pointer to store return code
 * @param block Buffer to store block data (if present)
 * @return true on success, false on error
 */
static bool recv_packet(int sd, uint32_t *op, uint16_t *ret, uint8_t *block) {
    /* --- Stage 1: Read header --- */
    uint8_t header_buffer[HEADER_LEN];
    
    if (!read_exact_bytes(sd, HEADER_LEN, header_buffer)) {
        return false;
    }
    
    /* --- Stage 2: Parse header fields --- */
    uint16_t packet_length;
    uint32_t op_code;
    uint16_t status_code;
    
    parse_header(header_buffer, &packet_length, &op_code, &status_code);
    
    /* --- Stage 3: Output parsed values --- */
    *op = op_code;
    *ret = status_code;
    
    /* --- Stage 4: Handle block data if present --- */
    if (packet_length > HEADER_LEN) {
        /* Temporary storage if no caller buffer */
        uint8_t temp_block[JBOD_BLOCK_SIZE];
        uint8_t *block_buffer = (block != NULL) ? block : temp_block;
        
        /* Read the block data */
        if (!read_exact_bytes(sd, JBOD_BLOCK_SIZE, block_buffer)) {
            return false;
        }
    }
    
    return true;
}

/**
 * Constructs and sends a JBOD request packet
 * @param sd Socket descriptor to send to
 * @param op JBOD operation code
 * @param block Block data (NULL if not needed)
 * @return true on success, false on error
 */
static bool send_packet(int sd, uint32_t op, uint8_t *block) {
    /* --- Stage 1: Prepare packet --- */
    
    /* Allocate buffer for worst case (header + block) */
    uint8_t packet_buffer[HEADER_LEN + JBOD_BLOCK_SIZE];
    
    /* Determine if we need to include block data */
    bool includes_block = (block != NULL);
    
    /* Build the packet */
    uint16_t packet_size = build_packet(includes_block, op, block, packet_buffer);
    
    /* --- Stage 2: Send to server --- */
    return write_all_bytes(sd, packet_size, packet_buffer);
}

/**
 * Establishes a connection to the JBOD server
 * @param ip Server IP address
 * @param port Server port number
 * @return true if connection successful, false otherwise
 */
bool jbod_connect(const char *ip, uint16_t port) {
    /* --- Stage 1: Create socket --- */
    int sock_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (sock_fd < 0) {
        return false;
    }
    
    /* --- Stage 2: Prepare server address --- */
    struct sockaddr_in server_addr;
    memset(&server_addr, 0, sizeof(server_addr));
    server_addr.sin_family = AF_INET;
    server_addr.sin_port = htons(port);
    
    /* Convert IP string to binary address */
    if (inet_pton(AF_INET, ip, &server_addr.sin_addr) <= 0) {
        close(sock_fd);
        return false;
    }
    
    /* --- Stage 3: Connect to server --- */
    if (connect(sock_fd, (struct sockaddr *)&server_addr, sizeof(server_addr)) < 0) {
        close(sock_fd);
        return false;
    }
    
    /* --- Stage 4: Store socket descriptor --- */
    cli_sd = sock_fd;
    return true;
}

/**
 * Closes the connection to the JBOD server
 */
void jbod_disconnect(void) {
    if (cli_sd >= 0) {
        close(cli_sd);
        cli_sd = -1;
    }
}

/**
 * Executes a JBOD operation via the network connection
 * @param op JBOD operation code
 * @param block Block data buffer (for WRITE) or destination (for READ)
 * @return 0 on success, -1 on failure
 */
int jbod_client_operation(uint32_t op, uint8_t *block) {
    /* Verify connection is active */
    if (cli_sd < 0) {
        return -1;
    }
    
    /* --- Stage 1: Send request --- */
    if (!send_packet(cli_sd, op, block)) {
        return -1;
    }
    
    /* --- Stage 2: Receive response --- */
    uint32_t resp_op;
    uint16_t resp_status;
    
    if (!recv_packet(cli_sd, &resp_op, &resp_status, block)) {
        return -1;
    }
    
    /* --- Stage 3: Validate response --- */
    
    /* Verify operation code matches request */
    if (resp_op != op) {
        return -1;
    }
    
    /* Return status code (0 = success, non-zero = failure) */
    return (resp_status == 0) ? 0 : -1;
}
