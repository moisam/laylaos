/* 
 *    Programmed By: Mohammed Isam [mohammed_isam1984@yahoo.com]
 *    Copyright 2026 (c)
 * 
 *    file: wlan-ctrl.c
 *    This file is part of LaylaOS.
 *
 *    LaylaOS is free software: you can redistribute it and/or modify
 *    it under the terms of the GNU General Public License as published by
 *    the Free Software Foundation, either version 3 of the License, or
 *    (at your option) any later version.
 *
 *    LaylaOS is distributed in the hope that it will be useful,
 *    but WITHOUT ANY WARRANTY; without even the implied warranty of
 *    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *    GNU General Public License for more details.
 *
 *    You should have received a copy of the GNU General Public License
 *    along with LaylaOS.  If not, see <http://www.gnu.org/licenses/>.
 */    

/**
 *  \file wlan-ctrl.c
 *
 *  A utility program to connect and configure wireless networks.
 *
 * Usage:
 *
 * - Start background service (at boot): wlan-ctrl --daemon
 * - Query status: wlan-ctrl status
 * - Scan & list networks: wlan-ctrl scan
 * - Connect to a network: wlan-ctrl connect "NETWORK-NAME" "PASSWORD" (or "NONE" for open networks)
 * - Disconnect: wlan-ctrl disconnect
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <time.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/ioctl.h>
#include <arpa/inet.h>
#include <netinet/in.h>

#include <kernel/net/wlan/wlan.h>

const char *ver = "1.0";

#define WLAN_SOCK_PATH              "/var/run/wlan.sock"

extern int run_daemon(int daemonize);


static int run_cli_client(const char *cmd_line)
{
    int sfd = socket(AF_UNIX, SOCK_STREAM, 0);

    if(sfd < 0)
    {
        perror("socket");
        return 1;
    }

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, WLAN_SOCK_PATH, sizeof(addr.sun_path) - 1);

    if(connect(sfd, (struct sockaddr *)&addr, sizeof(addr)) < 0)
    {
        perror("Unable to connect to wlan-ctrl daemon");
        close(sfd);
        return 1;
    }

    write(sfd, cmd_line, strlen(cmd_line));
    write(sfd, "\n", 1);

    char buf[4096];
    ssize_t n;

    while((n = read(sfd, buf, sizeof(buf) - 1)) > 0)
    {
        buf[n] = '\0';
        printf("%s", buf);
    }

    close(sfd);
    return 0;
}


static void print_usage(void)
{
    printf("wlan-ctrl ver%s for LaylaOS\n\n", ver);
    printf("Usage:\n");
    printf("  wlan-ctrl daemon                 Start background Wi-Fi server\n");
    printf("  wlan-ctrl foreground             Start foreground Wi-Fi server\n");
    printf("  wlan-ctrl status                 Show current connection status\n");
    printf("  wlan-ctrl scan                   Trigger a Wi-Fi scan\n");
    printf("  wlan-ctrl results                List discovered Wi-Fi networks\n");
    printf("  wlan-ctrl connect index [pass]   Connect to network with the given index\n");
    printf("                                     and supply optional password\n");
    printf("  wlan-ctrl disconnect             Disconnect from current network\n\n");
    printf("All options can be preceded by -- to the same effect\n\n");
}


int main(int argc, char **argv)
{
    if(argc < 2 || argc > 4)
    {
        print_usage();
        return 1;
    }

    // options can be in either form: e.g. status or --status
    if(argv[1][0] == '-' && argv[1][1] == '-')
    {
        argv[1] = argv[1] + 2;
    }

    if(strcmp(argv[1], "help") == 0)
    {
        print_usage();
        return 0;
    }

    if(strcmp(argv[1], "version") == 0)
    {
        printf("ver %s\n", ver);
        return 0;
    }

    if(strcmp(argv[1], "daemon") == 0)
    {
        return run_daemon(1);
    }

    if(strcmp(argv[1], "foreground") == 0)
    {
        return run_daemon(0);
    }

    if(strcmp(argv[1], "status") == 0)
    {
        return run_cli_client("STATUS");
    }

    if(strcmp(argv[1], "scan") == 0)
    {
        return run_cli_client("SCAN");
    }

    if(strcmp(argv[1], "results") == 0)
    {
        if(argc >= 3 && strcmp(argv[2], "hidden") == 0)
        {
            return run_cli_client("RESULTS HIDDEN");
        }

        return run_cli_client("RESULTS");
    }

    if(strcmp(argv[1], "disconnect") == 0)
    {
        return run_cli_client("DISCONNECT");
    }

    if(strcmp(argv[1], "connect") == 0 && argc >= 3)
    {
        char cmd[160];
        snprintf(cmd, sizeof(cmd), "CONNECT %s %s", argv[2], (argc >= 4) ? argv[3] : "");
        return run_cli_client(cmd);
    }

    print_usage();
    return 1;
}

