#ifndef _WIN32
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#ifndef _FILE_OFFSET_BITS
#define _FILE_OFFSET_BITS 64
#endif
#else
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0600
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <io.h>
#include <process.h>
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
#include <stdint.h>
#include <stdbool.h>
#include <assert.h>

#ifndef _WIN32
#include <sys/select.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <pthread.h>
#endif

#ifndef HAVE_FENSTER
#define HAVE_FENSTER 0
#endif
#if HAVE_FENSTER
#include "fenster.h"
#endif

#ifdef _WIN32
typedef SOCKET HostSocket;
#define BAD_SOCKET INVALID_SOCKET
#define socket_close closesocket
#define socket_nfds(s) 0 /* Winsock ignores select's first argument. */
#define disk_seek _lseeki64
#else
typedef int HostSocket;
#define BAD_SOCKET (-1)
#define socket_close close
#define socket_nfds(s) ((s) + 1)
#define disk_seek lseek
#ifndef O_BINARY
#define O_BINARY 0
#endif
#endif

unsigned int read32 ( unsigned int );
void dump_counters(void);

unsigned int read_register ( unsigned int );

#define ROM_START       0x00000000
#define RAM_START       0x40000000
#define PERIPH_START    0xE0000000
#define ESP_AT_TX       0xE0000040
#define ESP_AT_RX       0xE0000044
#define ESP_AT_STATUS   0xE0000048
#define HOST_SECONDS    0xE000004C

static int DBUGFETCH = 0;
static int DBUGRAM   = 0;
static int DBUGRAMW  = 0;
static int DBUGREG   = 0;
static int DBUG      = 0;
static int DBUGUART  = 0;
static int DBUGSTACK = 0;
static int DBUGPC    = 0;
static int DISS      = 0;
static int DISR      = 0;

#define MINUS_ONE   ((unsigned int)(~0))

#define ROMADDMASK 0xFFFFF
#define RAMADDMASK 0xFFFFF

#define ROMSIZE (ROMADDMASK+1)
#define RAMSIZE (RAMADDMASK+1)

unsigned short rom[ROMSIZE>>1];
unsigned short ram[RAMSIZE>>1];

#define CPSR_N (1<<31)
#define CPSR_Z (1<<30)
#define CPSR_C (1<<29)
#define CPSR_V (1<<28)
#define CPSR_Q (1<<27)
#define XPSR_FLAGS 0xF8000000u
#define XPSR_THUMB (1u<<24)
#define XPSR_STACK_ALIGN (1u<<9)

#define EXCEPTION_HARDFAULT 3
#define EXCEPTION_SVC 11
#define EXCEPTION_SYSTICK 15

#define CONTROL_SPSEL 2u
#define EXC_RETURN_HANDLER 0xFFFFFFF1u
#define EXC_RETURN_THREAD_MSP 0xFFFFFFF9u
#define EXC_RETURN_THREAD_PSP 0xFFFFFFFDu
#define SHPR2 0xE000ED1Cu
#define SHPR3 0xE000ED20u

unsigned int vcdcount;
unsigned int output_vcd = 0;
FILE *fpvcd;

#define SYSTICK_ENABLE      0x00000001
#define SYSTICK_TICKINT     0x00000002
#define SYSTICK_CLKSOURCE   0x00000004
#define SYSTICK_COUNTFLAG   0x00010000
#define SYSTICK_MASK        (SYSTICK_COUNTFLAG | SYSTICK_CLKSOURCE | SYSTICK_TICKINT | SYSTICK_ENABLE)

#define CALIB_TENMS         0x00FFFFFF
#define CALIB_SKEW          0x40000000
#define CALIB_NOREF         0x80000000

unsigned int systick_ctrl;
unsigned int systick_reload;
unsigned int systick_count;
unsigned int systick_calibrate;
static int systick_pending;
static int primask;
static unsigned int psp, control;
static unsigned int shpr2, shpr3;

void handle_disk(unsigned int wr);

#define MAX_DISK    4
unsigned int disk_count;
int disk_fd[MAX_DISK];
int64_t disk_size[MAX_DISK];
unsigned int disk_status;
unsigned int disk_buffer[128];
unsigned int disk_offset_low, disk_offset_high;
unsigned int disk_ide_id;

#define FB_BYTES_MAX 0x00F00000u
static uint32_t *frame_buffer;
static unsigned int fb_pixels;
unsigned int fb_width, fb_height;
unsigned int fb_port;

unsigned int halfadd;
unsigned int cpsr;
unsigned int active_exception;
unsigned int reg_norm[16]; // r13 stores MSP

static int using_psp(void)
{
    return !active_exception && (control & CONTROL_SPSEL);
}

unsigned int reg_event; //event register
typedef enum {NoWait=0,WaitForEvt,WaitForInt} WaitType;
WaitType waiting; //wait for

unsigned int cpuhz;
unsigned int cpuid;
unsigned int entry = 0;
const char *output_file_name;

#define THOR_MAXINPUT   (64 * 1024)

unsigned char input_buffer[THOR_MAXINPUT];
typedef enum {EvtKey, EvtButton} EvtType;
typedef struct {
    EvtType typ;
    int X, Y;
} INPUT_EVENT;
INPUT_EVENT input_event[THOR_MAXINPUT];
size_t input_read_ptr = 0, input_write_ptr = 0;
static HostSocket console_socket = BAD_SOCKET;
static int console_input_open = 1;
static int pending_console_byte = -1;

unsigned long clks;
unsigned long instructions;
unsigned long fetches;
unsigned long reads;
unsigned long writes;
unsigned long systick_ints;

#define MAX_SYM 4096
unsigned int symaddr[4096];
char *symbols[4096];

/* ESP-AT socket transport adapted from Oberon07-tools/lib/TCPSockets.c.
   Only DNS runs on worker threads. */
#ifdef _WIN32
static SRWLOCK resolver_lock = SRWLOCK_INIT;
#define ESP_LOCK() AcquireSRWLockExclusive(&resolver_lock)
#define ESP_UNLOCK() ReleaseSRWLockExclusive(&resolver_lock)
static int socket_error(void) { return WSAGetLastError(); }
static int busy(int e) {
    return e == WSAEWOULDBLOCK || e == WSAEINPROGRESS ||
           e == WSAEALREADY || e == WSAEINTR;
}
static uint32_t esp_milliseconds(void) { return (uint32_t)GetTickCount64(); }
static int nonblocking(HostSocket s) {
    u_long mode = 1;
    return ioctlsocket(s, FIONBIO, &mode);
}
#else
static pthread_mutex_t resolver_lock = PTHREAD_MUTEX_INITIALIZER;
#define ESP_LOCK() ((void)pthread_mutex_lock(&resolver_lock))
#define ESP_UNLOCK() ((void)pthread_mutex_unlock(&resolver_lock))
static int socket_error(void) { return errno; }
static int busy(int e) {
    return e == EWOULDBLOCK || e == EAGAIN || e == EINPROGRESS ||
           e == EALREADY || e == EINTR;
}
static uint32_t esp_milliseconds(void) {
    struct timespec ts = {0};
    (void)clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}
static int nonblocking(HostSocket s) {
    int flags = fcntl(s, F_GETFL);
    if (flags < 0 || fcntl(s, F_SETFL, flags | O_NONBLOCK) < 0) return -1;
    /* Do not inherit sockets across exec. */
    flags = fcntl(s, F_GETFD);
    if (flags >= 0) (void)fcntl(s, F_SETFD, flags | FD_CLOEXEC);
    return 0;
}
#endif

#ifndef INADDR_LOOPBACK
#define INADDR_LOOPBACK (0x7f000001u)
#endif

#define ESP_LINKS 5
#define ESP_CONNECT_TIMEOUT 10000u
#define ESP_PAYLOAD_MAX 1460
typedef enum { ESP_CLOSED, ESP_RESOLVING, ESP_CONNECTING, ESP_TCP, ESP_UDP } EspPhase;
/* resolver state: 0 idle, 1 running, 2 finished, 3 abandoned.
   A canceled running resolver retains its slot until getaddrinfo returns. */
typedef struct {
    int resolver_state, resolver_error;
    char host[256], service[8];
    struct addrinfo *addresses, *next;
    HostSocket socket;
    EspPhase phase;
    uint32_t started;
    struct sockaddr_in peer;
    int accepted;
    int udp_mode; /* ESP-AT peer update policy */
} Link;
static Link links[ESP_LINKS];
static int sockets_initialized;
static HostSocket listener = BAD_SOCKET;

static void esp_resolve(Link *p)
{
    struct addrinfo hints, *addresses = NULL;
    int error;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    error = getaddrinfo(p->host, p->service, &hints, &addresses);
    ESP_LOCK();
    if (p->resolver_state == 3) {
        if (addresses) freeaddrinfo(addresses);
        p->resolver_state = 0;
    } else {
        p->addresses = addresses;
        p->resolver_error = error;
        p->resolver_state = 2;
    }
    ESP_UNLOCK();
}
#ifdef _WIN32
static unsigned __stdcall resolver_thread(void *arg) {
    esp_resolve(arg);
    return 0;
}

static int start_resolver(Link *p)
{
    uintptr_t thread = _beginthreadex(NULL, 0, resolver_thread, p, 0, NULL);
    if (!thread) return -1;
    CloseHandle((HANDLE)thread);
    return 0;
}
#else
static void *resolver_thread(void *arg) {
    esp_resolve(arg);
    return NULL;
}

static int start_resolver(Link *p)
{
    pthread_t thread;
    pthread_attr_t attr;
    int result;

    if (pthread_attr_init(&attr) != 0) return -1;
    result = pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (!result) result = pthread_create(&thread, &attr, resolver_thread, p);
    (void)pthread_attr_destroy(&attr);
    return result ? -1 : 0;
}
#endif

static void esp_socket_close(int id)
{
    Link *p;
    if (!sockets_initialized || id < 0 || id >= ESP_LINKS) return;
    p = &links[id];
    if (p->socket != BAD_SOCKET) socket_close(p->socket);
    p->socket = BAD_SOCKET;
    p->phase = ESP_CLOSED;
    p->accepted = 0;
    ESP_LOCK();
    if (p->resolver_state == 1) p->resolver_state = 3;
    else if (p->resolver_state != 3) {
        if (p->addresses) freeaddrinfo(p->addresses);
        p->addresses = p->next = NULL;
        p->resolver_state = 0;
    }
    ESP_UNLOCK();
}

static void esp_socket_stop_listener(void)
{
    int i;
    if (listener != BAD_SOCKET) socket_close(listener);
    listener = BAD_SOCKET;
    for (i = 0; i < ESP_LINKS; ++i) {
        if (links[i].accepted) esp_socket_close(i);
    }
}

static int esp_socket_listen(int port)
{
    struct sockaddr_in address;
    HostSocket s;
    if (port < 1 || port > 65535 || listener != BAD_SOCKET) return -1;
    s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == BAD_SOCKET) return -1;
    { int one = 1; (void)setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof one); }
    memset(&address, 0, sizeof address);
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons((uint16_t)port);
    if (nonblocking(s) != 0 ||
        bind(s, (const struct sockaddr *)&address, sizeof address) != 0 ||
        listen(s, 1) != 0) {
        socket_close(s);
        return -1;
    }
    listener = s;
    return 0;
}

static int esp_socket_accept(void)
{
    int i, id = -1;
    HostSocket s;
    if (listener == BAD_SOCKET) return -1;
    for (i = 0; i < ESP_LINKS; ++i) {
        if (links[i].accepted) return -1;
        if (id < 0 && links[i].phase == ESP_CLOSED) id = i;
    }
    if (id < 0) return -1;
    s = accept(listener, NULL, NULL);
    if (s == BAD_SOCKET) return -1;
    if (nonblocking(s) != 0) { socket_close(s); return -1; }
#ifdef SO_NOSIGPIPE
    { int one = 1; (void)setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, (const char *)&one, sizeof one); }
#endif
    links[id].socket = s;
    links[id].phase = ESP_TCP;
    links[id].accepted = 1;
    return id;
}

static void esp_socket_close_all(void)
{
    int i;
    esp_socket_stop_listener();
    for (i = 0; i < ESP_LINKS; ++i) esp_socket_close(i);
}

static int esp_socket_start(int id, const char *host, int port)
{
    Link *p;
    size_t n;
    int result;
    if (id < 0 || id >= ESP_LINKS || port < 1 || port > 65535) return -1;
    n = strlen(host);
    if (!n || n >= sizeof links[0].host) return -1;
    p = &links[id];
    if (p->phase) return -1;
    ESP_LOCK();
    if (p->resolver_state != 0) { ESP_UNLOCK(); return -1; }
    memcpy(p->host, host, n + 1);
    snprintf(p->service, sizeof p->service, "%d", port);
    p->resolver_state = 1;
    p->resolver_error = 0;
    p->started = esp_milliseconds();
    p->phase = ESP_RESOLVING;
    result = start_resolver(p);
    if (result) { p->resolver_state = 0; p->phase = ESP_CLOSED; }
    ESP_UNLOCK();
    return result;
}

static void release_addresses(Link *p)
{
    ESP_LOCK();
    if (p->addresses) freeaddrinfo(p->addresses);
    p->addresses = p->next = NULL;
    p->resolver_state = 0;
    ESP_UNLOCK();
}

static int try_address(Link *p)
{
    int result, error;
    struct addrinfo *a;
    while ((a = p->next) != NULL) {
        p->next = a->ai_next;
        p->socket = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (p->socket == BAD_SOCKET) continue;
#ifndef _WIN32
        if (p->socket >= FD_SETSIZE) {
            socket_close(p->socket);
            p->socket = BAD_SOCKET;
            continue;
        }
#endif
#ifdef SO_NOSIGPIPE
        { int one = 1; (void)setsockopt(p->socket, SOL_SOCKET, SO_NOSIGPIPE, (const char *)&one, sizeof one); }
#endif
        if (nonblocking(p->socket) == 0) {
            result = connect(p->socket, a->ai_addr, a->ai_addrlen);
            if (result == 0) { p->phase = ESP_TCP; release_addresses(p); return 1; }
            error = socket_error();
            if (busy(error)) { p->phase = ESP_CONNECTING; return 0; }
        }
        socket_close(p->socket);
        p->socket = BAD_SOCKET;
    }
    release_addresses(p);
    p->phase = ESP_CLOSED;
    return -1;
}

static int esp_socket_poll(int id)
{
    Link *p;
    fd_set wr, ex;
    struct timeval zero;
    int state, result, error = 0;
    socklen_t length = sizeof error;
    if (id < 0 || id >= ESP_LINKS) return -1;
    p = &links[id];
    if (p->phase == ESP_TCP) return 1;
    if (!p->phase) return -1;
    if ((uint32_t)(esp_milliseconds() - p->started) >= ESP_CONNECT_TIMEOUT) {
        esp_socket_close(id); return -1;
    }
    if (p->phase == ESP_RESOLVING) {
        ESP_LOCK(); state = p->resolver_state; ESP_UNLOCK();
        if (state != 2) return 0;
        if (p->resolver_error) { esp_socket_close(id); return -1; }
        p->next = p->addresses;
        return try_address(p);
    }
    FD_ZERO(&wr); FD_ZERO(&ex);
    FD_SET(p->socket, &wr); FD_SET(p->socket, &ex);
    zero.tv_sec = 0; zero.tv_usec = 0;
    result = select(socket_nfds(p->socket), NULL, &wr, &ex, &zero);
    if (result == 0 || (result < 0 && busy(socket_error()))) return 0;
    if (result > 0 && getsockopt(p->socket, SOL_SOCKET, SO_ERROR, (char *)&error, &length) == 0 && !error) {
        p->phase = ESP_TCP; release_addresses(p); return 1;
    }
    socket_close(p->socket); p->socket = BAD_SOCKET;
    return try_address(p);
}

static int esp_socket_send(int id, const unsigned char *data, int offset, int count)
{
    int n, flags = 0;
    if (id < 0 || id >= ESP_LINKS || links[id].phase != ESP_TCP || offset < 0 || count < 0 || count > ESP_PAYLOAD_MAX || offset > ESP_PAYLOAD_MAX - count) return -1;
#ifdef MSG_NOSIGNAL
    flags = MSG_NOSIGNAL;
#endif
    n = (int)send(links[id].socket, (const char *)data + offset, count, flags);
    if (n < 0) return busy(socket_error()) ? 0 : -1;
    return n;
}

static int esp_socket_receive(int id, unsigned char *data, int count)
{
    int n;
    if (id < 0 || id >= ESP_LINKS || links[id].phase != ESP_TCP || count < 1 || count > 512) return -1;
    n = (int)recv(links[id].socket, (char *)data, count, 0);
    if (n < 0) return busy(socket_error()) ? 0 : -1;
    return n == 0 ? -1 : n;
}

static int esp_ipv4(struct sockaddr_in *address, const char *host, int port)
{
    memset(address, 0, sizeof *address);
    address->sin_family = AF_INET;
    address->sin_port = htons((uint16_t)port);
    return inet_pton(AF_INET, host, &address->sin_addr) == 1;
}

static int esp_socket_udp_start(int id, const char *host, int port, int local, int mode)
{
    Link *p;
    HostSocket s;
    struct sockaddr_in address, peer;
    int one = 1;
    if (id < 0 || id >= ESP_LINKS || port < 1 || port > 65535 ||
        local < 0 || local > 65535 || mode < 0 || mode > 2 || !esp_ipv4(&peer, host, port)) return -1;
    p = &links[id];
    if (p->phase) return -1;
    s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == BAD_SOCKET) return -1;
    memset(&address, 0, sizeof address);
    address.sin_family = AF_INET;
    address.sin_port = htons((uint16_t)local);
    if (nonblocking(s) != 0 ||
        setsockopt(s, SOL_SOCKET, SO_BROADCAST, (const char *)&one, sizeof one) != 0 ||
        bind(s, (const struct sockaddr *)&address, sizeof address) != 0) {
        socket_close(s);
        return -1;
    }
    p->socket = s;
    p->peer = peer;
    p->udp_mode = mode;
    p->phase = ESP_UDP;
    return 0;
}

static int esp_socket_udp_send(int id, const unsigned char *data, int count, const char *host, int port)
{
    struct sockaddr_in peer;
    int n;
    if (id < 0 || id >= ESP_LINKS || links[id].phase != ESP_UDP || count < 1 || count > ESP_PAYLOAD_MAX) return -1;
    peer = links[id].peer;
    if (host[0] && (port < 1 || port > 65535 || !esp_ipv4(&peer, host, port))) return -1;
    n = (int)sendto(links[id].socket, (const char *)data, count, 0,
                    (const struct sockaddr *)&peer, sizeof peer);
    if (n < 0) return busy(socket_error()) ? 0 : -1;
    return n == count ? 1 : -1;
}

static int esp_socket_udp_receive(int id, unsigned char *data, unsigned char *peer)
{
    struct sockaddr_in source;
    unsigned char packet[ESP_PAYLOAD_MAX + 1];
    int n, error;
    Link *p;
    socklen_t length = sizeof source;
    if (id < 0 || id >= ESP_LINKS || links[id].phase != ESP_UDP) return -1;
    p = &links[id];
    n = (int)recvfrom(p->socket, (char *)packet, sizeof packet, 0,
                      (struct sockaddr *)&source, &length);
    if (n < 0) {
        error = socket_error();
#ifdef _WIN32
        if (error == WSAECONNRESET || error == WSAECONNREFUSED || error == WSAEMSGSIZE) return 0;
#else
        if (error == ECONNREFUSED) return 0;
#endif
        return busy(error) ? 0 : -1;
    }
    if (n > ESP_PAYLOAD_MAX) return 0;
    if (p->udp_mode > 0) {
        if (p->udp_mode == 1 && (source.sin_addr.s_addr != p->peer.sin_addr.s_addr ||
                                source.sin_port != p->peer.sin_port)) p->udp_mode = 0;
        p->peer = source;
    }
    memcpy(data, packet, (size_t)n);
    memcpy(peer, &source.sin_addr.s_addr, 4);
    memcpy(peer + 4, &source.sin_port, 2);
    return n + 1;
}

static void init_sockets(void)
{
    int i;
    if (sockets_initialized) return;
#ifdef _WIN32
    WSADATA data;
    int error = WSAStartup(MAKEWORD(2, 2), &data);
    if (error != 0) {
        fprintf(stderr, "Cannot initialize Winsock (error %d)\n", error);
        exit(1);
    }
    /* Winsock must remain available until the process exits, including
       for detached DNS resolvers that may still be running. */
#endif
    for (i = 0; i < ESP_LINKS; ++i) links[i].socket = BAD_SOCKET;
    sockets_initialized = 1;
    (void)atexit(esp_socket_close_all);
}

/* ESP-AT UART protocol, ported from Oberon07-tools/Oberon0/TCPNet.Mod. */
enum { ESP_RX_SIZE = 8192, ESP_REPLY_SPACE = 1024, ESP_TCP_READ = 512 };
static struct {
    unsigned char rx[ESP_RX_SIZE];
    size_t head, count;
    char line[512];
    size_t length;
    bool echo, joined, discard, ip_info;
    bool connected[ESP_LINKS], udp[ESP_LINKS], accepted[ESP_LINKS];
    int opening, sending, wanted, collected, sent;
    unsigned char payload[ESP_PAYLOAD_MAX];
    char send_host[256];
    int send_port;
} esp;

static size_t esp_room(void)
{
    return sizeof esp.rx - esp.count;
}

static void esp_put(unsigned char ch)
{
    assert(esp_room() != 0);
    esp.rx[(esp.head + esp.count) % sizeof esp.rx] = ch;
    ++esp.count;
}

static void esp_text(const char *text)
{
    while (*text) esp_put(*text++);
}

static void esp_number(int number)
{
    char digits[12];
    snprintf(digits, sizeof digits, "%d", number);
    esp_text(digits);
}

static void esp_reply(bool ok)
{
    esp_text(ok ? "\r\nOK\r\n" : "\r\nERROR\r\n");
}

static void esp_event(int id, const char *event)
{
    esp_text("\r\n");
    esp_number(id);
    esp_put(',');
    esp_text(event);
    esp_text("\r\n");
}

static bool esp_match(const char **input, const char *prefix)
{
    size_t length = strlen(prefix);

    if (strncmp(*input, prefix, length) != 0) return false;
    *input += length;
    return true;
}

static void esp_skip(const char **input)
{
    while (**input == ' ') ++*input;
}

static bool esp_comma(const char **input)
{
    esp_skip(input);
    return esp_match(input, ",");
}

static bool esp_end(const char *input)
{
    esp_skip(&input);
    return *input == '\0';
}

static bool esp_decimal(const char **input, int *value)
{
    const char *start;
    int number = 0;

    esp_skip(input);
    start = *input;
    while (**input >= '0' && **input <= '9') {
        number = number * 10 + **input - '0';
        if (number > 65535) return false;
        ++*input;
    }
    *value = number;
    return *input != start;
}

static bool esp_quoted(const char **input, char *value, size_t capacity)
{
    size_t length = 0;

    esp_skip(input);
    if (!esp_match(input, "\"")) return false;
    while (**input && **input != '"') {
        unsigned char ch = *(*input)++;
        if (ch == '\\' && **input) ch = *(*input)++;
        if (ch < ' ' || length + 1 >= capacity) return false;
        value[length++] = ch;
    }
    value[length] = '\0';
    return esp_match(input, "\"");
}

static void esp_disconnect(int id)
{
    esp_socket_close(id);
    esp.connected[id] = esp.accepted[id] = false;
    esp_event(id, "CLOSED");
}

static void esp_close(void)
{
    esp_socket_close_all();
    memset(esp.connected, 0, sizeof esp.connected);
    memset(esp.udp, 0, sizeof esp.udp);
    memset(esp.accepted, 0, sizeof esp.accepted);
    esp.opening = esp.sending = -1;
}

static void esp_reset(void)
{
    esp_close();
    esp.head = esp.count = esp.length = 0;
    esp.echo = esp.joined = true;
    esp.discard = esp.ip_info = false;
}

static void esp_connect(const char *input)
{
    int id, port, local = 0, mode = 0;
    char protocol[4], host[256];

    if (!esp_decimal(&input, &id) || !esp_comma(&input) ||
        !esp_quoted(&input, protocol, sizeof protocol) || !esp_comma(&input) ||
        !esp_quoted(&input, host, sizeof host) || !esp_comma(&input) ||
        !esp_decimal(&input, &port) || !port || id >= ESP_LINKS ||
        !esp.joined || esp.connected[id]) {
        esp_reply(false);
        return;
    }

    if (!strcmp(protocol, "TCP") && esp_end(input) &&
        esp_socket_start(id, host, port) == 0) {
        esp.opening = id;
        esp.udp[id] = false;
        return;
    }

    if (!strcmp(protocol, "UDP") &&
        (esp_end(input) ||
         (esp_comma(&input) && esp_decimal(&input, &local) &&
          (esp_end(input) || (esp_comma(&input) && esp_decimal(&input, &mode))))) &&
        esp_end(input) && esp_socket_udp_start(id, host, port, local, mode) == 0) {
        esp.udp[id] = esp.connected[id] = true;
        esp_event(id, "CONNECT");
        esp_reply(true);
        return;
    }

    esp_reply(false);
}

static void esp_begin_send(const char *input)
{
    int id, count;

    esp.send_host[0] = '\0';
    esp.send_port = 0;
    if (!esp_decimal(&input, &id) || !esp_comma(&input) ||
        !esp_decimal(&input, &count) || id >= ESP_LINKS ||
        !esp.connected[id] || count < 1 || count > ESP_PAYLOAD_MAX ||
        (!esp_end(input) &&
         (!esp.udp[id] || !esp_comma(&input) ||
          !esp_quoted(&input, esp.send_host, sizeof esp.send_host) ||
          !esp.send_host[0] || !esp_comma(&input) ||
          !esp_decimal(&input, &esp.send_port) || !esp.send_port ||
          !esp_end(input)))) {
        esp_reply(false);
        return;
    }
    esp.sending = id;
    esp.wanted = count;
    esp.collected = esp.sent = 0;
    esp_reply(true);
    esp_text("> ");
}

static void esp_execute(void)
{
    static const char *const setup[] = {
        "AT", "AT+CWMODE=1", "AT+CIPMODE=0", "AT+CIPMUX=1",
        "AT+CIPRECVMODE=0", "AT+CIPSERVERMAXCONN=1"
    };
    const char *input = esp.line;
    int id, port;

    esp.line[esp.length] = '\0';
    esp.length = 0;
    if (esp.echo) {
        esp_text(input);
        esp_text("\r\n");
    }
    for (size_t i = 0; i < sizeof setup / sizeof *setup; ++i) {
        if (!strcmp(input, setup[i])) {
            esp_reply(true);
            return;
        }
    }

    if (!strcmp(input, "ATE0") || !strcmp(input, "ATE1")) {
        esp.echo = input[3] == '1';
        esp_reply(true);
    } else if (!strcmp(input, "AT+CIPDINFO=0") || !strcmp(input, "AT+CIPDINFO=1")) {
        esp.ip_info = input[12] == '1';
        esp_reply(true);
    } else if (!strcmp(input, "AT+CIPSERVER=0,1")) {
        for (id = 0; id < ESP_LINKS; ++id)
            if (esp.accepted[id]) esp_disconnect(id);
        esp_socket_stop_listener();
        esp_reply(true);
    } else if (!strcmp(input, "AT+RST")) {
        esp_reset();
        esp_reply(true);
        esp_text("ready\r\n");
    } else if (!strcmp(input, "AT+CWQAP")) {
        for (id = 0; id < ESP_LINKS; ++id)
            if (esp.connected[id]) esp_event(id, "CLOSED");
        esp_close();
        esp.joined = false;
        esp_text("WIFI DISCONNECT\r\n");
        esp_reply(true);
    } else if (esp_match(&input, "AT+CWJAP=")) {
        char ssid[256], password[256];
        bool ok = esp_quoted(&input, ssid, sizeof ssid) && esp_comma(&input) &&
                  esp_quoted(&input, password, sizeof password) && esp_end(input);
        if (ok) {
            esp.joined = true;
            esp_text("WIFI CONNECTED\r\nWIFI GOT IP\r\n");
        }
        esp_reply(ok);
    } else if (esp_match(&input, "AT+CIPSERVER=1,")) {
        esp_reply(esp_decimal(&input, &port) && esp_end(input) && esp.joined &&
                  esp_socket_listen(port) == 0);
    } else if (esp_match(&input, "AT+CIPSTART=")) {
        esp_connect(input);
    } else if (esp_match(&input, "AT+CIPSEND=")) {
        esp_begin_send(input);
    } else if (esp_match(&input, "AT+CIPCLOSE=")) {
        bool ok = esp_decimal(&input, &id) && id < ESP_LINKS &&
                  esp_end(input) && esp.connected[id];
        if (ok) esp_disconnect(id);
        esp_reply(ok);
    } else {
        esp_reply(false);
    }
}

static void esp_flush_send(void)
{
    int id = esp.sending, result;

    if (!esp.connected[id]) {
        result = -1;
    } else if (esp.udp[id]) {
        result = esp_socket_udp_send(id, esp.payload, esp.wanted,
                                     esp.send_host, esp.send_port);
    } else {
        result = esp_socket_send(id, esp.payload, esp.sent, esp.wanted - esp.sent);
        if (result < 0) {
            esp_disconnect(id);
        } else {
            esp.sent += result;
            result = esp.sent == esp.wanted;
        }
    }
    if (result != 0) {
        esp_text(result > 0 ? "SEND OK\r\n" : "SEND FAIL\r\n");
        esp.sending = -1;
    }
}

static void esp_receive(int id)
{
    unsigned char data[ESP_PAYLOAD_MAX], peer[6];
    bool udp = esp.udp[id];
    int size;

    if (esp_room() < ESP_REPLY_SPACE + (udp ? ESP_PAYLOAD_MAX : ESP_TCP_READ) + 64)
        return;
    if (udp) {
        size = esp_socket_udp_receive(id, data, peer);
    } else {
        size = esp_socket_receive(id, data, ESP_TCP_READ);
    }

    if (size < 0) {
        esp_disconnect(id);
        if (esp.sending == id) {
            esp_text("SEND FAIL\r\n");
            esp.sending = -1;
        }
        return;
    }
    if (!size) return;
    if (udp) --size; /* UDP transport represents an empty datagram as 1. */

    esp_text("\r\n+IPD,");
    esp_number(id);
    esp_put(',');
    esp_number(size);
    if (udp && esp.ip_info) {
        esp_text(",\"");
        for (int i = 0; i < 4; ++i) {
            if (i) esp_put('.');
            esp_number(peer[i]);
        }
        esp_text("\",");
        esp_number(256 * peer[4] + peer[5]);
    }
    esp_put(':');
    for (int i = 0; i < size; ++i) esp_put(data[i]);
}

static void esp_cycle(void)
{
    if (esp_room() >= ESP_REPLY_SPACE) {
        int id = esp_socket_accept();
        if (id >= 0) {
            esp.connected[id] = esp.accepted[id] = true;
            esp.udp[id] = false;
            esp_event(id, "CONNECT");
        }
        if (esp.opening >= 0) {
            id = esp.opening;
            int result = esp_socket_poll(id);
            if (result > 0) {
                esp.connected[id] = true;
                esp_event(id, "CONNECT");
                esp_reply(true);
            } else if (result < 0) {
                esp_socket_close(id);
                esp_reply(false);
            }
            if (result != 0) esp.opening = -1;
        }
        if (esp.sending >= 0 && esp.collected == esp.wanted) esp_flush_send();
    }
    for (int id = 0; id < ESP_LINKS; ++id)
        if (esp.connected[id]) esp_receive(id);
}

static bool esp_tx_ready(void)
{
    return esp_room() >= ESP_REPLY_SPACE && esp.opening < 0 &&
           (esp.sending < 0 || esp.collected < esp.wanted);
}

static unsigned int esp_at_status(void)
{
    esp_cycle();
    return (esp.count ? 1u : 0u) | (esp_tx_ready() ? 2u : 0u);
}

static unsigned int esp_at_read(void)
{
    esp_cycle();
    if (!esp.count) return 0;
    unsigned char byte = esp.rx[esp.head];
    esp.head = (esp.head + 1) % sizeof esp.rx;
    --esp.count;
    return byte;
}

static void esp_at_write(unsigned char byte)
{
    /* A prior status read can report ready. Do not poll sockets again
       before committing that byte, lest a new packet fill the RX queue. */
    if (!esp_tx_ready()) return;
    if (esp.sending >= 0) {
        esp.payload[esp.collected++] = byte;
    } else if (byte == '\n') {
        if (esp.discard) {
            esp_reply(false);
            esp.discard = false;
            esp.length = 0;
        } else {
            if (esp.length && esp.line[esp.length - 1] == '\r') --esp.length;
            esp_execute();
        }
    } else if (!esp.discard) {
        if ((byte < ' ' && byte != '\r') || esp.length == sizeof esp.line - 1)
            esp.discard = true;
        else
            esp.line[esp.length++] = byte;
    }
}

//-------------------------------------------------------------------
int input_char(int c, EvtType typ, int X, int Y)
{
    size_t next = input_write_ptr + 1;

    reg_event = 1;
    if (next == THOR_MAXINPUT) next = 0;
    if (next == input_read_ptr) return c; // queue full
    input_buffer[input_write_ptr] = c;
    input_event[input_write_ptr].typ = typ;
    input_event[input_write_ptr].X = X;
    input_event[input_write_ptr].Y = Y;
    input_write_ptr = next;
    return c;
}
//-------------------------------------------------------------------
#if HAVE_FENSTER
static struct fenster window;
static uint32_t last_frame;
static unsigned int mouse_presses;
static int press_x, press_y, sampled_x, sampled_y;

static void fb_key(int key, int x, int y)
{
    input_char(key, EvtKey, x, y);
}

static void fb_button(int button, int x, int y)
{
    if (button >= 1 && button <= 3) {
        mouse_presses |= 1u << (button - 1);
        press_x = x;
        press_y = y;
    }
    input_char(128 + button, EvtButton, x, y);
}

static void fb_close(void)
{
    fenster_close(&window);
    free(frame_buffer);
}

static void fb_open(void)
{
    window.title = "Thumbulator";
    window.width = fb_width;
    window.height = fb_height;
    window.buf = frame_buffer;
    window.ctrl_left_is_middle = 1;
    window.on_key = fb_key;
    window.on_button = fb_button;
    if (fenster_open(&window) != 0) {
        fprintf(stderr, "Cannot open the Thumbulator window\n");
        exit(1);
    }
    last_frame = esp_milliseconds() - 16;
    atexit(fb_close);
}

static void fb_poll(void)
{
    uint32_t now = esp_milliseconds();
    if (now - last_frame < 16) return;
    last_frame = now;
    if (fenster_loop(&window) != 0) {
        dump_counters();
        exit(0);
    }
}
#endif
//-------------------------------------------------------------------
void init_syms()
{
    memset(symaddr, 0, sizeof(symaddr));
    memset(symbols, 0, sizeof(symbols));
}
//-------------------------------------------------------------------
void add_sym(unsigned int addr, char *sym)
{
    unsigned int h;
    int i;

    h = addr & (MAX_SYM-1);
    for (i = 0; i < MAX_SYM; i++) {
        if (symbols[h] == NULL) {
            symaddr[h] = addr;
            symbols[h] = strdup(sym);
            return;
        }
        if (++h == MAX_SYM)
            h = 0;
    }
}
//-------------------------------------------------------------------
char *get_sym(unsigned int addr)
{
    unsigned int h;
    int i;

    h = addr & (MAX_SYM-1);
    for (i = 0; i < MAX_SYM; i++) {
        if (symbols[h] == NULL)
            return NULL;
        else if (symaddr[h] == addr)
            return symbols[h];
        if (++h == MAX_SYM)
            h = 0;
    }
    return NULL;
}
//-------------------------------------------------------------------
void load_syms(const char *name)
{
    FILE *fin;
    char buf[1024], *p, where[32], sym[128];
    unsigned int adr;
    int i;

    fin = fopen(name, "r");
    if (!fin) {
        fprintf(stderr,"Cannot open %s!\n",name);
        exit(1);
    }
    p = fgets(buf, sizeof(buf), fin);
    while (p) {
        while (*p && isspace(*p)) p++;
        i = 0;
        while (*p && !isspace(*p))
            sym[i++] = *p++;
        sym[i] = 0;
        while (*p && isspace(*p)) p++;
        i = 0;
        while (*p && !isspace(*p))
            where[i++] = *p++;
        where[i] = 0;

        if (*where && *sym) {
            adr = strtol(where, (char**)NULL, 16); 
            //fprintf(stderr,"adding %08x %s\n", adr, sym);
            add_sym(adr, sym);
        }
        p = fgets(buf, sizeof(buf), fin);
    }
    fclose(fin);
}
//-------------------------------------------------------------------
void dump_registers(void) {
    int i;
    static const char *flags="NZCVQ000000000000000000000000000";
    unsigned int mask;
    const char *p;

    fprintf(stderr, "\nRegisters:\n");
    fprintf(stderr, "cpsr: ");
    mask = 0x80000000;
    for (p=&flags[0];*p;p++) {
        if ('0' == *p) fprintf(stderr,"%c",(cpsr&mask)?'1':'0');
        else fprintf(stderr,"%c",(cpsr&mask)?*p:'-');
        mask >>= 1;
    }
    fprintf(stderr,"\n");
    for (i = 0; i < 16; i++) {
        switch (i) {
            case 13: fprintf(stderr, "  sp: "); break;
            case 14: fprintf(stderr, "  lr: "); break;
            case 15: fprintf(stderr, "  pc: "); break;
            default: fprintf(stderr, " %sr%d: ", i < 10 ? " " : "", i); break;
        }
        fprintf(stderr, "%08x   ", i == 13 && using_psp() ? psp : reg_norm[i]);
        if (0 == ((i+1) % 4)) fprintf(stderr,"\n");
    }
    fprintf(stderr,"\n");
}       
//-------------------------------------------------------------------
#ifndef CODE_PAGE_BYTES
#define CODE_PAGE_BYTES 128
#endif
#if CODE_PAGE_BYTES != 64 && CODE_PAGE_BYTES != 128
#error CODE_PAGE_BYTES must be 64 or 128
#endif

enum { PAGE_SLOTS = CODE_PAGE_BYTES / 2, PAGE_COUNT = ROMSIZE / CODE_PAGE_BYTES };
enum { NO_TRACE_SUFFIX = 2 };

typedef struct {
    uint32_t operand; // Immediate, register list, or third register
    uint8_t reg1, reg2;
    uint8_t width; // Fetched halfwords. Zero marks a slot on a cold page.
} DecodedInstruction;

typedef int (*InstructionExecutor)(unsigned int pc, const DecodedInstruction *decoded);

typedef struct {
    InstructionExecutor func[PAGE_SLOTS];
    DecodedInstruction decoded[PAGE_SLOTS];
} CodePage;

// One directory entry per physical ROM page. Pages live until the run ends.
static CodePage *code_pages[PAGE_COUNT];

#if PAGE_STATS
static unsigned long pages_decoded, page_instructions, single_instructions;
#define COUNT_PAGE_INSTRUCTION() (++page_instructions)
#else
#define COUNT_PAGE_INSTRUCTION() ((void)0)
#endif

void dump_counters ( void )
{
#if PAGE_STATS
    fprintf(stderr, "pages decoded=%lu page instructions=%lu single instructions=%lu "
            "page bytes=%zu directory bytes=%zu\n", pages_decoded,
            page_instructions, single_instructions, sizeof(CodePage), sizeof(code_pages));
#endif
    printf("\n\n");
    printf("clocks       %lu\n",clks);
    printf("instructions %lu (CPI %.2f)\n",instructions,(clks + 0.0)/instructions);
    printf("fetches      %lu\n",fetches);
    printf("reads        %lu\n",reads);
    printf("writes       %lu\n",writes);
    printf("memcycles    %lu\n",fetches+reads+writes);
    printf("systick_ints %lu\n",systick_ints);
}
//-------------------------------------------------------------------
unsigned int fetch16 ( unsigned int addr )
{
    unsigned int data;

    fetches++;

if(DBUGFETCH) fprintf(stderr,"fetch16(0x%08X)=",addr);
if(DBUG) fprintf(stderr,"fetch16(0x%08X)=",addr);
    switch(addr&0xF0000000)
    {
        case ROM_START: //ROM
            addr&=ROMADDMASK;

//if(addr<0x50)
//{
//    fprintf(stderr,"fetch16(0x%08X), abort\n",addr);
//    exit(1);
//}

            addr>>=1;
            data=rom[addr];
if(DBUGFETCH) fprintf(stderr,"0x%04X\n",data);
if(DBUG) fprintf(stderr,"0x%04X\n",data);
            return(data);
        case RAM_START: //RAM
            addr&=RAMADDMASK;
            addr>>=1;
            data=ram[addr];
if(DBUGFETCH) fprintf(stderr,"0x%04X\n",data);
if(DBUG) fprintf(stderr,"0x%04X\n",data);
            return(data);
    }
    fprintf(stderr,"\nfetch16(0x%08X), abort pc = 0x%04X\n",addr,read_register(15));
    exit(1);
}
//-------------------------------------------------------------------
unsigned int fetch32 ( unsigned int addr )
{
    unsigned int data;

if(DBUGFETCH) fprintf(stderr,"fetch32(0x%08X)=",addr);
if(DBUG) fprintf(stderr,"fetch32(0x%08X)=",addr);
    switch(addr&0xF0000000)
    {
        case ROM_START: //ROM
            if(addr<0x50)
            {
                data=read32(addr);
if(DBUGFETCH) fprintf(stderr,"0x%08X\n",data);
if(DBUG) fprintf(stderr,"0x%08X\n",data);
                if(addr==0x00000000) return(data);
                if(addr==0x00000004) return(data);
                if(addr==4*EXCEPTION_HARDFAULT) return(data);
                if(addr==4*EXCEPTION_SVC) return(data);
                if(addr==4*EXCEPTION_SYSTICK) return(data);
                fprintf(stderr,"\nfetch32(0x%08X), abort pc = 0x%04X\n",addr,read_register(15));
                exit(1);
            }
        case RAM_START: //RAM
            //data=fetch16(addr+0);
            //data|=((unsigned int)fetch16(addr+2))<<16;
            data=read32(addr);
if(DBUGFETCH) fprintf(stderr,"0x%08X\n",data);
if(DBUG) fprintf(stderr,"0x%08X\n",data);
            return(data);
    }
    fprintf(stderr,"\nfetch32(0x%08X), abort pc 0x%04X\n",addr,read_register(15));
    exit(1);
}
//-------------------------------------------------------------------
void write16 ( unsigned int addr, unsigned int data )
{

    writes++;


if(DBUG) fprintf(stderr,"write16(0x%08X,0x%04X)\n",addr,data);
    switch(addr&0xF0000000)
    {
        case RAM_START: //RAM
if(DBUGRAM) fprintf(stderr,"write16(0x%08X,0x%04X)\n",addr,data);
            addr&=RAMADDMASK;
            addr>>=1;
            ram[addr]=data&0xFFFF;
            return;
    }
    fprintf(stderr,"\nwrite16(0x%08X,0x%04X), abort pc 0x%04X\n",addr,data,read_register(15));
    exit(1);
}
//-------------------------------------------------------------------
/* Return 1 for a byte, 0 if temporarily idle, and -1 for EOF or failure. */
static int read_console_byte(unsigned char *byte)
{
    int n;
    if (console_socket != BAD_SOCKET) {
        n = recv(console_socket, (char *)byte, 1, 0);
        return (n < 0 && busy(socket_error())) ? 0 : (n == 1 ? 1 : -1);
    }
#ifdef _WIN32
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    static unsigned int repeats;
    static unsigned char key;
    DWORD count, mode;

    if (repeats) {
        --repeats;
        *byte = key;
        return 1;
    }
    if (GetConsoleMode(input, &mode)) {
        INPUT_RECORD event;
        for (;;) {
            if (!PeekConsoleInputA(input, &event, 1, &count)) return -1;
            if (!count) return 0;
            if (!ReadConsoleInputA(input, &event, 1, &count)) return -1;
            if (event.EventType == KEY_EVENT && event.Event.KeyEvent.bKeyDown &&
                event.Event.KeyEvent.uChar.AsciiChar) {
                key = event.Event.KeyEvent.uChar.AsciiChar;
                if (key == '\r') key = '\n';
                repeats = event.Event.KeyEvent.wRepeatCount;
                if (repeats) --repeats;
                *byte = key;
                return 1;
            }
        }
    }
    if (GetFileType(input) == FILE_TYPE_PIPE) {
        if (!PeekNamedPipe(input, NULL, 0, NULL, &count, NULL)) return -1;
        if (!count) return 0;
    }
#endif
    n = read(STDIN_FILENO, byte, 1);
    return (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
           ? 0 : (n == 1 ? 1 : -1);
}

static int console_read(unsigned char *byte)
{
    if (pending_console_byte < 0) return read_console_byte(byte);
    *byte = (unsigned char)pending_console_byte;
    pending_console_byte = -1;
    return 1;
}

static void console_write(unsigned char byte)
{
    if (console_socket != BAD_SOCKET) {
        int flags = 0;
#ifdef MSG_NOSIGNAL
        flags = MSG_NOSIGNAL;
#endif
        (void)send(console_socket, (const char *)&byte, 1, flags);
    } else {
        (void)write(STDOUT_FILENO, &byte, 1);
    }
}

//-------------------------------------------------------------------
void write32 ( unsigned int addr, unsigned int data )
{
if(DBUG) fprintf(stderr,"write32(0x%08X,0x%08X)\n",addr,data);
    switch(addr&0xF0000000)
    {
        case 0xF0000000: //halt
            dump_counters();
            exit(0);
        case PERIPH_START: //periph
            if (0xE2000000 <= addr && addr < 0xE2F00000) /* frame buffer */
            {
                unsigned int pixel = (addr - 0xE2000000) >> 2;
                if (pixel < fb_pixels) frame_buffer[pixel] = data;
            }
            if (0xE3004000 <= addr && addr < 0xE3004200) /* disk buffer */
            {
                disk_buffer[(addr - 0xE3004000) >> 2] = data;
            }
            switch(addr)
            {
                case PERIPH_START + 0:
if(DISS)
{
                    fprintf(stderr,"uart: [");
                    fputc((unsigned char)data, stderr);
                    fprintf(stderr,"]\n");
}
                    console_write((unsigned char)data);
                    break;

                case ESP_AT_TX:
                    esp_at_write((unsigned char)data);
                    break;
                case 0xE2F00000: /* frame buffer port */
                {
                    fb_port = data;
                    break;
                }
                case 0xE3000000: /* disk offset low */
                {
                    disk_offset_low = data;
                    break;
                }
                case 0xE3000008: /* disk offset high */
                {
                    disk_offset_high = data;
                    break;
                }
                case 0xE3000010: /* select IDE ID */
                {
                    disk_ide_id = data;
                    break;
                }
                case 0xE3000020: /* start disk operation */
                {
                    handle_disk (data);
                    break;
                }
                case SHPR2:
                    shpr2 = data & 0xC0000000u;
                    break;
                case SHPR3:
                    shpr3 = data & 0xC0C00000u;
                    break;
                case 0xE000E010:
                {
                    unsigned int old;

                    old=systick_ctrl;
                    systick_ctrl = data&SYSTICK_MASK;
                    if(((old&SYSTICK_ENABLE)==0)&&(systick_ctrl&SYSTICK_ENABLE))
                    {
                        //timer started, load count
                        systick_count=systick_reload;
                    }
                    break;
                }
                case 0xE000E014:
                {
                    systick_reload=data&0x00FFFFFF;
                    break;
                }
                case 0xE000E018:
                {
                    systick_count=data&0x00FFFFFF;
                    systick_ctrl &= (~SYSTICK_COUNTFLAG);
                    break;
                }
                case 0xE000E01C:
                {
                    systick_calibrate=data&0x00FFFFFF;
                    break;
                }
            }
            return;
        case 0xD0000000: //debug
            switch(addr&0xFF)
            {
                case 0x00:
                {
                    fprintf(stderr,"[0x%08X][0x%08X] 0x%08X\n",read_register(14),addr,data);
                    return;
                }
                case 0x10:
                {
                    printf("0x%08X ",data);
                    return;
                }
                case 0x20:
                {
                    printf("0x%08X\n",data);
                    return;
                }
            }
        /* case ROM_START: disable ROM write */
        case RAM_START: //RAM
if(DBUGRAMW) fprintf(stderr,"write32(0x%08X,0x%08X)\n",addr,data);
            write16(addr+0,(data>> 0)&0xFFFF);
            write16(addr+2,(data>>16)&0xFFFF);
            return;
    }
    fprintf(stderr,"\nwrite32(0x%08X,0x%08X), abort pc 0x%04X\n",addr,data,read_register(15));
    exit(1);
}
//-----------------------------------------------------------------
unsigned int read16 ( unsigned int addr )
{
    unsigned int data;

    reads++;

if(DBUG) fprintf(stderr,"read16(0x%08X)=",addr);
    switch(addr&0xF0000000)
    {
        case ROM_START: //ROM
            addr&=ROMADDMASK;
            addr>>=1;
            data=rom[addr];
if(DBUG) fprintf(stderr,"0x%04X\n",data);
            return(data);
        case RAM_START: //RAM
if(DBUGRAM) fprintf(stderr,"read16(0x%08X)=",addr);
            addr&=RAMADDMASK;
            addr>>=1;
            data=ram[addr];
if(DBUG) fprintf(stderr,"0x%04X\n",data);
if(DBUGRAM) fprintf(stderr,"0x%04X\n",data);
            return(data);
    }
    fprintf(stderr,"\nread16(0x%08X), abort pc 0x%04X\n",addr,read_register(15));
    exit(1);
}
//-------------------------------------------------------------------
unsigned int read32 ( unsigned int addr )
{
    unsigned int data = 0;

if(DBUG) fprintf(stderr,"read32(0x%08X)=",addr);
    switch(addr&0xF0000000)
    {
        case ROM_START: //ROM
        case RAM_START: //RAM
if(DBUGRAMW) fprintf(stderr,"read32(0x%08X)=",addr);
            data =read16(addr+0);
            data|=((unsigned int)read16(addr+2))<<16;
if(DBUG) fprintf(stderr,"0x%08X\n",data);
if(DBUGRAMW) fprintf(stderr,"0x%08X\n",data);
            return(data);
        case PERIPH_START:
        {
            if (0xE2000000 <= addr && addr < 0xE2F00000) /* frame buffer */
            {
                unsigned int pixel = (addr - 0xE2000000) >> 2;
                return pixel < fb_pixels ? frame_buffer[pixel] : 0;
            }
            if (0xE3004000 <= addr && addr < 0xE3004200) /* disk buffer */
            {
                return disk_buffer[(addr - 0xE3004000) >> 2];
            }
            switch(addr)
            {
                case PERIPH_START + 4:  /* read next char */
                {
if (DBUGUART) printf("uart: [%u %u ", (unsigned int)input_read_ptr, (unsigned int)input_write_ptr);
                    if (input_read_ptr != input_write_ptr) {
                        data = input_buffer[input_read_ptr++];
                        if (input_read_ptr == THOR_MAXINPUT) input_read_ptr = 0;
                    }
if (DBUGUART) printf("%c]\n", data);
if (DBUG) fprintf(stderr, "%08x\n", data);
                    return (data);
                }
                case PERIPH_START + 8:  /* -1 if char available */
                {
                    if (input_read_ptr != input_write_ptr) {
                        data = -1;
                    } else {
                        data = 0;
                    }
if (DBUG) fprintf(stderr, "%08x\n", data);
                    return (data);
                }
                case PERIPH_START + 12: /* read a single char */
                {
                    unsigned char byte;
                    if (console_input_open) {
                        int n = console_read(&byte);
                        if (n == 1) data = byte;
                        if (n < 0) console_input_open = 0;
                    }
if (DBUG) fprintf(stderr, "%08x\n", data);
                    return (data);
                }
                case PERIPH_START + 16: /* event type */
                {
                    if (input_read_ptr != input_write_ptr)
                        data = input_event[input_read_ptr].typ;
                    return (data);
                }
                case PERIPH_START + 20: /* event X coord. */
                {
                    if (input_read_ptr != input_write_ptr)
                        data = input_event[input_read_ptr].X;
                    return (data);
                }
                case PERIPH_START + 24: /* event Y coord. */
                {
                    if (input_read_ptr != input_write_ptr)
                        data = input_event[input_read_ptr].Y;
                    return (data);
                }
                case ESP_AT_RX: return esp_at_read();
                case ESP_AT_STATUS: return esp_at_status();
                case HOST_SECONDS: return (unsigned int)time(NULL);
                case PERIPH_START + 0x50: return esp_milliseconds();
                case 0xE2F00000: /* frame buffer port */
                {
                    return fb_port;
                }
                case 0xE2F00010: /* frame buffer data */
                {
                    switch (fb_port) {
                    case 1: data = fb_width; break;
                    case 2: data = fb_height; break;
                    case 3: data = 1; break; /* live pointer capability */
#if HAVE_FENSTER
                    case 4: /* Snapshot, including clicks between polls. */
                        sampled_x = mouse_presses && !window.buttons ? press_x : window.x;
                        sampled_y = mouse_presses && !window.buttons ? press_y : window.y;
                        data = window.buttons | mouse_presses;
                        mouse_presses = 0;
                        break;
                    case 5: data = (unsigned int)sampled_x; break;
                    case 6: data = (unsigned int)sampled_y; break;
#endif
                    }
                    return(data);
                }
                case 0xE3000030: /* disk status */
                {
                    data = disk_status;
                    return(data);
                }
                case 0xE000E010:
                {
                    data = systick_ctrl;
                    systick_ctrl&=(~SYSTICK_COUNTFLAG);
                    return(data);
                }
                case 0xE000E014:
                {
                    data=systick_reload;
                    return(data);
                }
                case 0xE000E018:
                {
                    data=systick_count;
                    return(data);
                }
                case 0xE000E01C:
                {
                    data=systick_calibrate;
                    return(data);
                }
                case SHPR2: return shpr2;
                case SHPR3: return shpr3;
                case 0xE000ED00:
                {
                    data=cpuid;
if (DBUG) fprintf(stderr, "%08x\n", data);
                    return(data);
                }
            }
        }
    }
    fprintf(stderr,"\nread32(0x%08X), abort pc 0x%04X\n",addr,read_register(15));
    exit(1);
}
//-------------------------------------------------------------------
unsigned int read_register ( unsigned int reg )
{
    unsigned int data;

    reg&=0xF;
if(DBUG) fprintf(stderr,"read_register(%u)=",reg);
if(DBUGREG) fprintf(stderr,"read_register(%u)=",reg);
    data = reg == 13 && using_psp() ? psp : reg_norm[reg];
    if(reg==15)
    {
        if(data&1)
        {
            fprintf(stderr,"pc has lsbit set 0x%08X\n",data);
        }
        data&=~1;
    }
if(DBUG) fprintf(stderr,"0x%08X\n",data);
if(DBUGREG) fprintf(stderr,"0x%08X\n",data);
    return(data);
}
//-------------------------------------------------------------------
void write_register ( unsigned int reg, unsigned int data )
{
    reg&=0xF;
if(DBUG) fprintf(stderr,"write_register(%u,0x%08X)\n",reg,data);
if(DBUGREG) fprintf(stderr,"write_register(%u,0x%08X)\n",reg,data);
    if(reg==15) data&=~1;
    if (reg == 13 && using_psp()) psp = data;
    else reg_norm[reg] = data;

if(output_vcd)
{
    unsigned int vv;
    fprintf(fpvcd,"b");
    for(vv=0x80000000;vv;vv>>=1)
    {
        if(vv&data) fprintf(fpvcd,"1"); else fprintf(fpvcd,"0");
    }
    fprintf(fpvcd," r%u\n",reg);
}

}
//-------------------------------------------------------------------
void do_zflag ( unsigned int x )
{
    if(x==0) cpsr|=CPSR_Z; else cpsr&=~CPSR_Z;
}
//-------------------------------------------------------------------
void do_nflag ( unsigned int x )
{
    if(x&0x80000000) cpsr|=CPSR_N; else cpsr&=~CPSR_N;
}
//-------------------------------------------------------------------
void do_cflag ( unsigned int a, unsigned int b, unsigned int c )
{
    unsigned int rc;

    cpsr&=~CPSR_C;
    rc=(a&0x7FFFFFFF)+(b&0x7FFFFFFF)+c; //carry in
    rc = (rc>>31)+(a>>31)+(b>>31);  //carry out
    if(rc&2) cpsr|=CPSR_C;
}
//-------------------------------------------------------------------
void do_vflag ( unsigned int a, unsigned int b, unsigned int c )
{
    unsigned int rc;
    unsigned int rd;

    cpsr&=~CPSR_V;
    rc=(a&0x7FFFFFFF)+(b&0x7FFFFFFF)+c; //carry in
    rc>>=31; //carry in in lsbit
    rd=(rc&1)+((a>>31)&1)+((b>>31)&1); //carry out
    rd>>=1; //carry out in lsbit
    rc=(rc^rd)&1; //if carry in != carry out then signed overflow
    if(rc) cpsr|=CPSR_V;
}
//-------------------------------------------------------------------
void do_cflag_bit ( unsigned int x )
{
   if(x) cpsr|=CPSR_C; else cpsr&=~CPSR_C;
}
//-------------------------------------------------------------------
void do_vflag_bit ( unsigned int x )
{
   if(x) cpsr|=CPSR_V; else cpsr&=~CPSR_V;
}
//-------------------------------------------------------------------
static void wait_for_host_input(void);

void wait_for_input(void)
{
    while (input_read_ptr == input_write_ptr) {
#if HAVE_FENSTER
        if (frame_buffer) fb_poll();
#endif
        if (input_read_ptr != input_write_ptr) return;
        if (console_input_open) {
            unsigned char byte;
            int n = console_read(&byte);
            /* Keep this byte available to either guest console read path. */
            if (n == 1) {
                pending_console_byte = byte;
                return;
            }
            if (n < 0) console_input_open = 0;
        }
        if (!console_input_open && !frame_buffer) return;
        wait_for_host_input();
    }
}
//-------------------------------------------------------------------
void handle_disk(unsigned int wr)
{
    int rc;
    int fd;

    disk_status = 0;

    if (disk_ide_id >= disk_count)
        return;
    fd = disk_fd[disk_ide_id];

    uint64_t offset = ((uint64_t)disk_offset_high << 32) | disk_offset_low;
    if (disk_size[disk_ide_id] < 0 || offset > (uint64_t)disk_size[disk_ide_id])
        return;
    if (disk_seek(fd, (int64_t)offset, SEEK_SET) < 0)
        return;

    if (wr)
        rc = write(fd, disk_buffer, sizeof(disk_buffer));
    else
        rc = read(fd, disk_buffer, sizeof(disk_buffer));
    disk_status = (rc < 0 || rc != sizeof(disk_buffer)) ? 0 : 1;
}
//-------------------------------------------------------------------
int handle_bkpt(unsigned int bp, unsigned int arg)
{
	int r = 1;
	FILE *f;
	int s, e, n;
	unsigned int sp;

	sp = read_register(13);
	switch (arg) {
		case 0x18:
			fprintf(stderr, "Exiting.\n");
			break;
		case 0x80:
			s = read32(sp + 8);
			e = read32(sp + 4);
			fprintf(stderr, "Dumping from %08x to %08x into %s...\n",
					s, e, output_file_name);
			f = fopen(output_file_name, "wb");
			while (s != e) {
				n = read32(s);
				fwrite(&n, 2, 1, f);
				s += 2;
			}
			fclose(f);
			write_register(13, read_register(13) + 8);
			r = 0;
			break;
		case 0x81:
			dump_registers();
			r = 0;
			break;
		case 0x82:
			wait_for_input();
			r = 0;
			break;
		default:
			fprintf(stderr, "bkpt 0x%02X %08x\n", bp, arg);
			break;
	}
	write_register(13, read_register(13) + 4);
	return r;
}


//-------------------------------------------------------------------
//-------------------------------------------------------------------
//-------------------------------------------------------------------
// Reload arithmetic is reached only when a step reaches the end of a tick period.
#if defined(__GNUC__)
__attribute__((noinline, cold))
#endif
static void reload_systick(unsigned long ticks)
{
    const unsigned int period = systick_reload + 1;
    if (systick_count != 0 || (systick_reload != 0 && ticks >= period)) {
        systick_ctrl |= SYSTICK_COUNTFLAG;
        if (systick_ctrl & SYSTICK_TICKINT)
            systick_pending = 1;
    }
    systick_count = (period - (ticks - systick_count) % period) % period;
}

static void advance_systick(unsigned long ticks)
{
    if (!(systick_ctrl & SYSTICK_ENABLE) || ticks == 0)
        return;
    if (ticks < systick_count) {
        systick_count -= ticks;
        return;
    }
    reload_systick(ticks);
}

static unsigned int read_special(unsigned int sysm)
{
    const unsigned int flags = cpsr & 0xF0000000u;
    switch (sysm) {
    case 0: case 2: return flags;                    // APSR, EAPSR
    case 1: case 3: return flags | active_exception; // IAPSR, xPSR
    case 5: case 7: return active_exception;         // IPSR, IEPSR
    case 8: return reg_norm[13];                     // MSP
    case 9: return psp;
    case 16: return primask;
    case 20: return active_exception ? 0 : control; // Cortex-M0 implements SPSEL only
    default: return 0;                              // EPSR and reserved encodings
    }
}

static void write_special(unsigned int sysm, unsigned int value)
{
    switch (sysm) {
    case 0: case 1: case 2: case 3:
        cpsr = (cpsr & 0x0FFFFFFFu) | (value & 0xF0000000u);
        break;
    case 8: reg_norm[13] = value & ~3u; break;
    case 9: psp = value & ~3u; break;
    case 16: primask = value & 1u; break;
    case 20:
        if (!active_exception) control = value & CONTROL_SPSEL;
        break;
    }
}

static int exception_priority(unsigned int exception)
{
    switch (exception) {
    case EXCEPTION_HARDFAULT: return -1;
    case EXCEPTION_SVC: return shpr2 >> 30;
    case EXCEPTION_SYSTICK: return shpr3 >> 30;
    default: return 4; // Thread mode
    }
}

static int can_take_exception(unsigned int exception)
{
    return !primask && exception_priority(exception) < exception_priority(active_exception);
}

static int valid_vector(unsigned int vector)
{
    unsigned int region = vector & 0xF0000000u;
    return (vector & 1) && (region == ROM_START || region == RAM_START);
}

static unsigned int enter_exception(unsigned int number, unsigned int return_address,
                                    unsigned int vector)
{
    unsigned int sp = read_register(13);
    unsigned int xpsr = cpsr | XPSR_THUMB | active_exception;

    if (sp & 4)
        xpsr |= XPSR_STACK_ALIGN;
    sp = (sp & ~7u) - 32;
    write32(sp + 0, read_register(0));
    write32(sp + 4, read_register(1));
    write32(sp + 8, read_register(2));
    write32(sp + 12, read_register(3));
    write32(sp + 16, read_register(12));
    write32(sp + 20, read_register(14));
    write32(sp + 24, return_address);
    write32(sp + 28, xpsr);
    clks += 16;
    write_register(13, sp);
    write_register(14, active_exception ? EXC_RETURN_HANDLER :
                   using_psp() ? EXC_RETURN_THREAD_PSP : EXC_RETURN_THREAD_MSP);
    active_exception = number;
    reg_event = 1;
    return (vector & ~1u) + 2; // internal PC points two bytes past the next fetch
}

static unsigned int return_from_exception(unsigned int exc_return)
{
    unsigned int *stack = exc_return == EXC_RETURN_THREAD_PSP ? &psp : &reg_norm[13];
    unsigned int sp = *stack;
    unsigned int pc = read32(sp + 24);
    unsigned int xpsr = read32(sp + 28);

    write_register(0, read32(sp + 0));
    write_register(1, read32(sp + 4));
    write_register(2, read32(sp + 8));
    write_register(3, read32(sp + 12));
    write_register(12, read32(sp + 16));
    write_register(14, read32(sp + 20));
    *stack = sp + 32 + ((xpsr & XPSR_STACK_ALIGN) ? 4 : 0);
    if (exc_return != EXC_RETURN_HANDLER)
        control = exc_return == EXC_RETURN_THREAD_PSP ? CONTROL_SPSEL : 0;
    clks += 16;
    cpsr = xpsr & XPSR_FLAGS;
    active_exception = xpsr & 0x1FF;
    reg_event = 1;
    return (pc & ~1u) + 2;
}

static int hardfault(const char *reason, unsigned int address)
{
    unsigned int vector;

    if (active_exception == EXCEPTION_HARDFAULT) {
        fprintf(stderr, "HardFault lockup at 0x%08X\n", address);
        return 1;
    }
    vector = fetch32(entry + 4 * EXCEPTION_HARDFAULT);
    if (!valid_vector(vector)) {
        fprintf(stderr, "%s at 0x%08X: invalid HardFault vector 0x%08X\n", reason, address, vector);
        return 1;
    }
    write_register(15, enter_exception(EXCEPTION_HARDFAULT, address, vector));
    return 0;
}

// Some instructions supply their own trace ending, even when they continue.
static int without_trace_suffix(int result)
{
    return DISS && result == 0 ? NO_TRACE_SUFFIX : result;
}

static int execute_mrs(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int rd = decoded->reg1;
    unsigned int sysm = decoded->operand;

    if (DISS) fprintf(stderr, "mrs r%u, sysm=%u", rd, sysm);
    write_register(rd, read_special(sysm));
    write_register(15, pc + 2);
    clks += 2;
    return 0;
}

static InstructionExecutor decode_mrs(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = (instr >> 24) & 15;
    decoded->operand = (instr >> 16) & 255;
    return execute_mrs;
}

static int execute_msr(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int rn = decoded->reg1;
    unsigned int sysm = decoded->operand;

    if (DISS) fprintf(stderr, "msr sysm=%u, r%u", sysm, rn);
    write_special(sysm, read_register(rn));
    write_register(15, pc + 2);
    clks += 2;
    return 0;
}

static InstructionExecutor decode_msr(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr & 15;
    decoded->operand = (instr >> 16) & 255;
    return execute_msr;
}

static int execute_dsb(unsigned int pc, const DecodedInstruction *decoded)
{
    // Memory accesses complete synchronously and there is no prefetch.
    if (DISS) fprintf(stderr, "dsb");
    write_register(15, pc + 2);
    clks++;
    return 0;
}

static InstructionExecutor decode_dsb(unsigned int instr, DecodedInstruction *decoded)
{
    return execute_dsb;
}

static int execute_dmb(unsigned int pc, const DecodedInstruction *decoded)
{
    // Memory accesses complete synchronously and there is no prefetch.
    if (DISS) fprintf(stderr, "dmb");
    write_register(15, pc + 2);
    clks++;
    return 0;
}

static InstructionExecutor decode_dmb(unsigned int instr, DecodedInstruction *decoded)
{
    return execute_dmb;
}

static int execute_isb(unsigned int pc, const DecodedInstruction *decoded)
{
    // Memory accesses complete synchronously and there is no prefetch.
    if (DISS) fprintf(stderr, "isb");
    write_register(15, pc + 2);
    clks++;
    return 0;
}

static InstructionExecutor decode_isb(unsigned int instr, DecodedInstruction *decoded)
{
    return execute_isb;
}

static int execute_udf_w(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int rb = decoded->operand;

    if (DISS) fprintf(stderr, "udf.w #%u\n", rb);
    return without_trace_suffix(hardfault("UDF", pc - 4));
}

static InstructionExecutor decode_udf_w(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->operand = ((instr & 15) << 12) | ((instr >> 16) & 0xFFF);
    return execute_udf_w;
}

static int execute_bl(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int offset = decoded->operand;

    if (DISS) fprintf(stderr, "bl    0x%08X", pc + offset);
    write_register(14, pc | 1);
    write_register(15, pc + offset + 2);
    clks += 2;
    return 0;
}

static InstructionExecutor decode_bl(unsigned int instr, DecodedInstruction *decoded)
{
    unsigned int second = instr >> 16;
    unsigned int sign = (instr >> 10) & 1;
    unsigned int i1 = ((second >> 13) & 1) ^ sign ^ 1;
    unsigned int i2 = ((second >> 11) & 1) ^ sign ^ 1;
    unsigned int offset = (i1 << 23) | (i2 << 22) |
                          ((instr & 0x3FF) << 12) | ((second & 0x7FF) << 1);

    if (sign) offset |= 0xFF000000u;
    decoded->operand = offset;
    return execute_bl;
}

static int execute_lsl_imm(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int rb = decoded->operand;
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rm = decoded->reg2;

    if (DISS) fprintf(stderr,"lsls  r%u,r%u,#0x%X",rd,rm,rb);
    rc=read_register(rm);
    if(rb==0)
    {
        //if immed_5 == 0
        // Carry is unchanged.
        //result not shifted
    }
    else
    {
        //else immed_5 > 0
        do_cflag_bit(rc&(1<<(32-rb)));
        rc<<=rb;
    }
    write_register(rd,rc);
    do_nflag(rc);
    do_zflag(rc);
    return 0;
}

static InstructionExecutor decode_lsl_imm(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&0x07;
    decoded->reg2 = (instr>>3)&0x07;
    decoded->operand = (instr>>6)&0x1F;
    return execute_lsl_imm;
}

static int execute_lsr_imm(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int rb = decoded->operand;
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rm = decoded->reg2;

    if (DISS) fprintf(stderr,"lsrs  r%u,r%u,#0x%X",rd,rm,rb);
    rc=read_register(rm);
    if(rb==0)
    {
        do_cflag_bit(rc&0x80000000);
        rc=0;
    }
    else
    {
        do_cflag_bit(rc&(1<<(rb-1)));
        rc>>=rb;
    }
    write_register(rd,rc);
    do_nflag(rc);
    do_zflag(rc);
    return 0;
}

static InstructionExecutor decode_lsr_imm(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&0x07;
    decoded->reg2 = (instr>>3)&0x07;
    decoded->operand = (instr>>6)&0x1F;
    return execute_lsr_imm;
}

static int execute_asr_imm(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int ra;
    unsigned int rb = decoded->operand;
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rm = decoded->reg2;

    if (DISS) fprintf(stderr,"asrs  r%u,r%u,#0x%X",rd,rm,rb);
    rc=read_register(rm);
    if(rb==0)
    {
        if(rc&0x80000000)
        {
            do_cflag_bit(1);
            rc=MINUS_ONE;
        }
        else
        {
            do_cflag_bit(0);
            rc=0;
        }
    }
    else
    {
        do_cflag_bit(rc&(1<<(rb-1)));
        ra=rc&0x80000000;
        rc>>=rb;
        if(ra) //asr, sign is shifted in
        {
            rc|=(MINUS_ONE)<<(32-rb);
        }
    }
    write_register(rd,rc);
    do_nflag(rc);
    do_zflag(rc);
    return 0;
}

static InstructionExecutor decode_asr_imm(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&0x07;
    decoded->reg2 = (instr>>3)&0x07;
    decoded->operand = (instr>>6)&0x1F;
    return execute_asr_imm;
}

static int execute_add_reg(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int ra;
    unsigned int rb;
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rn = decoded->reg2;
    unsigned int rm = decoded->operand;

    if (DISS) fprintf(stderr,"adds  r%u,r%u,r%u",rd,rn,rm);
    ra=read_register(rn);
    rb=read_register(rm);
    rc=ra+rb;
    write_register(rd,rc);
    do_nflag(rc);
    do_zflag(rc);
    do_cflag(ra,rb,0);
    do_vflag(ra,rb,0);
    return 0;
}

static InstructionExecutor decode_add_reg(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&0x7;
    decoded->reg2 = (instr>>3)&0x7;
    decoded->operand = (instr>>6)&0x7;
    return execute_add_reg;
}

static int execute_sub_reg(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int ra;
    unsigned int rb;
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rn = decoded->reg2;
    unsigned int rm = decoded->operand;

    if (DISS) fprintf(stderr,"subs  r%u,r%u,r%u",rd,rn,rm);
    ra=read_register(rn);
    rb=read_register(rm);
    rc=ra-rb;
    write_register(rd,rc);
    do_nflag(rc);
    do_zflag(rc);
    do_cflag(ra,~rb,1);
    do_vflag(ra,~rb,1);
    return 0;
}

static InstructionExecutor decode_sub_reg(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&0x7;
    decoded->reg2 = (instr>>3)&0x7;
    decoded->operand = (instr>>6)&0x7;
    return execute_sub_reg;
}

static int execute_add_imm3(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int ra;
    unsigned int rb = decoded->operand;
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rn = decoded->reg2;

    if (DISS) fprintf(stderr,"adds  r%u,r%u,#0x%X",rd,rn,rb);
    ra=read_register(rn);
    rc=ra+rb;

    write_register(rd,rc);
    do_nflag(rc);
    do_zflag(rc);
    do_cflag(ra,rb,0);
    do_vflag(ra,rb,0);
    return 0;
}

static InstructionExecutor decode_add_imm3(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&7;
    decoded->reg2 = (instr>>3)&7;
    decoded->operand = (instr>>6)&7;
    return execute_add_imm3;
}

static int execute_mov_reg(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rn = decoded->operand;

    if (DISS) fprintf(stderr,"movs  r%u,r%u",rd,rn);
    rc=read_register(rn);

    write_register(rd,rc);
    do_nflag(rc);
    do_zflag(rc);
    do_cflag_bit(0);
    do_vflag_bit(0);
    return 0;
}

static InstructionExecutor decode_mov_reg(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&7;
    decoded->operand = (instr>>3)&7;
    return execute_mov_reg;
}

static int execute_sub_imm3(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int ra;
    unsigned int rb = decoded->operand;
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rn = decoded->reg2;

    if (DISS) fprintf(stderr,"subs  r%u,r%u,#0x%X",rd,rn,rb);
    ra=read_register(rn);
    rc=ra-rb;
    write_register(rd,rc);
    do_nflag(rc);
    do_zflag(rc);
    do_cflag(ra,~rb,1);
    do_vflag(ra,~rb,1);
    return 0;
}

static InstructionExecutor decode_sub_imm3(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&7;
    decoded->reg2 = (instr>>3)&7;
    decoded->operand = (instr>>6)&7;
    return execute_sub_imm3;
}

static int execute_mov_imm(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int rb = decoded->operand;
    unsigned int rd = decoded->reg1;

    if (DISS) fprintf(stderr,"movs  r%u,#0x%02X",rd,rb);
    write_register(rd,rb);
    do_nflag(rb);
    do_zflag(rb);
    return 0;
}

static InstructionExecutor decode_mov_imm(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = (instr>>8)&0x07;
    decoded->operand = instr&0xFF;
    return execute_mov_imm;
}

static int execute_cmp_imm(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int ra;
    unsigned int rb = decoded->operand;
    unsigned int rc;
    unsigned int rn = decoded->reg1;

    if (DISS) fprintf(stderr,"cmp   r%u,#0x%02X",rn,rb);
    ra=read_register(rn);
    rc=ra-rb;

    do_nflag(rc);
    do_zflag(rc);
    do_cflag(ra,~rb,1);
    do_vflag(ra,~rb,1);
    return 0;
}

static InstructionExecutor decode_cmp_imm(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = (instr>>8)&0x07;
    decoded->operand = instr&0xFF;
    return execute_cmp_imm;
}

static int execute_add_imm8(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int ra;
    unsigned int rb = decoded->operand;
    unsigned int rc;
    unsigned int rd = decoded->reg1;

    if (DISS) fprintf(stderr,"adds  r%u,#0x%02X",rd,rb);
    ra=read_register(rd);
    rc=ra+rb;
    write_register(rd,rc);
    do_nflag(rc);
    do_zflag(rc);
    do_cflag(ra,rb,0);
    do_vflag(ra,rb,0);
    return 0;
}

static InstructionExecutor decode_add_imm8(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = (instr>>8)&0x7;
    decoded->operand = instr&0xFF;
    return execute_add_imm8;
}

static int execute_sub_imm8(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int ra;
    unsigned int rb = decoded->operand;
    unsigned int rc;
    unsigned int rd = decoded->reg1;

    if (DISS) fprintf(stderr,"subs  r%u,#0x%02X",rd,rb);
    ra=read_register(rd);
    rc=ra-rb;
    write_register(rd,rc);
    do_nflag(rc);
    do_zflag(rc);
    do_cflag(ra,~rb,1);
    do_vflag(ra,~rb,1);
    return 0;
}

static InstructionExecutor decode_sub_imm8(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = (instr>>8)&0x07;
    decoded->operand = instr&0xFF;
    return execute_sub_imm8;
}

static int execute_and(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int ra;
    unsigned int rb;
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rm = decoded->operand;

    if (DISS) fprintf(stderr,"ands  r%u,r%u",rd,rm);
    ra=read_register(rd);
    rb=read_register(rm);
    rc=ra&rb;
    write_register(rd,rc);
    do_nflag(rc);
    do_zflag(rc);
    return 0;
}

static InstructionExecutor decode_and(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&0x7;
    decoded->operand = (instr>>3)&0x7;
    return execute_and;
}

static int execute_eor(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int ra;
    unsigned int rb;
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rm = decoded->operand;

    if (DISS) fprintf(stderr,"eors  r%u,r%u",rd,rm);
    ra=read_register(rd);
    rb=read_register(rm);
    rc=ra^rb;
    write_register(rd,rc);
    do_nflag(rc);
    do_zflag(rc);
    return 0;
}

static InstructionExecutor decode_eor(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&0x7;
    decoded->operand = (instr>>3)&0x7;
    return execute_eor;
}

static int execute_lsl_reg(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int rb;
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rs = decoded->operand;

    if (DISS) fprintf(stderr,"lsls  r%u,r%u",rd,rs);
    rc=read_register(rd);
    rb=read_register(rs);
    rb&=0xFF;
    if(rb==0)
    {
    }
    else if(rb<32)
    {
        do_cflag_bit(rc&(1<<(32-rb)));
        rc<<=rb;
    }
    else if(rb==32)
    {
        do_cflag_bit(rc&1);
        rc=0;
    }
    else
    {
        do_cflag_bit(0);
        rc=0;
    }
    write_register(rd,rc);
    do_nflag(rc);
    do_zflag(rc);
    return 0;
}

static InstructionExecutor decode_lsl_reg(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&0x07;
    decoded->operand = (instr>>3)&0x07;
    return execute_lsl_reg;
}

static int execute_lsr_reg(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int rb;
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rs = decoded->operand;

    if (DISS) fprintf(stderr,"lsrs  r%u,r%u",rd,rs);
    rc=read_register(rd);
    rb=read_register(rs);
    rb&=0xFF;
    if(rb==0)
    {
    }
    else if(rb<32)
    {
        do_cflag_bit(rc&(1<<(rb-1)));
        rc>>=rb;
    }
    else if(rb==32)
    {
        do_cflag_bit(rc&0x80000000);
        rc=0;
    }
    else
    {
        do_cflag_bit(0);
        rc=0;
    }
    write_register(rd,rc);
    do_nflag(rc);
    do_zflag(rc);
    return 0;
}

static InstructionExecutor decode_lsr_reg(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&0x07;
    decoded->operand = (instr>>3)&0x07;
    return execute_lsr_reg;
}

static int execute_asr_reg(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int ra;
    unsigned int rb;
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rs = decoded->operand;

    if (DISS) fprintf(stderr,"asrs  r%u,r%u",rd,rs);
    rc=read_register(rd);
    rb=read_register(rs);
    rb&=0xFF;
    if(rb==0)
    {
    }
    else if(rb<32)
    {
        do_cflag_bit(rc&(1<<(rb-1)));
        ra=rc&0x80000000;
        rc>>=rb;
        if(ra) //asr, sign is shifted in
        {
            rc|=(MINUS_ONE)<<(32-rb);
        }
    }
    else
    {
        if(rc&0x80000000)
        {
            do_cflag_bit(1);
            rc=(MINUS_ONE);
        }
        else
        {
            do_cflag_bit(0);
            rc=0;
        }
    }
    write_register(rd,rc);
    do_nflag(rc);
    do_zflag(rc);
    return 0;
}

static InstructionExecutor decode_asr_reg(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&0x07;
    decoded->operand = (instr>>3)&0x07;
    return execute_asr_reg;
}

static int execute_adc(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int ra;
    unsigned int rb;
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rm = decoded->operand;

    if (DISS) fprintf(stderr,"adc   r%u,r%u",rd,rm);
    ra=read_register(rd);
    rb=read_register(rm);
    rc=ra+rb;
    if(cpsr&CPSR_C) rc++;
    write_register(rd,rc);
    do_nflag(rc);
    do_zflag(rc);
    if(cpsr&CPSR_C) { do_cflag(ra,rb,1); do_vflag(ra,rb,1); }
    else            { do_cflag(ra,rb,0); do_vflag(ra,rb,0); }
    return 0;
}

static InstructionExecutor decode_adc(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&0x07;
    decoded->operand = (instr>>3)&0x07;
    return execute_adc;
}

static int execute_sbc(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int ra;
    unsigned int rb;
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rm = decoded->operand;

    if (DISS) fprintf(stderr,"sbc   r%u,r%u",rd,rm);
    ra=read_register(rd);
    rb=read_register(rm);
    rc=ra-rb;
    if(!(cpsr&CPSR_C)) rc--;
    write_register(rd,rc);
    do_nflag(rc);
    do_zflag(rc);
    if(cpsr&CPSR_C)
    {
        do_cflag(ra,~rb,1);
        do_vflag(ra,~rb,1);
    }
    else
    {
        do_cflag(ra,~rb,0);
        do_vflag(ra,~rb,0);
    }
    return 0;
}

static InstructionExecutor decode_sbc(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&0x7;
    decoded->operand = (instr>>3)&0x7;
    return execute_sbc;
}

static int execute_ror(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int ra;
    unsigned int rb;
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rs = decoded->operand;

    if (DISS) fprintf(stderr,"rors  r%u,r%u",rd,rs);
    rc=read_register(rd);
    ra=read_register(rs);
    ra&=0xFF;
    if(ra==0)
    {
    }
    else
    {
        ra&=0x1F;
        if(ra==0)
        {
            do_cflag_bit(rc&0x80000000);
        }
        else
        {
            do_cflag_bit(rc&(1<<(ra-1)));
            rb=rc<<(32-ra);
            rc>>=ra;
            rc|=rb;
        }
    }
    write_register(rd,rc);
    do_nflag(rc);
    do_zflag(rc);
    return 0;
}

static InstructionExecutor decode_ror(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&0x7;
    decoded->operand = (instr>>3)&0x7;
    return execute_ror;
}

static int execute_tst(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int ra;
    unsigned int rb;
    unsigned int rc;
    unsigned int rn = decoded->reg1;
    unsigned int rm = decoded->operand;

    if (DISS) fprintf(stderr,"tst   r%u,r%u",rn,rm);
    ra=read_register(rn);
    rb=read_register(rm);
    rc=ra&rb;
    do_nflag(rc);
    do_zflag(rc);
    return 0;
}

static InstructionExecutor decode_tst(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&0x7;
    decoded->operand = (instr>>3)&0x7;
    return execute_tst;
}

static int execute_neg(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int ra;
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rm = decoded->operand;

    if (DISS) fprintf(stderr,"negs  r%u,r%u",rd,rm);
    ra=read_register(rm);
    rc=0-ra;
    write_register(rd,rc);
    do_nflag(rc);
    do_zflag(rc);
    do_cflag(0,~ra,1);
    do_vflag(0,~ra,1);
    return 0;
}

static InstructionExecutor decode_neg(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&0x7;
    decoded->operand = (instr>>3)&0x7;
    return execute_neg;
}

static int execute_cmp_reg(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int ra;
    unsigned int rb;
    unsigned int rc;
    unsigned int rn = decoded->reg1;
    unsigned int rm = decoded->operand;

    if (DISS) fprintf(stderr,"cmps  r%u,r%u",rn,rm);
    ra=read_register(rn);
    rb=read_register(rm);
    rc=ra-rb;

    do_nflag(rc);
    do_zflag(rc);
    do_cflag(ra,~rb,1);
    do_vflag(ra,~rb,1);
    return 0;
}

static InstructionExecutor decode_cmp_reg(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&0x7;
    decoded->operand = (instr>>3)&0x7;
    return execute_cmp_reg;
}

static int execute_cmn(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int ra;
    unsigned int rb;
    unsigned int rc;
    unsigned int rn = decoded->reg1;
    unsigned int rm = decoded->operand;

    if (DISS) fprintf(stderr,"cmns  r%u,r%u",rn,rm);
    ra=read_register(rn);
    rb=read_register(rm);
    rc=ra+rb;
    do_nflag(rc);
    do_zflag(rc);
    do_cflag(ra,rb,0);
    do_vflag(ra,rb,0);
    return 0;
}

static InstructionExecutor decode_cmn(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&0x7;
    decoded->operand = (instr>>3)&0x7;
    return execute_cmn;
}

static int execute_orr(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int ra;
    unsigned int rb;
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rm = decoded->operand;

    if (DISS) fprintf(stderr,"orrs  r%u,r%u",rd,rm);
    ra=read_register(rd);
    rb=read_register(rm);
    rc=ra|rb;
    write_register(rd,rc);
    do_nflag(rc);
    do_zflag(rc);
    return 0;
}

static InstructionExecutor decode_orr(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&0x7;
    decoded->operand = (instr>>3)&0x7;
    return execute_orr;
}

static int execute_mul(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int ra;
    unsigned int rb;
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rm = decoded->operand;

    if (DISS) fprintf(stderr,"muls  r%u,r%u",rd,rm);
    ra=read_register(rd);
    rb=read_register(rm);
    rc=ra*rb; clks += 31;
    write_register(rd,rc);
    do_nflag(rc);
    do_zflag(rc);
    return 0;
}

static InstructionExecutor decode_mul(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&0x7;
    decoded->operand = (instr>>3)&0x7;
    return execute_mul;
}

static int execute_bic(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int ra;
    unsigned int rb;
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rm = decoded->operand;

    if (DISS) fprintf(stderr,"bics  r%u,r%u",rd,rm);
    ra=read_register(rd);
    rb=read_register(rm);
    rc=ra&(~rb);
    write_register(rd,rc);
    do_nflag(rc);
    do_zflag(rc);
    return 0;
}

static InstructionExecutor decode_bic(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&0x7;
    decoded->operand = (instr>>3)&0x7;
    return execute_bic;
}

static int execute_mvn(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int ra;
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rm = decoded->operand;

    if (DISS) fprintf(stderr,"mvns  r%u,r%u",rd,rm);
    ra=read_register(rm);
    rc=(~ra);
    write_register(rd,rc);
    do_nflag(rc);
    do_zflag(rc);
    return 0;
}

static InstructionExecutor decode_mvn(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&0x7;
    decoded->operand = (instr>>3)&0x7;
    return execute_mvn;
}

static int execute_add_high(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int ra;
    unsigned int rb;
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rm = decoded->operand;

    if (DISS) fprintf(stderr,"add   r%u,r%u",rd,rm);
    ra=read_register(rd);
    rb=read_register(rm);
    rc=ra+rb;
    if(rd==15)
    {
        if((rc&1)==0)
        {
            //ATfE 22.1.0 generates code which triggers this
            if(DBUGPC)fprintf(stderr,"add pc,... produced an arm address 0x%08X 0x%08X\n",pc,rc);

        }
        rc&=~1; //write_register may do this as well
        rc+=2; //The program counter is special
        clks += 2;
    }

    write_register(rd,rc);
    return 0;
}

static InstructionExecutor decode_add_high(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = (instr&0x7) | ((instr>>4)&0x8);
    decoded->operand = (instr>>3)&0xF;
    return execute_add_high;
}

static int execute_cmp_high(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int ra;
    unsigned int rb;
    unsigned int rc;
    unsigned int rn = decoded->reg1;
    unsigned int rm = decoded->operand;

    if (DISS) fprintf(stderr,"cmps  r%u,r%u",rn,rm);
    ra=read_register(rn);
    rb=read_register(rm);
    rc=ra-rb;
    do_nflag(rc);
    do_zflag(rc);
    do_cflag(ra,~rb,1);
    do_vflag(ra,~rb,1);
    return 0;
}

static InstructionExecutor decode_cmp_high(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = (instr&0x7) | ((instr>>4)&0x8);
    decoded->operand = (instr>>3)&0xF;
    return execute_cmp_high;
}

static int execute_mov_high(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rm = decoded->operand;

    if (DISS) fprintf(stderr,"mov   r%u,r%u",rd,rm);
    rc=read_register(rm);
    if(rd==15)
    {
        rc&=~1; //write_register may do this as well
        rc+=2; //The program counter is special
        clks++;
    }
    write_register(rd,rc);
    return 0;
}

static InstructionExecutor decode_mov_high(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = (instr&0x7) | ((instr>>4)&0x8);
    decoded->operand = (instr>>3)&0xF;
    return execute_mov_high;
}

static int execute_bx(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int rc;
    unsigned int rm = decoded->operand;

    if (DISS) fprintf(stderr,"bx    r%u",rm);
    rc=read_register(rm);
    rc+=2; clks++;

    if(rc&1)
    {
        rc&=~1;
        write_register(15,rc);
        return 0;
    }
    else
    {
        fprintf(stderr,"\ncannot branch to arm 0x%08X 0x%04X\n",pc,0x4700u | (rm << 3));
        return(1);
    }
}

static InstructionExecutor decode_bx(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->operand = (instr>>3)&0xF;
    return execute_bx;
}

static int execute_blx_reg(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int rc;
    unsigned int rm = decoded->operand;

    if (DISS) fprintf(stderr,"blx   r%u",rm);
    rc=read_register(rm);

    rc+=2; clks++;
    if(rc&1)
    {
        write_register(14,(pc-2)|1);
        rc&=~1;
        write_register(15,rc);
        return 0;
    }
    else
    {
        fprintf(stderr,"\ncannot branch to arm 0x%08X 0x%04X\n",pc,0x4780u | (rm << 3));
        return(1);
    }
}

static InstructionExecutor decode_blx_reg(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->operand = (instr>>3)&0xF;
    return execute_blx_reg;
}

static int execute_ldr_literal(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int ra;
    unsigned int rb = decoded->operand;
    unsigned int rc;
    unsigned int rd = decoded->reg1;

    if (DISS) fprintf(stderr,"ldr   r%u,[pc+#0x%X] ",rd,rb);
    ra=read_register(15);
    ra&=~3;
    rb+=ra;
    if (DISS) fprintf(stderr,";@ 0x%X",rb);
    rc=read32(rb); clks++;
    write_register(rd,rc);
    return 0;
}

static InstructionExecutor decode_ldr_literal(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = (instr>>8)&0x07;
    decoded->operand = (instr&0xFF) << 2;
    return execute_ldr_literal;
}

static int execute_str_reg(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int rb;
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rn = decoded->reg2;
    unsigned int rm = decoded->operand;

    if (DISS) fprintf(stderr,"str   r%u,[r%u,r%u]",rd,rn,rm);
    rb=read_register(rn)+read_register(rm);
    rc=read_register(rd);
    write32(rb,rc); clks++;
    return 0;
}

static InstructionExecutor decode_str_reg(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&0x7;
    decoded->reg2 = (instr>>3)&0x7;
    decoded->operand = (instr>>6)&0x7;
    return execute_str_reg;
}

static int execute_strh_reg(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int rb;
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rn = decoded->reg2;
    unsigned int rm = decoded->operand;

    if (DISS) fprintf(stderr,"strh  r%u,[r%u,r%u]",rd,rn,rm);
    rb=read_register(rn)+read_register(rm);
    rc=read_register(rd);
    write16(rb,rc&0xFFFF); clks++;
    return 0;
}

static InstructionExecutor decode_strh_reg(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&0x7;
    decoded->reg2 = (instr>>3)&0x7;
    decoded->operand = (instr>>6)&0x7;
    return execute_strh_reg;
}

static int execute_strb_reg(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int ra;
    unsigned int rb;
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rn = decoded->reg2;
    unsigned int rm = decoded->operand;

    if (DISS) fprintf(stderr,"strb  r%u,[r%u,r%u]",rd,rn,rm);
    rb=read_register(rn)+read_register(rm);
    rc=read_register(rd);
    ra=read16(rb&(~1)); clks++;
    if(rb&1)
    {
        ra&=0x00FF;
        ra|=rc<<8;
    }
    else
    {
        ra&=0xFF00;
        ra|=rc&0x00FF;
    }
    write16(rb&(~1),ra&0xFFFF); clks++;
    return 0;
}

static InstructionExecutor decode_strb_reg(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&0x7;
    decoded->reg2 = (instr>>3)&0x7;
    decoded->operand = (instr>>6)&0x7;
    return execute_strb_reg;
}

static int execute_ldrsb(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int rb;
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rn = decoded->reg2;
    unsigned int rm = decoded->operand;

    if (DISS) fprintf(stderr,"ldrsb r%u,[r%u,r%u]",rd,rn,rm);
    rb=read_register(rn)+read_register(rm);
    rc=read16(rb&(~1)); clks++;
    if(rb&1)
    {
        rc>>=8;
    }

    rc&=0xFF;
    if(rc&0x80) rc|=((MINUS_ONE)<<8);
    write_register(rd,rc);
    return 0;
}

static InstructionExecutor decode_ldrsb(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&0x7;
    decoded->reg2 = (instr>>3)&0x7;
    decoded->operand = (instr>>6)&0x7;
    return execute_ldrsb;
}

static int execute_ldr_reg(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int rb;
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rn = decoded->reg2;
    unsigned int rm = decoded->operand;

    if (DISS) fprintf(stderr,"ldr   r%u,[r%u,r%u]",rd,rn,rm);
    rb=read_register(rn)+read_register(rm);
    rc=read32(rb); clks++;
    write_register(rd,rc);
    return 0;
}

static InstructionExecutor decode_ldr_reg(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&0x7;
    decoded->reg2 = (instr>>3)&0x7;
    decoded->operand = (instr>>6)&0x7;
    return execute_ldr_reg;
}

static int execute_ldrh_reg(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int rb;
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rn = decoded->reg2;
    unsigned int rm = decoded->operand;

    if (DISS) fprintf(stderr,"ldrh  r%u,[r%u,r%u]",rd,rn,rm);
    rb=read_register(rn)+read_register(rm);
    rc=read16(rb); clks++;
    write_register(rd,rc&0xFFFF);
    return 0;
}

static InstructionExecutor decode_ldrh_reg(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&0x7;
    decoded->reg2 = (instr>>3)&0x7;
    decoded->operand = (instr>>6)&0x7;
    return execute_ldrh_reg;
}

static int execute_ldrb_reg(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int rb;
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rn = decoded->reg2;
    unsigned int rm = decoded->operand;

    if (DISS) fprintf(stderr,"ldrb  r%u,[r%u,r%u]",rd,rn,rm);
    rb=read_register(rn)+read_register(rm);
    rc=read16(rb&(~1)); clks++;
    if(rb&1)
    {
        rc>>=8;
    }

    write_register(rd,rc&0xFF);
    return 0;
}

static InstructionExecutor decode_ldrb_reg(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&0x7;
    decoded->reg2 = (instr>>3)&0x7;
    decoded->operand = (instr>>6)&0x7;
    return execute_ldrb_reg;
}

static int execute_ldrsh(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int rb;
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rn = decoded->reg2;
    unsigned int rm = decoded->operand;

    if (DISS) fprintf(stderr,"ldrsh r%u,[r%u,r%u]",rd,rn,rm);
    rb=read_register(rn)+read_register(rm);
    rc=read16(rb); clks++;
    rc&=0xFFFF;
    if(rc&0x8000) rc|=((MINUS_ONE)<<16);
    write_register(rd,rc);
    return 0;
}

static InstructionExecutor decode_ldrsh(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&0x7;
    decoded->reg2 = (instr>>3)&0x7;
    decoded->operand = (instr>>6)&0x7;
    return execute_ldrsh;
}

static int execute_str_imm(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int rb = decoded->operand;
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rn = decoded->reg2;

    if (DISS) fprintf(stderr,"str   r%u,[r%u,#0x%X]",rd,rn,rb);
    rb=read_register(rn)+rb;
    rc=read_register(rd);
    write32(rb,rc); clks++;
    return 0;
}

static InstructionExecutor decode_str_imm(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&0x07;
    decoded->reg2 = (instr>>3)&0x07;
    decoded->operand = ((instr>>6)&0x1F) << 2;
    return execute_str_imm;
}

static int execute_ldr_imm(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int rb = decoded->operand;
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rn = decoded->reg2;

    if (DISS) fprintf(stderr,"ldr   r%u,[r%u,#0x%X]",rd,rn,rb);
    rb=read_register(rn)+rb;
    rc=read32(rb); clks++;
    write_register(rd,rc);
    return 0;
}

static InstructionExecutor decode_ldr_imm(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&0x07;
    decoded->reg2 = (instr>>3)&0x07;
    decoded->operand = ((instr>>6)&0x1F) << 2;
    return execute_ldr_imm;
}

static int execute_strb_imm(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int ra;
    unsigned int rb = decoded->operand;
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rn = decoded->reg2;

    if (DISS) fprintf(stderr,"strb  r%u,[r%u,#0x%X]",rd,rn,rb);
    rb=read_register(rn)+rb;
    rc=read_register(rd);
    ra=read16(rb&(~1)); clks++;
    if(rb&1)
    {
        ra&=0x00FF;
        ra|=rc<<8;
    }
    else
    {
        ra&=0xFF00;
        ra|=rc&0x00FF;
    }
    write16(rb&(~1),ra&0xFFFF); clks++;
    return 0;
}

static InstructionExecutor decode_strb_imm(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&0x07;
    decoded->reg2 = (instr>>3)&0x07;
    decoded->operand = (instr>>6)&0x1F;
    return execute_strb_imm;
}

static int execute_ldrb_imm(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int rb = decoded->operand;
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rn = decoded->reg2;

    if (DISS) fprintf(stderr,"ldrb  r%u,[r%u,#0x%X]",rd,rn,rb);
    rb=read_register(rn)+rb;
    rc=read16(rb&(~1)); clks++;
    if(rb&1)
    {
        rc>>=8;
    }

    write_register(rd,rc&0xFF);
    return 0;
}

static InstructionExecutor decode_ldrb_imm(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&0x07;
    decoded->reg2 = (instr>>3)&0x07;
    decoded->operand = (instr>>6)&0x1F;
    return execute_ldrb_imm;
}

static int execute_strh_imm(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int rb = decoded->operand;
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rn = decoded->reg2;

    if (DISS) fprintf(stderr,"strh  r%u,[r%u,#0x%X]",rd,rn,rb);
    rb=read_register(rn)+rb;
    rc=read_register(rd);
    write16(rb,rc&0xFFFF); clks++;
    return 0;
}

static InstructionExecutor decode_strh_imm(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&0x07;
    decoded->reg2 = (instr>>3)&0x07;
    decoded->operand = ((instr>>6)&0x1F) << 1;
    return execute_strh_imm;
}

static int execute_ldrh_imm(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int rb = decoded->operand;
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rn = decoded->reg2;

    if (DISS) fprintf(stderr,"ldrh  r%u,[r%u,#0x%X]",rd,rn,rb);
    rb=read_register(rn)+rb;
    rc=read16(rb); clks++;
    write_register(rd,rc&0xFFFF);
    return 0;
}

static InstructionExecutor decode_ldrh_imm(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&0x07;
    decoded->reg2 = (instr>>3)&0x07;
    decoded->operand = ((instr>>6)&0x1F) << 1;
    return execute_ldrh_imm;
}

static int execute_str_sp(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int rb = decoded->operand;
    unsigned int rc;
    unsigned int rd = decoded->reg1;

    if (DISS) fprintf(stderr,"str   r%u,[sp,#0x%X]",rd,rb);
    rb=read_register(13)+rb;

    rc=read_register(rd);
    write32(rb,rc); clks++;
    return 0;
}

static InstructionExecutor decode_str_sp(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = (instr>>8)&0x07;
    decoded->operand = (instr&0xFF) << 2;
    return execute_str_sp;
}

static int execute_ldr_sp(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int ra;
    unsigned int rb = decoded->operand;
    unsigned int rc;
    unsigned int rd = decoded->reg1;

    if (DISS) fprintf(stderr,"ldr   r%u,[sp+#0x%X]",rd,rb);
    ra=read_register(13);
    //ra&=~3;
    rb+=ra;
    rc=read32(rb); clks++;
    write_register(rd,rc);
    return 0;
}

static InstructionExecutor decode_ldr_sp(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = (instr>>8)&0x07;
    decoded->operand = (instr&0xFF) << 2;
    return execute_ldr_sp;
}

static int execute_adr(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int ra;
    unsigned int rb = decoded->operand;
    unsigned int rc;
    unsigned int rd = decoded->reg1;

    if (DISS) fprintf(stderr,"add   r%u,pc,#0x%02X",rd,rb);
    ra=read_register(15);
    rc=(ra&(~3))+rb;
    write_register(rd,rc);
    return 0;
}

static InstructionExecutor decode_adr(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = (instr>>8)&0x7;
    decoded->operand = (instr&0xFF) << 2;
    return execute_adr;
}

static int execute_add_from_sp(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int ra;
    unsigned int rb = decoded->operand;
    unsigned int rc;
    unsigned int rd = decoded->reg1;

    if (DISS) fprintf(stderr,"add   r%u,sp,#0x%02X",rd,rb);
    ra=read_register(13);
    rc=ra+rb;
    write_register(rd,rc);
    return 0;
}

static InstructionExecutor decode_add_from_sp(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = (instr>>8)&0x7;
    decoded->operand = (instr&0xFF) << 2;
    return execute_add_from_sp;
}

static int execute_add_sp(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int ra;
    unsigned int rb = decoded->operand;
    unsigned int rc;

    if (DISS) fprintf(stderr,"add   sp,#0x%02X",rb);
    ra=read_register(13);
    rc=ra+rb;
    write_register(13,rc);
    return 0;
}

static InstructionExecutor decode_add_sp(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->operand = (instr&0x7F) << 2;
    return execute_add_sp;
}

static int execute_sub_sp(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int ra;
    unsigned int rb = decoded->operand;

    if (DISS) fprintf(stderr,"sub   sp,#0x%02X",rb);
    ra=read_register(13);
    ra-=rb;
    write_register(13,ra);
    return 0;
}

static InstructionExecutor decode_sub_sp(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->operand = (instr&0x7F) << 2;
    return execute_sub_sp;
}

static int execute_sxth(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rm = decoded->operand;

    rc = read_register(rm) & ((0x8000u << 1) - 1);
    write_register(rd, (rc ^ 0x8000u) - 0x8000u);
    return 0;
}

static InstructionExecutor decode_sxth(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr & 7;
    decoded->operand = (instr >> 3) & 7;
    return execute_sxth;
}

static int execute_sxtb(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rm = decoded->operand;

    rc = read_register(rm) & ((0x80u << 1) - 1);
    write_register(rd, (rc ^ 0x80u) - 0x80u);
    return 0;
}

static InstructionExecutor decode_sxtb(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr & 7;
    decoded->operand = (instr >> 3) & 7;
    return execute_sxtb;
}

static int execute_uxth(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int ra;
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rm = decoded->operand;

    if (DISS) fprintf(stderr,"uxth  r%u,r%u",rd,rm);
    ra=read_register(rm);
    rc=ra&0xFFFF;
    write_register(rd,rc);
    return 0;
}

static InstructionExecutor decode_uxth(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&0x7;
    decoded->operand = (instr>>3)&0x7;
    return execute_uxth;
}

static int execute_uxtb(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int ra;
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rm = decoded->operand;

    if (DISS) fprintf(stderr,"uxtb  r%u,r%u",rd,rm);
    ra=read_register(rm);
    rc=ra&0xFF;
    write_register(rd,rc);
    return 0;
}

static InstructionExecutor decode_uxtb(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&0x7;
    decoded->operand = (instr>>3)&0x7;
    return execute_uxtb;
}

static int execute_push(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int sp;
    unsigned int ra;
    unsigned int rb;
    unsigned int rc;
    unsigned int rd;
    unsigned int registers = decoded->operand;

    if(DISS)
    {
        fprintf(stderr,"push  {");
        for(ra=0,rb=0x01,rc=0;rb;rb=(rb<<1)&0xFF,ra++)
        {
            if(registers&rb)
            {
                if(rc) fprintf(stderr,",");
                fprintf(stderr,"r%u",ra);
                rc++;
            }
        }
        if(registers&0x100)
        {
            if(rc) fprintf(stderr,",");
            fprintf(stderr,"lr");
        }
        fprintf(stderr,"}");
    }

    sp=read_register(13);

    for(ra=0,rb=0x01,rc=0;rb;rb=(rb<<1)&0xFF,ra++)
    {
        if(registers&rb)
        {
            rc++;
        }
    }
    if(registers&0x100) rc++;
    rc<<=2;
    sp-=rc;
    rd=sp;
    for(ra=0,rb=0x01;rb;rb=(rb<<1)&0xFF,ra++)
    {
        if(registers&rb)
        {
            write32(rd,read_register(ra)); clks++;
            rd+=4;
        }
    }
    if(registers&0x100)
    {
        rc=read_register(14);
        write32(rd,rc);

        if((rc&1)==0)
        {
            if(DBUGSTACK)fprintf(stderr,"\npush {lr} with an ARM address pc 0x%08X popped 0x%08X\n",pc,rc);

        }

    }
    write_register(13,sp);
    return 0;
}

static InstructionExecutor decode_push(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->operand = instr & 0x1FF;
    return execute_push;
}

static int execute_setend(unsigned int pc, const DecodedInstruction *decoded)
{
    fprintf(stderr,"setend not implemented\n");
    return(1);
}

static InstructionExecutor decode_setend(unsigned int instr, DecodedInstruction *decoded)
{
    return execute_setend;
}

static int execute_cpsie(unsigned int pc, const DecodedInstruction *decoded)
{
    primask = 0;
    if (DISS) fprintf(stderr, "cpsie i");
    return 0;
}

static InstructionExecutor decode_cpsie(unsigned int instr, DecodedInstruction *decoded)
{
    return execute_cpsie;
}

static int execute_cpsid(unsigned int pc, const DecodedInstruction *decoded)
{
    primask = 1;
    if (DISS) fprintf(stderr, "cpsid i");
    return 0;
}

static InstructionExecutor decode_cpsid(unsigned int instr, DecodedInstruction *decoded)
{
    return execute_cpsid;
}

static int execute_rev(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int ra;
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rn = decoded->operand;

    if (DISS) fprintf(stderr,"rev   r%u,r%u",rd,rn);
    ra=read_register(rn);
    rc =((ra>> 0)&0xFF)<<24;
    rc|=((ra>> 8)&0xFF)<<16;
    rc|=((ra>>16)&0xFF)<< 8;
    rc|=((ra>>24)&0xFF)<< 0;
    write_register(rd,rc);
    return 0;
}

static InstructionExecutor decode_rev(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&0x7;
    decoded->operand = (instr>>3)&0x7;
    return execute_rev;
}

static int execute_rev16(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int ra;
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rn = decoded->operand;

    if (DISS) fprintf(stderr,"rev16 r%u,r%u",rd,rn);
    ra=read_register(rn);
    rc =((ra>> 0)&0xFF)<< 8;
    rc|=((ra>> 8)&0xFF)<< 0;
    rc|=((ra>>16)&0xFF)<<24;
    rc|=((ra>>24)&0xFF)<<16;
    write_register(rd,rc);
    return 0;
}

static InstructionExecutor decode_rev16(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&0x7;
    decoded->operand = (instr>>3)&0x7;
    return execute_rev16;
}

static int execute_revsh(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int ra;
    unsigned int rc;
    unsigned int rd = decoded->reg1;
    unsigned int rn = decoded->operand;

    if (DISS) fprintf(stderr,"revsh r%u,r%u",rd,rn);
    ra=read_register(rn);
    rc =((ra>> 0)&0xFF)<< 8;
    rc|=((ra>> 8)&0xFF)<< 0;
    if(rc&0x8000) rc|=0xFFFF0000;
    else          rc&=0x0000FFFF;
    write_register(rd,rc);
    return 0;
}

static InstructionExecutor decode_revsh(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = instr&0x7;
    decoded->operand = (instr>>3)&0x7;
    return execute_revsh;
}

static int execute_pop(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int sp;
    unsigned int ra;
    unsigned int rb;
    unsigned int rc;
    unsigned int registers = decoded->operand;

    if(DISS)
    {
        fprintf(stderr,"pop   {");
        for(ra=0,rb=0x01,rc=0;rb;rb=(rb<<1)&0xFF,ra++)
        {
            if(registers&rb)
            {
                if(rc) fprintf(stderr,",");
                fprintf(stderr,"r%u",ra);
                rc++;
            }
        }
        if(registers&0x100)
        {
            if(rc) fprintf(stderr,",");
            fprintf(stderr,"pc");
        }
        fprintf(stderr,"}");
    }

    sp=read_register(13);
    for(ra=0,rb=0x01;rb;rb=(rb<<1)&0xFF,ra++)
    {
        if(registers&rb)
        {
            write_register(ra,read32(sp)); clks++;
            sp+=4;
        }
    }
    if(registers&0x100)
    {
        rc=read32(sp); clks += 2;
        if((rc&1)==0)
        {
            if(DBUGSTACK)fprintf(stderr,"\npop {rc} with an ARM address pc 0x%08X popped 0x%08X",pc,rc);

            rc&=~1;
        }
        rc+=2;
        write_register(15,rc);
        sp+=4;
    }
    write_register(13,sp);
    return 0;
}

static InstructionExecutor decode_pop(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->operand = instr & 0x1FF;
    return execute_pop;
}

static int execute_bkpt(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int rb = decoded->operand;


    clks += 2;
    return without_trace_suffix(handle_bkpt(rb, read32(read_register(13))));
}

static InstructionExecutor decode_bkpt(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->operand = instr&0xFF;
    return execute_bkpt;
}

static int execute_yield(unsigned int pc, const DecodedInstruction *decoded)
{
    if (DISS) fprintf(stderr, "yield");
    return 0;
}

static InstructionExecutor decode_yield(unsigned int instr, DecodedInstruction *decoded)
{
    return execute_yield;
}

static int execute_wfe(unsigned int pc, const DecodedInstruction *decoded)
{
    if (DISS) fprintf(stderr, "wfe");
    clks++;
    if (reg_event) reg_event = 0;
    else waiting = WaitForEvt;
    return 0;
}

static InstructionExecutor decode_wfe(unsigned int instr, DecodedInstruction *decoded)
{
    return execute_wfe;
}

static int execute_wfi(unsigned int pc, const DecodedInstruction *decoded)
{
    if (DISS) fprintf(stderr, "wfi");
    clks++;
    waiting = WaitForInt;
    return 0;
}

static InstructionExecutor decode_wfi(unsigned int instr, DecodedInstruction *decoded)
{
    return execute_wfi;
}

static int execute_sev(unsigned int pc, const DecodedInstruction *decoded)
{
    if (DISS) fprintf(stderr, "sev");
    reg_event = 1;
    return 0;
}

static InstructionExecutor decode_sev(unsigned int instr, DecodedInstruction *decoded)
{
    return execute_sev;
}

static int execute_nop(unsigned int pc, const DecodedInstruction *decoded)
{
    if (DISS) fprintf(stderr, "nop");
    return 0;
}

static InstructionExecutor decode_nop(unsigned int instr, DecodedInstruction *decoded)
{
    return execute_nop;
}

static int execute_stmia(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int sp;
    unsigned int ra;
    unsigned int rb;
    unsigned int rc;
    unsigned int rn = decoded->reg1;
    unsigned int registers = decoded->operand;

    if(DISS)
    {
        fprintf(stderr,"stmia r%u!,{",rn);
        for(ra=0,rb=0x01,rc=0;rb;rb=(rb<<1)&0xFF,ra++)
        {
            if(registers&rb)
            {
                if(rc) fprintf(stderr,",");
                fprintf(stderr,"r%u",ra);
                rc++;
            }
        }
        fprintf(stderr,"}");
    }
    sp=read_register(rn);
    for(ra=0,rb=0x01;rb;rb=(rb<<1)&0xFF,ra++)
    {
        if(registers&rb)
        {
            write32(sp,read_register(ra)); clks++;
            sp+=4;
        }
    }
    write_register(rn,sp);
    return 0;
}

static InstructionExecutor decode_stmia(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = (instr>>8)&0x7;
    decoded->operand = instr & 0xFF;
    return execute_stmia;
}

static int execute_ldmia(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int sp;
    unsigned int ra;
    unsigned int rb;
    unsigned int rc;
    unsigned int rn = decoded->reg1;
    unsigned int registers = decoded->operand;

    if(DISS)
    {
        fprintf(stderr,"ldmia  r%u!,{",rn);
        for(ra=0,rb=0x01,rc=0;rb;rb=(rb<<1)&0xFF,ra++)
        {
            if(registers&rb)
            {
                if(rc) fprintf(stderr,",");
                fprintf(stderr,"r%u",ra);
                rc++;
            }
        }
        fprintf(stderr,"}");
    }
    sp=read_register(rn);
    for(ra=0,rb=0x01;rb;rb=(rb<<1)&0xFF,ra++)
    {
        if(registers&rb)
        {
            write_register(ra,read32(sp)); clks++;
            sp+=4;
        }
    }
    //there is a write back exception.
    if((registers&(1<<rn))==0) write_register(rn,sp);
    return 0;
}

static InstructionExecutor decode_ldmia(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->reg1 = (instr>>8)&0x7;
    decoded->operand = instr & 0xFF;
    return execute_ldmia;
}

static int execute_udf(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int rb = decoded->operand;

    if (DISS) fprintf(stderr, "udf #%u\n", rb);
    return without_trace_suffix(hardfault("UDF", pc - 4));
}

static InstructionExecutor decode_udf(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->operand = instr & 255;
    return execute_udf;
}

static int execute_beq(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int rb = decoded->operand;

    rb += pc + 2;
    if (DISS) fprintf(stderr,"beq   0x%08X",rb-3);
    if(cpsr&CPSR_Z)
    {
        write_register(15,rb); clks++;
    }
    return 0;
}

static InstructionExecutor decode_beq(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->operand = ((instr & 0xFFu) ^ 0x80u) * 2u - 0x100u;
    return execute_beq;
}

static int execute_bne(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int rb = decoded->operand;

    rb += pc + 2;
    if (DISS) fprintf(stderr,"bne   0x%08X",rb-3);
    if(!(cpsr&CPSR_Z))
    {
        write_register(15,rb); clks++;
    }
    return 0;
}

static InstructionExecutor decode_bne(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->operand = ((instr & 0xFFu) ^ 0x80u) * 2u - 0x100u;
    return execute_bne;
}

static int execute_bcs(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int rb = decoded->operand;

    rb += pc + 2;
    if (DISS) fprintf(stderr,"bcs   0x%08X",rb-3);
    if(cpsr&CPSR_C)
    {
        write_register(15,rb); clks++;
    }
    return 0;
}

static InstructionExecutor decode_bcs(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->operand = ((instr & 0xFFu) ^ 0x80u) * 2u - 0x100u;
    return execute_bcs;
}

static int execute_bcc(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int rb = decoded->operand;

    rb += pc + 2;
    if (DISS) fprintf(stderr,"bcc   0x%08X",rb-3);
    if(!(cpsr&CPSR_C))
    {
        write_register(15,rb); clks++;
    }
    return 0;
}

static InstructionExecutor decode_bcc(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->operand = ((instr & 0xFFu) ^ 0x80u) * 2u - 0x100u;
    return execute_bcc;
}

static int execute_bmi(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int rb = decoded->operand;

    rb += pc + 2;
    if (DISS) fprintf(stderr,"bmi   0x%08X",rb-3);
    if(cpsr&CPSR_N)
    {
        write_register(15,rb); clks++;
    }
    return 0;
}

static InstructionExecutor decode_bmi(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->operand = ((instr & 0xFFu) ^ 0x80u) * 2u - 0x100u;
    return execute_bmi;
}

static int execute_bpl(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int rb = decoded->operand;

    rb += pc + 2;
    if (DISS) fprintf(stderr,"bpl   0x%08X",rb-3);
    if(!(cpsr&CPSR_N))
    {
        write_register(15,rb); clks++;
    }
    return 0;
}

static InstructionExecutor decode_bpl(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->operand = ((instr & 0xFFu) ^ 0x80u) * 2u - 0x100u;
    return execute_bpl;
}

static int execute_bvs(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int rb = decoded->operand;

    rb += pc + 2;
    if (DISS) fprintf(stderr,"bvs   0x%08X",rb-3);
    if(cpsr&CPSR_V)
    {
        write_register(15,rb); clks++;
    }
    return 0;
}

static InstructionExecutor decode_bvs(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->operand = ((instr & 0xFFu) ^ 0x80u) * 2u - 0x100u;
    return execute_bvs;
}

static int execute_bvc(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int rb = decoded->operand;

    rb += pc + 2;
    if (DISS) fprintf(stderr,"bvc   0x%08X",rb-3);
    if(!(cpsr&CPSR_V))
    {
        write_register(15,rb); clks++;
    }
    return 0;
}

static InstructionExecutor decode_bvc(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->operand = ((instr & 0xFFu) ^ 0x80u) * 2u - 0x100u;
    return execute_bvc;
}

static int execute_bhi(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int rb = decoded->operand;

    rb += pc + 2;
    if (DISS) fprintf(stderr,"bhi   0x%08X",rb-3);
    if((cpsr&CPSR_C)&&(!(cpsr&CPSR_Z)))
    {
        write_register(15,rb); clks++;
    }
    return 0;
}

static InstructionExecutor decode_bhi(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->operand = ((instr & 0xFFu) ^ 0x80u) * 2u - 0x100u;
    return execute_bhi;
}

static int execute_bls(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int rb = decoded->operand;

    rb += pc + 2;
    if (DISS) fprintf(stderr,"bls   0x%08X",rb-3);
    if((cpsr&CPSR_Z)||(!(cpsr&CPSR_C)))
    {
        write_register(15,rb); clks++;
    }
    return 0;
}

static InstructionExecutor decode_bls(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->operand = ((instr & 0xFFu) ^ 0x80u) * 2u - 0x100u;
    return execute_bls;
}

static int execute_bge(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int ra;
    unsigned int rb = decoded->operand;

    rb += pc + 2;
    if (DISS) fprintf(stderr,"bge   0x%08X",rb-3);
    ra=0;
    if(  (cpsr&CPSR_N) &&  (cpsr&CPSR_V) ) ra++;
    if((!(cpsr&CPSR_N))&&(!(cpsr&CPSR_V))) ra++;
    if(ra)
    {
        write_register(15,rb); clks++;
    }
    return 0;
}

static InstructionExecutor decode_bge(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->operand = ((instr & 0xFFu) ^ 0x80u) * 2u - 0x100u;
    return execute_bge;
}

static int execute_blt(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int ra;
    unsigned int rb = decoded->operand;

    rb += pc + 2;
    if (DISS) fprintf(stderr,"blt   0x%08X",rb-3);
    ra=0;
    if((!(cpsr&CPSR_N))&&(cpsr&CPSR_V)) ra++;
    if((!(cpsr&CPSR_V))&&(cpsr&CPSR_N)) ra++;
    if(ra)
    {
        write_register(15,rb); clks++;
    }
    return 0;
}

static InstructionExecutor decode_blt(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->operand = ((instr & 0xFFu) ^ 0x80u) * 2u - 0x100u;
    return execute_blt;
}

static int execute_bgt(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int ra;
    unsigned int rb = decoded->operand;

    rb += pc + 2;
    if (DISS) fprintf(stderr,"bgt   0x%08X",rb-3);
    ra=0;
    if(  (cpsr&CPSR_N) &&  (cpsr&CPSR_V) ) ra++;
    if((!(cpsr&CPSR_N))&&(!(cpsr&CPSR_V))) ra++;
    if(cpsr&CPSR_Z) ra=0;
    if(ra)
    {
        write_register(15,rb); clks++;
    }
    return 0;
}

static InstructionExecutor decode_bgt(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->operand = ((instr & 0xFFu) ^ 0x80u) * 2u - 0x100u;
    return execute_bgt;
}

static int execute_ble(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int ra;
    unsigned int rb = decoded->operand;

    rb += pc + 2;
    if (DISS) fprintf(stderr,"ble   0x%08X",rb-3);
    ra=0;
    if((!(cpsr&CPSR_N))&&(cpsr&CPSR_V)) ra++;
    if((!(cpsr&CPSR_V))&&(cpsr&CPSR_N)) ra++;
    if(cpsr&CPSR_Z) ra++;
    if(ra)
    {
        write_register(15,rb); clks++;
    }
    return 0;
}

static InstructionExecutor decode_ble(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->operand = ((instr & 0xFFu) ^ 0x80u) * 2u - 0x100u;
    return execute_ble;
}

static int execute_svc(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int rb = decoded->operand;

    unsigned int vector;
    if (DISS) fprintf(stderr, "svc #%u", rb);
    if (!can_take_exception(EXCEPTION_SVC))
        return without_trace_suffix(hardfault("SVCall priority escalation", pc - 2));
    vector = fetch32(entry + 4 * EXCEPTION_SVC);
    if (!valid_vector(vector))
        return without_trace_suffix(hardfault("Invalid SVCall vector", pc - 2));
    write_register(15, enter_exception(EXCEPTION_SVC, pc - 2, vector));
    return 0;
}

static InstructionExecutor decode_svc(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->operand = instr & 255;
    return execute_svc;
}

static int execute_b(unsigned int pc, const DecodedInstruction *decoded)
{
    unsigned int rb = decoded->operand;

    rb += pc + 2;
    if (DISS) fprintf(stderr, "b     0x%08X", rb - 4);
    write_register(15, rb);
    clks++;
    return 0;
}

static InstructionExecutor decode_b(unsigned int instr, DecodedInstruction *decoded)
{
    decoded->operand = ((instr & 0x7FFu) ^ 0x400u) * 2u - 0x800u;
    return execute_b;
}

static int invalid_instruction(unsigned int pc, unsigned int inst, unsigned int second)
{
    fprintf(stderr, "invalid instruction 0x%08X 0x%04X", pc - 4, inst);
    if (inst >= 0xE800) fprintf(stderr, " 0x%04X", second);
    fputc('\n', stderr);
    return 1;
}

static int execute_invalid(unsigned int pc, const DecodedInstruction *decoded)
{
    return invalid_instruction(pc, decoded->operand & 0xFFFF, decoded->operand >> 16);
}

static InstructionExecutor decode_wide(unsigned int instr, DecodedInstruction *decoded)
{
    unsigned int inst = instr & 0xFFFF;
    unsigned int second = instr >> 16;

    if (inst == 0xF3EF && (second & 0xF000) == 0x8000) {
        unsigned int rd = (second >> 8) & 15;
        if (rd != 13 && rd != 15)
            return decode_mrs(instr, decoded);
    }
    if ((inst & 0xFFF0) == 0xF380 && (second & 0xFF00) == 0x8800) {
        unsigned int rn = inst & 15;
        if (rn != 13 && rn != 15)
            return decode_msr(instr, decoded);
    }
    if (inst == 0xF3BF) {
        switch (second & 0xFFF0) {
        case 0x8F40: return decode_dsb(instr, decoded);
        case 0x8F50: return decode_dmb(instr, decoded);
        case 0x8F60: return decode_isb(instr, decoded);
        }
    }
    if ((inst & 0xFFF0) == 0xF7F0 && (second & 0xF000) == 0xA000)
        return decode_udf_w(instr, decoded);
    if ((inst & 0xF800) == 0xF000 && (second & 0xD000) == 0xD000)
        return decode_bl(instr, decoded);
    decoded->operand = instr;
    return execute_invalid;
}

static InstructionExecutor decode_narrow(unsigned int instr, DecodedInstruction *decoded)
{
    unsigned int inst = instr;

    switch (inst & 0xF000) {
    case 0x0000:
        if ((inst & 0xF800) == 0x0000) return decode_lsl_imm(instr, decoded);
        if ((inst & 0xF800) == 0x0800) return decode_lsr_imm(instr, decoded);
        break;
    case 0x1000:
        if ((inst & 0xF800) == 0x1000) return decode_asr_imm(instr, decoded);
        if ((inst & 0xFE00) == 0x1800) return decode_add_reg(instr, decoded);
        if ((inst & 0xFE00) == 0x1A00) return decode_sub_reg(instr, decoded);
        if ((inst & 0xFE00) == 0x1C00 && (inst & 0x01C0))
            return decode_add_imm3(instr, decoded);
        if ((inst & 0xFFC0) == 0x1C00) return decode_mov_reg(instr, decoded);
        if ((inst & 0xFE00) == 0x1E00) return decode_sub_imm3(instr, decoded);
        break;
    case 0x2000:
        if ((inst & 0xF800) == 0x2000) return decode_mov_imm(instr, decoded);
        if ((inst & 0xF800) == 0x2800) return decode_cmp_imm(instr, decoded);
        break;
    case 0x3000:
        if ((inst & 0xF800) == 0x3000) return decode_add_imm8(instr, decoded);
        if ((inst & 0xF800) == 0x3800) return decode_sub_imm8(instr, decoded);
        break;
    case 0x4000:
        if ((inst & 0xFFC0) == 0x4000) return decode_and(instr, decoded);
        if ((inst & 0xFFC0) == 0x4040) return decode_eor(instr, decoded);
        if ((inst & 0xFFC0) == 0x4080) return decode_lsl_reg(instr, decoded);
        if ((inst & 0xFFC0) == 0x40C0) return decode_lsr_reg(instr, decoded);
        if ((inst & 0xFFC0) == 0x4100) return decode_asr_reg(instr, decoded);
        if ((inst & 0xFFC0) == 0x4140) return decode_adc(instr, decoded);
        if ((inst & 0xFFC0) == 0x4180) return decode_sbc(instr, decoded);
        if ((inst & 0xFFC0) == 0x41C0) return decode_ror(instr, decoded);
        if ((inst & 0xFFC0) == 0x4200) return decode_tst(instr, decoded);
        if ((inst & 0xFFC0) == 0x4240) return decode_neg(instr, decoded);
        if ((inst & 0xFFC0) == 0x4280) return decode_cmp_reg(instr, decoded);
        if ((inst & 0xFFC0) == 0x42C0) return decode_cmn(instr, decoded);
        if ((inst & 0xFFC0) == 0x4300) return decode_orr(instr, decoded);
        if ((inst & 0xFFC0) == 0x4340) return decode_mul(instr, decoded);
        if ((inst & 0xFFC0) == 0x4380) return decode_bic(instr, decoded);
        if ((inst & 0xFFC0) == 0x43C0) return decode_mvn(instr, decoded);
        if ((inst & 0xFF00) == 0x4400) return decode_add_high(instr, decoded);
        if ((inst & 0xFF00) == 0x4500) return decode_cmp_high(instr, decoded);
        if ((inst & 0xFF00) == 0x4600) return decode_mov_high(instr, decoded);
        if ((inst & 0xFF87) == 0x4700) return decode_bx(instr, decoded);
        if ((inst & 0xFF87) == 0x4780) return decode_blx_reg(instr, decoded);
        if ((inst & 0xF800) == 0x4800) return decode_ldr_literal(instr, decoded);
        break;
    case 0x5000:
        if ((inst & 0xFE00) == 0x5000) return decode_str_reg(instr, decoded);
        if ((inst & 0xFE00) == 0x5200) return decode_strh_reg(instr, decoded);
        if ((inst & 0xFE00) == 0x5400) return decode_strb_reg(instr, decoded);
        if ((inst & 0xFE00) == 0x5600) return decode_ldrsb(instr, decoded);
        if ((inst & 0xFE00) == 0x5800) return decode_ldr_reg(instr, decoded);
        if ((inst & 0xFE00) == 0x5A00) return decode_ldrh_reg(instr, decoded);
        if ((inst & 0xFE00) == 0x5C00) return decode_ldrb_reg(instr, decoded);
        if ((inst & 0xFE00) == 0x5E00) return decode_ldrsh(instr, decoded);
        break;
    case 0x6000:
        if ((inst & 0xF800) == 0x6000) return decode_str_imm(instr, decoded);
        if ((inst & 0xF800) == 0x6800) return decode_ldr_imm(instr, decoded);
        break;
    case 0x7000:
        if ((inst & 0xF800) == 0x7000) return decode_strb_imm(instr, decoded);
        if ((inst & 0xF800) == 0x7800) return decode_ldrb_imm(instr, decoded);
        break;
    case 0x8000:
        if ((inst & 0xF800) == 0x8000) return decode_strh_imm(instr, decoded);
        if ((inst & 0xF800) == 0x8800) return decode_ldrh_imm(instr, decoded);
        break;
    case 0x9000:
        if ((inst & 0xF800) == 0x9000) return decode_str_sp(instr, decoded);
        if ((inst & 0xF800) == 0x9800) return decode_ldr_sp(instr, decoded);
        break;
    case 0xA000:
        if ((inst & 0xF800) == 0xA000) return decode_adr(instr, decoded);
        if ((inst & 0xF800) == 0xA800) return decode_add_from_sp(instr, decoded);
        break;
    case 0xB000:
        if ((inst & 0xFF80) == 0xB000) return decode_add_sp(instr, decoded);
        if ((inst & 0xFF80) == 0xB080) return decode_sub_sp(instr, decoded);
        if ((inst & 0xFFC0) == 0xB200) return decode_sxth(instr, decoded);
        if ((inst & 0xFFC0) == 0xB240) return decode_sxtb(instr, decoded);
        if ((inst & 0xFFC0) == 0xB280) return decode_uxth(instr, decoded);
        if ((inst & 0xFFC0) == 0xB2C0) return decode_uxtb(instr, decoded);
        if ((inst & 0xFE00) == 0xB400) return decode_push(instr, decoded);
        if ((inst & 0xFFF7) == 0xB650) return decode_setend(instr, decoded);
        if (inst == 0xB662) return decode_cpsie(instr, decoded);
        if (inst == 0xB672) return decode_cpsid(instr, decoded);
        if ((inst & 0xFFC0) == 0xBA00) return decode_rev(instr, decoded);
        if ((inst & 0xFFC0) == 0xBA40) return decode_rev16(instr, decoded);
        if ((inst & 0xFFC0) == 0xBAC0) return decode_revsh(instr, decoded);
        if ((inst & 0xFE00) == 0xBC00) return decode_pop(instr, decoded);
        if ((inst & 0xFF00) == 0xBE00) return decode_bkpt(instr, decoded);
        if ((inst & 0xFF0F) == 0xBF00) {
            switch (inst) {
            case 0xBF10: return decode_yield(instr, decoded);
            case 0xBF20: return decode_wfe(instr, decoded);
            case 0xBF30: return decode_wfi(instr, decoded);
            case 0xBF40: return decode_sev(instr, decoded);
            default: return decode_nop(instr, decoded);
            }
        }
        break;
    case 0xC000:
        if ((inst & 0xF800) == 0xC000) return decode_stmia(instr, decoded);
        if ((inst & 0xF800) == 0xC800) return decode_ldmia(instr, decoded);
        break;
    case 0xD000:
        if ((inst & 0xFF00) == 0xDE00) return decode_udf(instr, decoded);
        switch ((inst >> 8) & 15) {
        case 0x0: return decode_beq(instr, decoded);
        case 0x1: return decode_bne(instr, decoded);
        case 0x2: return decode_bcs(instr, decoded);
        case 0x3: return decode_bcc(instr, decoded);
        case 0x4: return decode_bmi(instr, decoded);
        case 0x5: return decode_bpl(instr, decoded);
        case 0x6: return decode_bvs(instr, decoded);
        case 0x7: return decode_bvc(instr, decoded);
        case 0x8: return decode_bhi(instr, decoded);
        case 0x9: return decode_bls(instr, decoded);
        case 0xA: return decode_bge(instr, decoded);
        case 0xB: return decode_blt(instr, decoded);
        case 0xC: return decode_bgt(instr, decoded);
        case 0xD: return decode_ble(instr, decoded);
        }
        if ((inst & 0xFF00) == 0xDF00) return decode_svc(instr, decoded);
        break;
    case 0xE000:
        if ((inst & 0xF800) == 0xE000) return decode_b(instr, decoded);
        break;
    }
    decoded->operand = instr;
    return execute_invalid;
}

int execute ( void )
{
    unsigned int pc;
    pc=read_register(15);
    if (active_exception && (pc & 0xFFFFFFF0u) == 0xFFFFFFF0u) {
        unsigned int exc_return = (pc - 2) | 1u;
        if (exc_return != EXC_RETURN_HANDLER && exc_return != EXC_RETURN_THREAD_MSP &&
            exc_return != EXC_RETURN_THREAD_PSP)
            return hardfault("Invalid exception return", pc);
        pc = return_from_exception(exc_return);
    }

    if (systick_pending && can_take_exception(EXCEPTION_SYSTICK))
    {
        unsigned int vector = fetch32(entry + 4 * EXCEPTION_SYSTICK);

        systick_pending = 0;
        systick_ints++;
        pc = enter_exception(EXCEPTION_SYSTICK, pc - 2, vector);
    }


    const unsigned int address = pc - 2;
    DecodedInstruction decoded;
#if PAGE_STATS
    single_instructions++;
#endif
    const unsigned int inst = fetch16(address);
    clks++;
    pc += 2;
    write_register(15, pc);

    const char *sym = NULL;
    if (DISS) {
        if (DISR) dump_registers();
        fprintf(stderr, "--- 0x%08X: 0x%04X ", pc - 4, inst);
        sym = get_sym(pc - 4);
    }
    if (output_vcd) {
        unsigned int bit;
        fputc('b', fpvcd);
        for (bit = 0x8000; bit; bit >>= 1)
            fputc((bit & inst) ? '1' : '0', fpvcd);
        fprintf(fpvcd, " inst\n");
    }

    instructions++;
    unsigned int instr = inst;
    if (inst >= 0xE800) {
        const unsigned int second = fetch16(pc - 2);
        clks++;
        if (DISS) fprintf(stderr, "0x%04X ", second);
        instr |= second << 16;
    }
    InstructionExecutor func = inst >= 0xE800 ? decode_wide(instr, &decoded)
                                              : decode_narrow(instr, &decoded);
    int result = func(pc, &decoded);

    if (DISS && result == 0)
        fprintf(stderr, sym ? " ; %s\n" : "\n", sym);
    return result == NO_TRACE_SUFFIX ? 0 : result;
}

// Leave the final mapped page on the single-step path so a wide fetch at
// the last halfword still reports the unmapped second halfword.
static int page_address(unsigned int address)
{
    return address < 0x10000000u - CODE_PAGE_BYTES;
}

#if defined(__GNUC__)
__attribute__((noinline, cold))
#endif
static int pending_systick_can_run(void)
{
    return can_take_exception(EXCEPTION_SYSTICK);
}

static int interrupt_due(void)
{
    return systick_pending && pending_systick_can_run();
}

static int decode_current_page(unsigned int pc, const DecodedInstruction *current)
{
    // pc is four bytes ahead of the current instruction during execution.
    const unsigned int address = (pc - 4) & ROMADDMASK;
    const unsigned int base = address & ~(CODE_PAGE_BYTES - 1u);
    CodePage *page = code_pages[base / CODE_PAGE_BYTES];

    // Decode each possible halfword entry point independently. A branch can
    // target any halfword. A wide instruction may end on the next page.
    for (unsigned int slot = 0; slot < PAGE_SLOTS; ++slot) {
        const unsigned int halfword = base / 2 + slot;
        const unsigned int first = rom[halfword];
        DecodedInstruction *decoded = &page->decoded[slot];

        if (first >= 0xE800) {
            const unsigned int second = rom[(halfword + 1) & (ROMSIZE / 2 - 1u)];
            decoded->width = 2;
            page->func[slot] = decode_wide(first | (second << 16), decoded);
        } else {
            decoded->width = 1;
            page->func[slot] = decode_narrow(first, decoded);
        }
    }
#if PAGE_STATS
    pages_decoded++;
#endif

    const unsigned int slot = (address - base) / 2;
    fetches += current->width;
    clks += current->width;
    return page->func[slot](pc, current);
}

static CodePage *get_code_page(unsigned int base)
{
    const unsigned int index = (base & ROMADDMASK) / CODE_PAGE_BYTES;
    CodePage *page = code_pages[index];

    if (!page) {
        page = calloc(1, sizeof(*page));
        if (!page) {
            fprintf(stderr, "Unable to allocate decoded code page\n");
            exit(1);
        }
        for (unsigned int slot = 0; slot < PAGE_SLOTS; ++slot)
            page->func[slot] = decode_current_page;
        code_pages[index] = page;
    }
    return page;
}

static int execute_page(void)
{
    unsigned int address = reg_norm[15] - 2;
    unsigned int base;
    CodePage *page;
    InstructionExecutor *func;
    const DecodedInstruction *decoded;

transfer:
    // Same-page branches restart at their target slot. Cross-page branches
    // select the target page here without nesting calls to execute_page().
    base = address & ~(CODE_PAGE_BYTES - 1u);
    page = get_code_page(base);
    func = page->func;
    decoded = page->decoded;

dispatch:
    switch ((address - base) / 2) {
    case 0: goto slot_0;
    case 1: goto slot_1;
    case 2: goto slot_2;
    case 3: goto slot_3;
    case 4: goto slot_4;
    case 5: goto slot_5;
    case 6: goto slot_6;
    case 7: goto slot_7;
    case 8: goto slot_8;
    case 9: goto slot_9;
    case 10: goto slot_10;
    case 11: goto slot_11;
    case 12: goto slot_12;
    case 13: goto slot_13;
    case 14: goto slot_14;
    case 15: goto slot_15;
    case 16: goto slot_16;
    case 17: goto slot_17;
    case 18: goto slot_18;
    case 19: goto slot_19;
    case 20: goto slot_20;
    case 21: goto slot_21;
    case 22: goto slot_22;
    case 23: goto slot_23;
    case 24: goto slot_24;
    case 25: goto slot_25;
    case 26: goto slot_26;
    case 27: goto slot_27;
    case 28: goto slot_28;
    case 29: goto slot_29;
    case 30: goto slot_30;
    case 31: goto slot_31;
#if CODE_PAGE_BYTES == 128
    case 32: goto slot_32;
    case 33: goto slot_33;
    case 34: goto slot_34;
    case 35: goto slot_35;
    case 36: goto slot_36;
    case 37: goto slot_37;
    case 38: goto slot_38;
    case 39: goto slot_39;
    case 40: goto slot_40;
    case 41: goto slot_41;
    case 42: goto slot_42;
    case 43: goto slot_43;
    case 44: goto slot_44;
    case 45: goto slot_45;
    case 46: goto slot_46;
    case 47: goto slot_47;
    case 48: goto slot_48;
    case 49: goto slot_49;
    case 50: goto slot_50;
    case 51: goto slot_51;
    case 52: goto slot_52;
    case 53: goto slot_53;
    case 54: goto slot_54;
    case 55: goto slot_55;
    case 56: goto slot_56;
    case 57: goto slot_57;
    case 58: goto slot_58;
    case 59: goto slot_59;
    case 60: goto slot_60;
    case 61: goto slot_61;
    case 62: goto slot_62;
    case 63: goto slot_63;
#endif
    }
    return 0;

// A slot has a fixed offset and fixed operand index. Straight-line code
// falls through to the next call. The checks preserve per-instruction
// timing, interrupt delivery, input polling, and changes to the PC.
#define RUN_SLOT(n)                                                           \
    slot_##n: {                                                               \
        const unsigned int pc = base + 2 * (n) + 4;                           \
        const unsigned long previous_clks = clks;                             \
        fetches += decoded[n].width;                                          \
        clks += decoded[n].width;                                             \
        COUNT_PAGE_INSTRUCTION();                                             \
        instructions++;                                                       \
        reg_norm[15] = pc;                                                    \
        if (func[n](pc, &decoded[n])) return 1;                               \
        advance_systick(clks - previous_clks);                                \
        if (waiting != NoWait || (instructions & 0x7F) == 0 || interrupt_due())\
            return 0;                                                         \
        if (reg_norm[15] != pc) goto redirected;                              \
    }

    RUN_SLOT(0);
    RUN_SLOT(1);
    RUN_SLOT(2);
    RUN_SLOT(3);
    RUN_SLOT(4);
    RUN_SLOT(5);
    RUN_SLOT(6);
    RUN_SLOT(7);
    RUN_SLOT(8);
    RUN_SLOT(9);
    RUN_SLOT(10);
    RUN_SLOT(11);
    RUN_SLOT(12);
    RUN_SLOT(13);
    RUN_SLOT(14);
    RUN_SLOT(15);
    RUN_SLOT(16);
    RUN_SLOT(17);
    RUN_SLOT(18);
    RUN_SLOT(19);
    RUN_SLOT(20);
    RUN_SLOT(21);
    RUN_SLOT(22);
    RUN_SLOT(23);
    RUN_SLOT(24);
    RUN_SLOT(25);
    RUN_SLOT(26);
    RUN_SLOT(27);
    RUN_SLOT(28);
    RUN_SLOT(29);
    RUN_SLOT(30);
    RUN_SLOT(31);
#if CODE_PAGE_BYTES == 128
    RUN_SLOT(32);
    RUN_SLOT(33);
    RUN_SLOT(34);
    RUN_SLOT(35);
    RUN_SLOT(36);
    RUN_SLOT(37);
    RUN_SLOT(38);
    RUN_SLOT(39);
    RUN_SLOT(40);
    RUN_SLOT(41);
    RUN_SLOT(42);
    RUN_SLOT(43);
    RUN_SLOT(44);
    RUN_SLOT(45);
    RUN_SLOT(46);
    RUN_SLOT(47);
    RUN_SLOT(48);
    RUN_SLOT(49);
    RUN_SLOT(50);
    RUN_SLOT(51);
    RUN_SLOT(52);
    RUN_SLOT(53);
    RUN_SLOT(54);
    RUN_SLOT(55);
    RUN_SLOT(56);
    RUN_SLOT(57);
    RUN_SLOT(58);
    RUN_SLOT(59);
    RUN_SLOT(60);
    RUN_SLOT(61);
    RUN_SLOT(62);
    RUN_SLOT(63);
#endif
#undef RUN_SLOT

redirected:
    address = reg_norm[15] - 2;
    if ((address & ~(CODE_PAGE_BYTES - 1u)) == base) goto dispatch;
    if (page_address(address)) goto transfer;
    return 0;
}

//-------------------------------------------------------------------
int reset ( void )
{
    unsigned int tenms;

    memset(ram,0x00,sizeof(ram));

    systick_ctrl=SYSTICK_CLKSOURCE;
    systick_reload=0x00000000;
    systick_count=0x00000000;
    /*--------------CALIB-------------*/
    systick_calibrate=CALIB_NOREF;
    if (cpuhz % 100)
        systick_calibrate |= CALIB_SKEW;
    tenms = cpuhz / 100;
    if (tenms < 0x01000000)
        systick_calibrate |= tenms;
    /*--------------------------------*/
    active_exception=0;
    systick_pending=0;
    primask=0;
    psp=0;
    control=0;
    shpr2=0;
    shpr3=0;
    cpsr=0;
    reg_event=0;
    waiting=NoWait;

    reg_norm[13]=fetch32(entry); //cortex-m
    reg_norm[14]=0xFFFFFFFF;
    reg_norm[15]=fetch32(entry+4); //cortex-m
    if((reg_norm[15]&1)==0)
    {
        fprintf(stderr,"reset vector with an ARM address 0x%08X\n",reg_norm[15]);
        exit(1);
    }
    reg_norm[15]&=~1;
    reg_norm[15]+=2;

    clks=0;
    instructions=0;
    fetches=0;
    reads=0;
    writes=0;

    return(0);
}
//-------------------------------------------------------------------
static void poll_host_input(void)
{
#if HAVE_FENSTER
    if (frame_buffer) fb_poll();
#endif
    if (console_input_open) {
        unsigned char byte;
        while ((input_write_ptr + 1) % THOR_MAXINPUT != input_read_ptr) {
            int n = console_read(&byte);
            if (n <= 0) {
                if (n < 0) console_input_open = 0;
                break;
            }
            input_char(byte, EvtKey, -1, -1);
        }
    }
}

static void wait_for_host_input(void)
{
    struct timeval interval = {0, 10000};
#ifdef _WIN32
    if (!console_input_open || console_socket == BAD_SOCKET) {
        Sleep(10);
        return;
    }
#endif
    fd_set fds;
    int nfds = 0;

    FD_ZERO(&fds);
    if (console_input_open) {
        if (console_socket != BAD_SOCKET) {
            FD_SET(console_socket, &fds);
            nfds = socket_nfds(console_socket);
        }
#ifndef _WIN32
        else {
            FD_SET(STDIN_FILENO, &fds);
            nfds = STDIN_FILENO + 1;
        }
#endif
    }
    select(nfds, &fds, NULL, NULL, frame_buffer ? &interval : NULL);
}

int run ( void )
{
    esp_reset();
    reset();
    while(1)
    {
        unsigned long previous_clks;

        if (waiting != NoWait || (instructions & 0x7F) == 0)
            poll_host_input();

        if (waiting != NoWait) {
            // Queued console input can wake WFI without a guest IRQ vector.
            int irq_wakes = waiting == WaitForInt ?
                exception_priority(EXCEPTION_SYSTICK) < exception_priority(active_exception) :
                can_take_exception(EXCEPTION_SYSTICK);
            int wake = (irq_wakes && systick_pending) ||
                       (waiting == WaitForInt && input_read_ptr != input_write_ptr);

            if (waiting == WaitForEvt && reg_event) {
                reg_event = 0;
                wake = 1;
            }
            if (!wake && irq_wakes &&
                (systick_ctrl & (SYSTICK_ENABLE | SYSTICK_TICKINT)) ==
                (SYSTICK_ENABLE | SYSTICK_TICKINT) &&
                (systick_count != 0 || systick_reload != 0)) {
                unsigned int ticks = systick_count ? systick_count : systick_reload + 1;

                // Advance to the interrupt without fetching any instructions.
                clks += ticks;
                advance_systick(ticks);
                wake = 1;
            }
            if (!wake) {
                wait_for_host_input();
                continue;
            }
            waiting = NoWait;
        }

        if(output_vcd)
        {
            fprintf(fpvcd,"#%u\n",vcdcount++);
        }
        if (page_address(reg_norm[15] - 2) && !interrupt_due() &&
            !DBUG && !DBUGFETCH && !DBUGREG && !DISS && !output_vcd) {
            if (execute_page()) break;
            continue;
        }
        previous_clks = clks;
        if (execute()) break;
        advance_systick(clks - previous_clks);
    }
    esp_close();
    for (unsigned int i = 0; i < PAGE_COUNT; ++i) {
        free(code_pages[i]);
        code_pages[i] = NULL;
    }
    dump_counters();
    return(0);
}
//-------------------------------------------------------------------
unsigned int load_binary(unsigned int addr, const char *name)
{
    int fd = open(name, O_RDONLY | O_BINARY);
    if (fd < 0) {
        perror(name);
        exit(1);
    }
    int64_t size = disk_seek(fd, 0, SEEK_END);
    if ((addr & 1) || addr > ROMSIZE || size < 0 || size > ROMSIZE - addr ||
        disk_seek(fd, 0, SEEK_SET) < 0) {
        fprintf(stderr, "ROM does not fit at 0x%08x: %s\n", addr, name);
        exit(1);
    }
    unsigned char *dest = (unsigned char *)&rom[addr >> 1];
    if (size & 1) dest[size] = 0x0a;
    for (int offset = 0; offset < size;) {
        int n = read(fd, dest + offset, (unsigned int)(size - offset));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            fprintf(stderr, "Cannot read ROM: %s\n", name);
            exit(1);
        }
        offset += n;
    }
    close(fd);
    return ((unsigned int)size + 1) & ~1u;
}
//-------------------------------------------------------------------
unsigned int htoi(const char *h)
{
	unsigned int r = 0;
    char c;

	while (*h) {
		r <<= 4;
		c = toupper(*h);
		r += c - (c > '9' ? 55 : 48);
		h++;
	}
	return r;
}
//-------------------------------------------------------------------
static void stop_server(void)
{
    socket_close(console_socket);
}

static void start_server(int port)
{
    struct sockaddr_in address = {0};
    int reuse = 1;

    if (console_socket != BAD_SOCKET || port < 1 || port > 65535) {
        fprintf(stderr, "Specify one TCP console port between 1 and 65535\n");
        exit(1);
    }
    HostSocket server = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (server == BAD_SOCKET) {
        fprintf(stderr, "Cannot create TCP console socket (error %d)\n", socket_error());
        exit(1);
    }
    (void)setsockopt(server, SOL_SOCKET, SO_REUSEADDR, (const char *)&reuse, sizeof reuse);
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons((uint16_t)port);
    if (bind(server, (const struct sockaddr *)&address, sizeof address) != 0 ||
        listen(server, 1) != 0) {
        fprintf(stderr, "Cannot listen on TCP port %d (error %d)\n", port, socket_error());
        socket_close(server);
        exit(1);
    }
    fprintf(stderr, "Waiting for connection\n");
    console_socket = accept(server, NULL, NULL);
    socket_close(server);
    if (console_socket == BAD_SOCKET || nonblocking(console_socket) != 0
#ifndef _WIN32
        || console_socket >= FD_SETSIZE
#endif
    ) {
        fprintf(stderr, "Cannot initialize TCP console connection\n");
        exit(1);
    }
#ifdef SO_NOSIGPIPE
    (void)setsockopt(console_socket, SOL_SOCKET, SO_NOSIGPIPE, (const char *)&reuse, sizeof reuse);
#endif
    atexit(stop_server);
    fprintf(stderr, "Connected\n");
}
//-------------------------------------------------------------------
const char options[] =
#if HAVE_FENSTER
	"c:d:e:f:g:h:m:o:p:rsv?"
#else
	"c:d:e:f:h:m:o:p:rsv?"
#endif
;
//-------------------------------------------------------------------
static void usage()
{
    fprintf(stderr, "usage: thumbulator [options] <rom.bin>...\n");
    fprintf(stderr, "Options:\n");
    fprintf(stderr, "    -c <cpuid>         set CPUID\n");
    fprintf(stderr, "    -d <dump.out>      set dump output file name\n");
    fprintf(stderr, "    -e <entry>         set entry address\n");
    fprintf(stderr, "    -f <freq>          set CPU frequency in Hz (default 8MHz)\n");
#if HAVE_FENSTER
    fprintf(stderr, "    -g WxH             init gfx framebuffer\n");
#endif
    fprintf(stderr, "    -h <disk.img>      set next disk image\n");
    fprintf(stderr, "    -m <symbol.map>    load symbols (fmt: sym addr)\n");
    fprintf(stderr, "    -o <org>           set load address\n");
    fprintf(stderr, "    -p <port>          start TCP server on <port>\n");
    fprintf(stderr, "    -r                 dump registers in disassembly\n");
    fprintf(stderr, "    -s                 enable disassembly\n");
    fprintf(stderr, "    -v                 enable VCD output\n");
    fprintf(stderr, "    -?                 help\n");
    exit(1);
}
//-------------------------------------------------------------------
void handle_cmd_line(int argc, char *argv[])
{
	int i, c, fd;
    const char *p, *opt, *optarg;
	unsigned int org = 0;
    int64_t off;

    if (1 == argc)
        usage();

    for (i = 1; i < argc; i++) {
        opt    = argv[i];
        optarg = i+1 < argc ? argv[i+1] : NULL;
        if (opt[0] != '-') {
            org += load_binary(org, opt);
            continue;
        }
        c = opt[1];
        p = strchr(options, opt[1]);
        if (p && p[1] == ':') {
            if (NULL == optarg) {
                fprintf(stderr, "No argument for %s\n", opt);
                exit(1);
            }
            i++;
        }
		switch (c) {
		case 'c': cpuid = htoi(optarg); break;
		case 'd': output_file_name = optarg; break;
		case 'e': entry = htoi(optarg); break;
        case 'f': cpuhz = atoi(optarg); break;
#if HAVE_FENSTER
        case 'g': {
            char *end;
            const char *height;
            unsigned long w = strtoul(optarg, &end, 10);
            if (*end != 'x' || !isdigit((unsigned char)optarg[0])) {
                fprintf(stderr, "Framebuffer size must be WxH\n");
                exit(1);
            }
            height = end + 1;
            unsigned long h = strtoul(height, &end, 10);
            if (*end || !isdigit((unsigned char)height[0]) || !w || !h || w > FB_BYTES_MAX / 4 / h) {
                fprintf(stderr, "Invalid framebuffer size (maximum 15 MiB)\n");
                exit(1);
            }
            fb_width = (unsigned int)w;
            fb_height = (unsigned int)h;
            break;
        }
#endif
        case 'h':
            if (disk_count == MAX_DISK) {
                fprintf(stderr, "Not enough disk slots (max. %d)!", MAX_DISK);
                exit(1);
            }
            fd = open(optarg, O_RDWR | O_BINARY);
            if (fd < 0) {
                fprintf(stderr, "Cannot open %s!", optarg);
                exit(1);
            }
            disk_fd[disk_count] = fd;
            off = disk_seek(fd, 0, SEEK_END);
            disk_size[disk_count++] = off < 0 ? -1 : off - (int64_t)sizeof(disk_buffer);
            break;
		case 'm': load_syms(optarg); break;
		case 'o': org = htoi(optarg); break;
		case 'p': start_server(atoi(optarg)); break;
        case 'r': DISR = 1; break;
        case 's': DISS = 1; break;
        case 'v': output_vcd = 1; break;
        case '?':
        default:  usage(); break;
		}
	}
}
//-------------------------------------------------------------------
int main ( int argc, char *argv[] )
{
    int ra;

    init_syms();
    output_vcd=0;
    cpuid = 0;
    cpuhz = 8000000;
    memset(rom,0xFF,sizeof(rom));
    memset(ram,0x00,sizeof(ram));
    frame_buffer = NULL;
    fb_width = fb_height = 0;
    disk_count = 0;
    for (ra = 0; ra < MAX_DISK; ra++)
        disk_fd[ra] = -1;
    init_sockets();
    handle_cmd_line(argc, argv);
#ifdef _WIN32
    _setmode(STDIN_FILENO, O_BINARY);
    _setmode(STDOUT_FILENO, O_BINARY);
#else
    if (console_socket == BAD_SOCKET) (void)nonblocking(STDIN_FILENO);
#endif

    if(output_vcd)
    {
        fprintf(stderr,"output vcd enabled\n");
        fpvcd=fopen("output.vcd","wt");
        if(fpvcd==NULL)
        {
            fprintf(stderr,"Error creating file output.vcd\n");
            output_vcd=0;
            return(1);
        }
        fprintf(fpvcd,"$version Generated by thumbulator $end\n");
        fprintf(fpvcd,"$timescale 1ns $end\n");
        fprintf(fpvcd,"$scope module thumb $end\n");
        for(ra=0;ra<16;ra++)
        {
            fprintf(fpvcd,"$var wire 32 r%u r%u $end\n",ra,ra);
        }
        fprintf(fpvcd,"$var wire 16 inst inst $end\n");
        fprintf(fpvcd,"$upscope $end\n");
        fprintf(fpvcd,"$enddefinitions $end\n");
        vcdcount=0;
        fprintf(fpvcd,"#%u\n",vcdcount++);
        for(ra=0;ra<16;ra++)
        {
            fprintf(fpvcd,"b0 r%u\n",ra);
        }
        fprintf(fpvcd,"b0 inst\n");
    }

#if HAVE_FENSTER
    if (fb_width) {
        fb_pixels = fb_width * fb_height;
        frame_buffer = calloc(fb_pixels, sizeof(*frame_buffer));
        if (!frame_buffer) {
            fprintf(stderr, "Cannot allocate framebuffer\n");
            return 1;
        }
        fb_open();
    }
#endif

    run();

    if(output_vcd)
    {
        fclose(fpvcd);
    }
    for (ra = 0; ra < MAX_DISK; ra++)
        if (disk_fd[ra] >= 0)
            close(disk_fd[ra]);
    return(0);
}
//-------------------------------------------------------------------
//-------------------------------------------------------------------
//-------------------------------------------------------------------



//-------------------------------------------------------------------------
//
// Copyright (c) 2010 David Welch dwelch@dwelch.com
//
// Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files (the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
//
//-------------------------------------------------------------------------


// vim:ts=4 sw=4 et:
