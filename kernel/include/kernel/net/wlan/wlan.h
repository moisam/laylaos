/* 
 *    Programmed By: Mohammed Isam [mohammed_isam1984@yahoo.com]
 *    Copyright 2026 (c)
 * 
 *    file: wlan.h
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
 *  \file wlan.h
 *
 *  Functions and macros for handling WiFi packets.
 */

#ifndef NET_WIFI_H
#define NET_WIFI_H

#define MAX_SCAN_RESULTS             64

// ioctl() commands with args
#define WLAN_IOCTL_GET_MAC           0x1001
#define WLAN_IOCTL_GET_SCAN_RESULTS  0x1002
#define WLAN_IOCTL_CONNECT           0x1003
#define WLAN_IOCTL_SET_KEY           0x1004
#define WLAN_IOCTL_GET_STATUS        0x1005
#define WLAN_IOCTL_GET_LINK_INFO     0x1006

// ioctl() commands without args
#define WLAN_IOCTL_SCAN              0x1010
#define WLAN_IOCTL_DHCP_REQUEST      0x1011
#define WLAN_IOCTL_DISCONNECT        0x1012


/*
 * Argument to ioctl(WLAN_IOCTL_GET_MAC)
 */
struct wlan_mac_param_t
{
    uint8_t mac_bytes[6];
};

/*
 * Used by struct wlan_scan_results_t below
 */
struct wlan_bss_info_t
{
    uint8_t  bssid[6];
    char     ssid[33];
    uint32_t freq;
    int32_t  signal_dbm;
    uint16_t capability;
};

/*
 * Argument to ioctl(WLAN_IOCTL_GET_SCAN_RESULTS)
 */
struct wlan_scan_results_t
{
    int32_t count;
    int32_t scan_done;
    struct wlan_bss_info_t entries[MAX_SCAN_RESULTS];
};

/*
 * Argument to ioctl(WLAN_IOCTL_CONNECT)
 */
struct wlan_connect_param_t
{
    uint8_t  bssid[6];
    char     ssid[33];
    uint32_t ssid_len;
    uint32_t freq;
    int32_t  encrypted;   /* 1 = WPA2-PSK, 0 = Open */
};

/*
 * Argument to ioctl(WLAN_IOCTL_SET_KEY)
 */
struct wlan_key_param_t
{
    int32_t  key_idx;
    uint8_t  bssid[6];
    uint8_t  key_bytes[32];
    uint32_t key_len;
    uint8_t  pairwise;    /* 1 = PTK (Unicast), 0 = GTK (Broadcast/Multicast) */
};

/*
 * Argument to ioctl(WLAN_IOCTL_GET_STATUS)
 */
struct wlan_status_t
{
    int32_t ready;          /* 1 = ready to scan/connect, 0 = still initializing */
    int32_t netif_up;       /* netif_running(dev) */
    int32_t sdata_running;  /* ieee80211_sdata_running(sdata) */
    int32_t local_started;  /* local->started */
    int32_t scanning;       /* local->scanning || rdev->scan_req != NULL */
};

/*
 * Argument to ioctl(WLAN_IOCTL_GET_LINK_INFO)
 */
struct wlan_link_info_t
{
    int32_t  connected;
    char     ssid[33];
    uint8_t  bssid[6];
    uint32_t freq;
    int32_t  signal_dbm;
};

#endif      /* NET_WIFI_H */
