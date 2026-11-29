/* 
 *    Programmed By: Mohammed Isam [mohammed_isam1984@yahoo.com]
 *    Copyright 2026 (c)
 * 
 *    file: ifconfig.c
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
 *  \file ifconfig.c
 *
 *  A utility program to list and print information about network interfaces.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <net/if.h>
#include <netinet/in.h>
#include <arpa/inet.h>

#include <kernel/net/wlan/wlan.h>

const char *ver = "1.0";


static void print_wifi_details(const char *name)
{
    char buf[32];

    sprintf(buf, "/dev/%s", name);

    int wfd = open(buf, O_RDONLY);

    if(wfd < 0)
    {
        printf("          <Device unavailable>\n");
        return;
    }

    struct wlan_link_info_t winfo;

    memset(&winfo, 0, sizeof(winfo));

    if(ioctl(wfd, WLAN_IOCTL_GET_LINK_INFO, &winfo) == 0)
    {
        if(winfo.connected)
        {
            printf("          IEEE 802.11  ESSID: \"%s\"  Frequency: %u MHz\n",
                   winfo.ssid, winfo.freq);
            printf("          Access Point: %02X:%02X:%02X:%02X:%02X:%02X  Signal: %d dBm\n",
                   winfo.bssid[0], winfo.bssid[1], winfo.bssid[2],
                   winfo.bssid[3], winfo.bssid[4], winfo.bssid[5],
                   winfo.signal_dbm);
        }
        else
        {
            printf("          IEEE 802.11  ESSID: off/any (Not Associated)\n");
        }
    }
    else
    {
        printf("          <Information unavailable>\n");
    }

    close(wfd);
}


int main(int argc, char **argv)
{
    int sock = socket(AF_INET, SOCK_DGRAM, 0);

    if(sock < 0)
    {
        perror("Failed to create socket");
        exit(EXIT_FAILURE);
    }

    char buf[4096];
    struct ifconf ifc;
    ifc.ifc_len = sizeof(buf);
    ifc.ifc_buf = buf;

    if(ioctl(sock, SIOCGIFCONF, &ifc) < 0)
    {
        perror("Failed to get interface info");
        close(sock);
        exit(EXIT_FAILURE);
    }

    struct ifreq *ifr = ifc.ifc_req;
    int n_ifaces = ifc.ifc_len / sizeof(struct ifreq);

    //printf("Found %d interface(s)\n", n_ifaces);

    for(int i = 0; i < n_ifaces; i++)
    {
        const char *name = ifr[i].ifr_name;

        if(argc > 1 && strcmp(argv[1], name) != 0)
        {
            continue;
        }

        struct ifreq req;
        memset(&req, 0, sizeof(req));
        strncpy(req.ifr_name, name, IFNAMSIZ - 1);

        short flags = 0;
        int first = 1;

        if(ioctl(sock, SIOCGIFFLAGS, &req) == 0)
        {
            flags = req.ifr_flags;
        }

        printf("%-8s  flags=%d<", name, flags);

#define PRINT_COMMA()   if(!first) printf(",")

        if(flags & IFF_UP)
        {
            printf("UP");
            first = 0;
        }

        if(flags & IFF_LOOPBACK)
        {
            PRINT_COMMA();
            printf("LOOPBACK");
            first = 0;
        }

        if(flags & IFF_BROADCAST)
        {
            PRINT_COMMA();
            printf("BROADCAST");
            first = 0;
        }

        if(flags & IFF_RUNNING)
        {
            PRINT_COMMA();
            printf("RUNNING");
            first = 0;
        }

        printf(">");

#undef PRINT_COMMA

        if(ioctl(sock, SIOCGIFMTU, &req) == 0)
        {
            printf("  mtu %d", req.ifr_mtu);
        }

        printf("\n");

        if(ioctl(sock, SIOCGIFADDR, &req) == 0)
        {
            struct sockaddr_in *ip = (struct sockaddr_in *)&req.ifr_addr;
            printf("          inet %s", inet_ntoa(ip->sin_addr));

            if(ioctl(sock, SIOCGIFNETMASK, &req) == 0)
            {
                struct sockaddr_in *mask = (struct sockaddr_in *)&req.ifr_netmask;
                printf("  netmask %s", inet_ntoa(mask->sin_addr));
            }

            printf("\n");
        }

        if(ioctl(sock, SIOCGIFHWADDR, &req) == 0)
        {
            if(flags & IFF_LOOPBACK)
            {
                printf("          loop");
            }
            else
            {
                unsigned char *mac = (unsigned char *)req.ifr_hwaddr.sa_data;
                printf("          ether %02x:%02x:%02x:%02x:%02x:%02x",
                       mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
            }

            if(ioctl(sock, SIOCGIFTXQLEN, &req) == 0)
            {
                printf("  txqueuelen %d", req.ifr_qlen);
            }

            printf("  (%s)\n", (flags & IFF_LOOPBACK) ? "Local Loopback" : "Ethernet");
        }

        if(strncmp(name, "wlan", 4) == 0)
        {
            print_wifi_details(name);
        }

        printf("\n");
    }

    close(sock);

    return 0;
}

