#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <time.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/ioctl.h>
#include <netinet/in.h>

#include <kernel/net/wlan/wlan.h>

#define WIFI_DEV_PATH               "/dev/wlan0"
#define WLAN_SOCK_PATH              "/var/run/wlan.sock"

#define EAPOL_ETHERTYPE             0x888E
#define WLAN_CAPABILITY_PRIV        (1 << 4)

#define SCAN_STALE_SEC              15
#define INITIAL_SCAN_WAIT_ITERS     60      /* 60 * 100ms = 6s max wait */
#define INITIAL_SCAN_WAIT_US        100000


/* IEEE 802.1X / EAPOL key frame */
struct __attribute__((packed)) eapol_key_frame
{
    uint8_t  dst_mac[6];
    uint8_t  src_mac[6];
    uint16_t ethertype;        /* 0x888E (big-endian) */
    uint8_t  version;          /* 1 or 2 */
    uint8_t  type;             /* 3 = EAPOL-Key */
    uint16_t body_len;         /* big-endian */
    uint8_t  descriptor_type;  /* 2 = RSN (WPA2) */
    uint16_t key_info;         /* big-endian */
    uint16_t key_length;       /* big-endian */
    uint8_t  replay_counter[8];
    uint8_t  key_nonce[32];
    uint8_t  key_iv[16];
    uint8_t  key_rsc[8];
    uint8_t  reserved[8];
    uint8_t  key_mic[16];
    uint16_t key_data_len;     /* big-endian */
    uint8_t  key_data[];
};


/* Server connection states */
enum wlan_state_e
{
    STATE_DISCONNECTED = 0,
    STATE_SCANNING,
    STATE_CONNECTING,
    STATE_CONNECTED,
    STATE_ERROR
};


/* Global state vars */
static enum wlan_state_e            g_state = STATE_DISCONNECTED;
static char                         g_last_error[64] = "NONE";
static struct wlan_mac_param_t      g_mac;
static struct wlan_scan_results_t   g_cached_results;
static struct wlan_bss_info_t       g_target_bss;
static uint8_t                      g_pmk[32];
static uint8_t                      g_ptk[60];
static uint8_t                      g_snonce[32];
static int                          g_msg1_retries = 0;
static time_t                       g_connect_start = 0;
static int                          g_has_scanned = 0;
static time_t                       g_last_scan_time = 0;

static const uint8_t g_wpa2_rsn_ie[] =
{
    0x30, 0x14, 0x01, 0x00,
    0x00, 0x0f, 0xac, 0x04,             /* Group Cipher: CCMP */
    0x01, 0x00, 0x00, 0x0f, 0xac, 0x04, /* Pairwise Cipher: CCMP */
    0x01, 0x00, 0x00, 0x0f, 0xac, 0x02, /* AKM: PSK */
    0x00, 0x00
};


/* Helper functions defined in wlan-ctrl-crypto.c */
extern int derive_pmk(const char *passphrase, const char *ssid, uint8_t *out_pmk);
extern void derive_ptk(const uint8_t *pmk,
                       const uint8_t *sta_mac, const uint8_t *bssid,
                       const uint8_t *snonce, const uint8_t *anonce,
                       uint8_t *out_ptk);
extern void compute_eapol_mic(const uint8_t *kck, uint8_t *eapol_pkt, size_t eapol_len,
                              uint8_t *out_mic);
extern int aes_key_unwrap(const uint8_t kek[16], const uint8_t *cipher, size_t cipher_len,
                          uint8_t *plain);
extern int extract_gtk_from_keydata(const uint8_t *data, size_t len,
                                    uint8_t out_gtk[32], int *out_key_idx);


/**********************************************************
 * Helper functions
 **********************************************************/

static uint16_t read_be16(const uint8_t *p)
{
    return ((uint16_t)p[0] << 8) | p[1];
}


static void write_be16(uint8_t *p, uint16_t v)
{
    p[0] = (v >> 8) & 0xFF;
    p[1] = v & 0xFF;
}


static const char *state_to_str(enum wlan_state_e st)
{
    switch(st)
    {
        case STATE_SCANNING:   return "SCANNING";
        case STATE_CONNECTING: return "CONNECTING";
        case STATE_CONNECTED:  return "CONNECTED";
        case STATE_ERROR:      return "ERROR";
        default:               return "DISCONNECTED";
    }
}


static int is_scan_stale(time_t now)
{
    if(!g_has_scanned)
    {
        return 1;
    }

    if(now <= g_last_scan_time)
    {
        return 0;
    }

    return (now - g_last_scan_time) >= SCAN_STALE_SEC;
}


static int poll_scan_results_once(int wlan_fd)
{
    struct wlan_scan_results_t tmp;
    memset(&tmp, 0, sizeof(tmp));

    int rc = ioctl(wlan_fd, WLAN_IOCTL_GET_SCAN_RESULTS, &tmp);

    if(rc == 0 || tmp.count > 0 || tmp.scan_done)
    {
        if(tmp.count > 0 || !g_has_scanned)
        {
            g_cached_results = tmp;
        }

        if(tmp.scan_done)
        {
            g_has_scanned = 1;
            g_last_scan_time = time(NULL);

            if(g_state == STATE_SCANNING)
            {
                g_state = STATE_DISCONNECTED;
            }
        }

        return 1;
    }

    return 0;
}


static int trigger_scan_and_optionally_wait(int wlan_fd, int wait_for_completion)
{
    if(g_state == STATE_CONNECTED)
    {
        ioctl(wlan_fd, WLAN_IOCTL_DISCONNECT, 0);
        g_state = STATE_DISCONNECTED;
        usleep(50000);      // give mac80211/cfg80211 a moment to tear down link
    }

    //if(g_state != STATE_SCANNING)
    {
        if(ioctl(wlan_fd, WLAN_IOCTL_SCAN, 0) < 0)
        {
            // if kernel says scan is already in progress (-EAGAIN / -EBUSY), treat as scanning
            if(errno == EAGAIN || errno == EBUSY)
            {
                g_state = STATE_SCANNING;
                strcpy(g_last_error, "NONE");
            }
            else
            {
                return -1;
            }
        }
        else
        {
            g_state = STATE_SCANNING;
            strcpy(g_last_error, "NONE");
        }
    }

    if(!wait_for_completion)
    {
        return 0;
    }

    for(int i = 0; i < INITIAL_SCAN_WAIT_ITERS; i++)
    {
        usleep(INITIAL_SCAN_WAIT_US);
        poll_scan_results_once(wlan_fd);

        if(g_has_scanned && g_state != STATE_SCANNING)
        {
            break;
        }
    }

    return 0;
}


static int is_hidden_ssid(const char *ssid)
{
    if(!ssid || ssid[0] == '\0')
    {
        return 1;
    }

    if(strcmp(ssid, "<hidden>") == 0)
    {
        return 1;
    }

    return 0;
}


static int equals_ignore_case(const char *a, const char *b)
{
    while(*a && *b)
    {
        char ca = (*a >= 'A' && *a <= 'Z') ? (char)(*a + ('a' - 'A')) : *a;
        char cb = (*b >= 'A' && *b <= 'Z') ? (char)(*b + ('a' - 'A')) : *b;

        if(ca != cb)
        {
            return 0;
        }

        a++;
        b++;
    }

    return *a == '\0' && *b == '\0';
}


/**********************************************************
 * Create the Unix server socket
 **********************************************************/

static int create_unix_server(void)
{
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, WLAN_SOCK_PATH, sizeof(addr.sun_path) - 1);

    // check if a live daemon is already listening
    int probe_fd = socket(AF_UNIX, SOCK_STREAM, 0);

    if(probe_fd >= 0)
    {
        if(connect(probe_fd, (struct sockaddr *)&addr, sizeof(addr)) == 0)
        {
            close(probe_fd);
            return -EEXIST;
        }

        close(probe_fd);
    }

    // remove any stale socket file from a prior crash
    unlink(WLAN_SOCK_PATH);

    int sfd = socket(AF_UNIX, SOCK_STREAM, 0);

    if(sfd < 0)
    {
        return -errno;
    }

    if(bind(sfd, (struct sockaddr *)&addr, sizeof(addr)) < 0)
    {
        int err = -errno;
        close(sfd);
        return err;
    }

    if(listen(sfd, 8) < 0)
    {
        int err = -errno;
        close(sfd);
        return err;
    }

    fcntl(sfd, F_SETFL, O_NONBLOCK);

    return sfd;
}


/**********************************************************
 * Handle client commands (from desktop widget or CLI)
 **********************************************************/

static void handle_client_command(int wlan_fd, int client_fd)
{
    char cmd_buf[256];
    char out[4096];

    memset(cmd_buf, 0, sizeof(cmd_buf));

    ssize_t n = read(client_fd, cmd_buf, sizeof(cmd_buf) - 1);

    if(n <= 0)
    {
        return;
    }

    while(n > 0 && (cmd_buf[n - 1] == '\n' || cmd_buf[n - 1] == '\r'))
    {
        cmd_buf[--n] = '\0';
    }

    if(strcmp(cmd_buf, "STATUS") == 0)
    {
        struct wlan_link_info_t linfo;
        memset(&linfo, 0, sizeof(linfo));
        ioctl(wlan_fd, WLAN_IOCTL_GET_LINK_INFO, &linfo);

        const char *ssid = linfo.connected ? linfo.ssid :
                           (g_state == STATE_CONNECTING ? g_target_bss.ssid : "");

        int len = snprintf(out, sizeof(out),
                           "STATE=%s\nSSID=%s\nBSSID=%02X:%02X:%02X:%02X:%02X:%02X\n"
                           "FREQ=%u\nSIGNAL=%d\nERROR=%s\n",
                           state_to_str(g_state),
                           ssid,
                           linfo.bssid[0], linfo.bssid[1], linfo.bssid[2],
                           linfo.bssid[3], linfo.bssid[4], linfo.bssid[5],
                           linfo.freq, linfo.signal_dbm, g_last_error);
        write(client_fd, out, (size_t)len);
    }
    else if(strcmp(cmd_buf, "SCAN") == 0)
    {
        if(trigger_scan_and_optionally_wait(wlan_fd, 0) == 0)
        {
            write(client_fd, "OK\n", 3);
        }
        else
        {
            write(client_fd, "ERROR=SCAN_FAILED\n", 18);
        }
    }
    else if(strcmp(cmd_buf, "RESULTS") == 0 || strncmp(cmd_buf, "RESULTS ", 8) == 0)
    {
        int include_hidden = 0;

        if(strncmp(cmd_buf, "RESULTS ", 8) == 0)
        {
            const char *arg = cmd_buf + 8;

            while(*arg == ' ' || *arg == '\t')
            {
                arg++;
            }

            if(equals_ignore_case(arg, "hidden"))
            {
                include_hidden = 1;
            }
        }

        time_t now = time(NULL);

        if(!g_has_scanned && g_cached_results.count <= 0)
        {
            // client requested results before any scan has run, so scan & wait briefly
            trigger_scan_and_optionally_wait(wlan_fd, 1);
        }
        else if(is_scan_stale(now) && g_state != STATE_CONNECTED && g_state != STATE_CONNECTING)
        {
            // results are older than SCAN_STALE_SEC, so trigger a fresh scan
            trigger_scan_and_optionally_wait(wlan_fd, 0);
            poll_scan_results_once(wlan_fd);
        }
        else
        {
            poll_scan_results_once(wlan_fd);
        }

        // count matching entries so COUNT= matches returned lines
        int shown_count = 0;

        for(int i = 0; i < g_cached_results.count && i < MAX_SCAN_RESULTS; i++)
        {
            const char *raw_ssid = g_cached_results.entries[i].ssid;
            const char *disp_ssid = raw_ssid[0] ? raw_ssid : "<hidden>";

            if(!include_hidden && is_hidden_ssid(disp_ssid))
            {
                continue;
            }

            shown_count++;
        }

        int pos = snprintf(out, sizeof(out), "COUNT=%d\n", shown_count);

        for(int i = 0; i < g_cached_results.count && 
                       i < MAX_SCAN_RESULTS &&
                       pos < (int)sizeof(out) - 128;
                       i++)
        {
            const char *raw_ssid = g_cached_results.entries[i].ssid;
            const char *disp_ssid = raw_ssid[0] ? raw_ssid : "<hidden>";

            if(!include_hidden && is_hidden_ssid(disp_ssid))
            {
                continue;
            }

            int is_sec = !!(g_cached_results.entries[i].capability & WLAN_CAPABILITY_PRIV);

            pos += snprintf(out + pos, sizeof(out) - (size_t)pos,
                            "%d|%02X:%02X:%02X:%02X:%02X:%02X|%u|%d|%s|%s\n",
                            i,      // use i so CONNECT indexes properly into the cache
                            g_cached_results.entries[i].bssid[0],
                            g_cached_results.entries[i].bssid[1],
                            g_cached_results.entries[i].bssid[2],
                            g_cached_results.entries[i].bssid[3],
                            g_cached_results.entries[i].bssid[4],
                            g_cached_results.entries[i].bssid[5],
                            g_cached_results.entries[i].freq,
                            g_cached_results.entries[i].signal_dbm,
                            is_sec ? "WPA2" : "OPEN",
                            disp_ssid);
        }

        pos += snprintf(out + pos, sizeof(out) - (size_t)pos, "END\n");
        write(client_fd, out, (size_t)pos);
    }
    else if(strncmp(cmd_buf, "CONNECT ", 8) == 0)
    {
        int idx = -1;
        char pass[64] = { 0, };

        sscanf(cmd_buf + 8, "%d %63s", &idx, pass);

        // refresh scan results if cache is empty
        if(g_cached_results.count <= 0)
        {
            poll_scan_results_once(wlan_fd);
        }

        if(idx < 0 || idx >= g_cached_results.count)
        {
            write(client_fd, "ERROR=INVALID_INDEX\n", 20);
            return;
        }

        // disconnect any prior session
        ioctl(wlan_fd, WLAN_IOCTL_DISCONNECT, 0);

        g_target_bss = g_cached_results.entries[idx];

        int encrypted = !!(g_target_bss.capability & WLAN_CAPABILITY_PRIV);

        if(encrypted)
        {
            if(strlen(pass) < 8)
            {
                g_state = STATE_ERROR;
                strcpy(g_last_error, "PASSWORD_TOO_SHORT");
                write(client_fd, "ERROR=PASSWORD_TOO_SHORT\n", 25);
                return;
            }

            derive_pmk(pass, g_target_bss.ssid, g_pmk);

            for(int i = 0; i < 32; i++)
            {
                g_snonce[i] = (uint8_t)(rand() & 0xFF);
            }
        }

        struct wlan_connect_param_t conn;

        memset(&conn, 0, sizeof(conn));
        memcpy(conn.bssid, g_target_bss.bssid, 6);
        strncpy(conn.ssid, g_target_bss.ssid, 32);
        conn.ssid[32] = '\0';
        conn.ssid_len = strlen(g_target_bss.ssid);
        conn.freq = g_target_bss.freq;
        conn.encrypted = encrypted;

        g_msg1_retries = 0;
        g_connect_start = time(NULL);

        strcpy(g_last_error, "NONE");

        if(ioctl(wlan_fd, WLAN_IOCTL_CONNECT, &conn) < 0)
        {
            g_state = STATE_ERROR;
            strcpy(g_last_error, "CONNECT_IOCTL_FAILED");
            write(client_fd, "ERROR=CONNECT_IOCTL_FAILED\n", 27);
            return;
        }

        if(!encrypted)
        {
            g_state = STATE_CONNECTED;
            ioctl(wlan_fd, WLAN_IOCTL_DHCP_REQUEST, 0);
        }
        else
        {
            g_state = STATE_CONNECTING;
        }

        write(client_fd, "OK\n", 3);
    }
    else if(strcmp(cmd_buf, "DISCONNECT") == 0)
    {
        ioctl(wlan_fd, WLAN_IOCTL_DISCONNECT, 0);
        g_state = STATE_DISCONNECTED;
        strcpy(g_last_error, "NONE");
        write(client_fd, "OK\n", 3);
    }
    else
    {
        write(client_fd, "ERROR=UNKNOWN_COMMAND\n", 22);
    }
}


/**********************************************************
 * Handle EAPOL packets from the router
 **********************************************************/

static void handle_eapol_packet(int wlan_fd, const uint8_t *rx_buf, ssize_t n)
{
    if(n < (ssize_t)sizeof(struct eapol_key_frame))
    {
        return;
    }

    const struct eapol_key_frame *rx = (const struct eapol_key_frame *)rx_buf;

    if(ntohs(rx->ethertype) != EAPOL_ETHERTYPE || rx->type != 3)
    {
        return;
    }

    uint16_t key_info = read_be16((const uint8_t *)&rx->key_info);
    int is_pairwise   = !!(key_info & (1 << 3));
    int has_ack       = !!(key_info & (1 << 7));
    int has_mic       = !!(key_info & (1 << 8));

    if(has_ack && !has_mic)
    {
        /* === EAPOL MESSAGE 1/4 === */
        g_msg1_retries++;

        if(g_msg1_retries > 3)
        {
            // router rejected our Message 2/4 MIC multiple times -> wrong password
            ioctl(wlan_fd, WLAN_IOCTL_DISCONNECT, 0);
            g_state = STATE_ERROR;
            strcpy(g_last_error, "WRONG_PASSWORD");
            return;
        }

        derive_ptk(g_pmk, g_mac.mac_bytes, g_target_bss.bssid, g_snonce, rx->key_nonce, g_ptk);

        uint8_t tx_buf[512];
        struct eapol_key_frame *tx = (struct eapol_key_frame *)tx_buf;

        memset(tx_buf, 0, sizeof(tx_buf));

        memcpy(tx->dst_mac, g_target_bss.bssid, 6);
        memcpy(tx->src_mac, g_mac.mac_bytes, 6);
        tx->ethertype = htons(EAPOL_ETHERTYPE);
        tx->version = rx->version ? rx->version : 1;
        tx->type = 3;       /* EAPOL-Key */

        uint16_t total_body = 95 + sizeof(g_wpa2_rsn_ie);

        write_be16((uint8_t *)&tx->body_len, total_body);
        tx->descriptor_type = 2;    /* RSN */
        write_be16((uint8_t *)&tx->key_info, (key_info & 0x0007) | 0x0108);
        write_be16((uint8_t *)&tx->key_length, 0);
        memcpy(tx->replay_counter, rx->replay_counter, 8);
        memcpy(tx->key_nonce, g_snonce, 32);
        write_be16((uint8_t *)&tx->key_data_len, sizeof(g_wpa2_rsn_ie));
        memcpy(tx->key_data, g_wpa2_rsn_ie, sizeof(g_wpa2_rsn_ie));

        compute_eapol_mic(g_ptk, &tx->version, 4 + total_body, tx->key_mic);

        write(wlan_fd, tx_buf, 14 + 4 + total_body);
    }
    else if(has_ack && has_mic)
    {
        /* === EAPOL MESSAGE 3/4 OR GROUP KEY MESSAGE 1/2 === */
        uint8_t tx_buf[512];
        struct eapol_key_frame *tx = (struct eapol_key_frame *)tx_buf;
        memset(tx_buf, 0, sizeof(tx_buf));

        memcpy(tx->dst_mac, g_target_bss.bssid, 6);
        memcpy(tx->src_mac, g_mac.mac_bytes, 6);
        tx->ethertype = htons(EAPOL_ETHERTYPE);
        tx->version = rx->version ? rx->version : 1;
        tx->type = 3;       /* EAPOL-Key */

        uint16_t total_body = 95;

        write_be16((uint8_t *)&tx->body_len, total_body);
        tx->descriptor_type = 2;    /* RSN (WPA2) */

        // Pairwise(0x8) | MIC(0x100) | Secure(0x200) + negotiated version bits
        uint16_t resp_info = (key_info & 0x0007) | (is_pairwise ? 0x0308 : 0x0300);
        write_be16((uint8_t *)&tx->key_info, resp_info);

        // IEEE 802.11i requires Key Length = 0 in Message 4/4
        write_be16((uint8_t *)&tx->key_length, 0);

        // echo the replay counter from Message 3/4
        memcpy(tx->replay_counter, rx->replay_counter, 8);

        // compute MIC over the 99-byte EAPOL payload (4-byte header + 95-byte body)
        compute_eapol_mic(g_ptk, &tx->version, 4 + total_body, tx->key_mic);

        write(wlan_fd, tx_buf, 14 + 4 + total_body);

        // sleep so Message 4/4 is queued in TX DMA before PTK encrypts outbound frames
        usleep(20000);

        // install PTK on initial Message 3/4
        if(is_pairwise && g_state != STATE_CONNECTED)
        {
            struct wlan_key_param_t kparam;
            memset(&kparam, 0, sizeof(kparam));
            kparam.key_idx = 0;
            memcpy(kparam.bssid, g_target_bss.bssid, 6);
            memcpy(kparam.key_bytes, g_ptk + 32, 16);
            kparam.key_len = 16;    /* AES-128 CCMP uses a 16-byte Temporal Key */
            kparam.pairwise = 1;

            if(ioctl(wlan_fd, WLAN_IOCTL_SET_KEY, &kparam) != 0)
            {
                g_state = STATE_ERROR;
                strcpy(g_last_error, "PTK_INSTALL_FAILED");
                return;
            }
        }

        // unwrap & install GTK (for both Msg 3/4 and Group Key rotations)
        uint16_t kd_len = read_be16((const uint8_t *)&rx->key_data_len);

        if(kd_len >= 24 && kd_len <= 256)
        {
            uint8_t unwrapped[256];
            int ulen = aes_key_unwrap(g_ptk + 16, rx->key_data, kd_len, unwrapped);

            if(ulen > 0)
            {
                uint8_t gtk[32];
                int gtk_idx = 1;
                int gtk_len = extract_gtk_from_keydata(unwrapped, (size_t)ulen, gtk, &gtk_idx);

                if(gtk_len > 0)
                {
                    struct wlan_key_param_t gtk_param;
                    memset(&gtk_param, 0, sizeof(gtk_param));
                    gtk_param.key_idx = gtk_idx;
                    memcpy(gtk_param.bssid, g_target_bss.bssid, 6);
                    memcpy(gtk_param.key_bytes, gtk, (size_t)gtk_len);
                    gtk_param.key_len = (uint32_t)gtk_len;
                    gtk_param.pairwise = 0; /* Group Key (Broadcast/Multicast) */

                    ioctl(wlan_fd, WLAN_IOCTL_SET_KEY, &gtk_param);
                }
            }
        }

        if(is_pairwise && g_state != STATE_CONNECTED)
        {
            g_state = STATE_CONNECTED;
            strcpy(g_last_error, "NONE");
            ioctl(wlan_fd, WLAN_IOCTL_DHCP_REQUEST, 0);
        }
    }
}


/**********************************************************
 * Main server loop
 **********************************************************/

int run_daemon(int daemonize)
{
    int server_sock = create_unix_server();

    if(server_sock == -EEXIST)
    {
        fprintf(stderr, "Error: wlan-ctrl server is already running on %s\n", WLAN_SOCK_PATH);
        return 1;
    }

    if(server_sock < 0)
    {
        errno = -server_sock;
        perror("Failed to create UNIX socket " WLAN_SOCK_PATH);
        return 1;
    }

    int wlan_fd = open(WIFI_DEV_PATH, O_RDWR);

    if(wlan_fd < 0)
    {
        perror("Unable to open " WIFI_DEV_PATH);
        close(server_sock);
        unlink(WLAN_SOCK_PATH);
        return 1;
    }

    srand((unsigned int)time(NULL) ^ (unsigned int)getpid());
    memset(&g_mac, 0, sizeof(g_mac));
    ioctl(wlan_fd, WLAN_IOCTL_GET_MAC, &g_mac);

    if(daemonize)
    {
        // fork to the background
        pid_t pid = fork();

        if(pid < 0)
        {
            perror("fork");
            return 1;
        }

        if(pid > 0)
        {
            printf("[WLAN] Background daemon started (PID %d) on %s\n", pid, WLAN_SOCK_PATH);
            return 0;
        }
    }

    uint8_t rx_buf[2048];
    time_t last_poll = 0;

    // infinite server loop
    while(1)
    {
        // 1 - process any incoming EAPOL frames
        ssize_t n = read(wlan_fd, rx_buf, sizeof(rx_buf));

        if(n >= (ssize_t)sizeof(struct eapol_key_frame))
        {
            handle_eapol_packet(wlan_fd, rx_buf, n);
        }

        time_t now = time(NULL);

        // 2 - detect wrong password / handshake timeout
        if(g_state == STATE_CONNECTING && (now - g_connect_start) >= 10)
        {
            ioctl(wlan_fd, WLAN_IOCTL_DISCONNECT, 0);
            g_state = STATE_ERROR;
            strcpy(g_last_error, "AUTH_TIMEOUT_OR_WRONG_PASSWORD");
        }

        // 3 - poll kernel scan & link status every 1 second
        if(now != last_poll)
        {
            last_poll = now;

            if(g_state == STATE_SCANNING)
            {
                poll_scan_results_once(wlan_fd);
            }
            else if(g_state == STATE_CONNECTED)
            {
                struct wlan_link_info_t linfo;
                memset(&linfo, 0, sizeof(linfo));

                if(ioctl(wlan_fd, WLAN_IOCTL_GET_LINK_INFO, &linfo) == 0 && !linfo.connected)
                {
                    g_state = STATE_DISCONNECTED;
                    strcpy(g_last_error, "DISCONNECTED_BY_AP");
                }
            }
        }

        // 4 - accept & serve desktop widget or CLI client commands
        int client_fd = accept(server_sock, NULL, NULL);

        if(client_fd >= 0)
        {
            handle_client_command(wlan_fd, client_fd);
            close(client_fd);
        }

        usleep(10000);
    }

    close(server_sock);
    close(wlan_fd);
    return 0;
}

