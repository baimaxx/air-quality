#pragma once

#include <esp_netif.h>

// Windows 移动热点(ICS)的 DHCP 不下发 DNS，lwIP 会直接拒绝解析（ERR_VAL）。
// 连上 WiFi 后如果系统里没有 DNS，补公共解析器；路由器正常下发 DNS 时不动作。
// 注意：解析流量要穿过 ICS NAT，首次查询可能被丢，mqtt 组件自带 5 秒退避重试兜底。
inline void ensure_dns_fallback() {
  esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
  if (netif == nullptr) {
    return;
  }
  esp_netif_dns_info_t dns{};
  bool have_dns = esp_netif_get_dns_info(netif, ESP_NETIF_DNS_MAIN, &dns) == ESP_OK &&
                  dns.ip.type == ESP_IPADDR_TYPE_V4 && dns.ip.u_addr.ip4.addr != 0;
  if (have_dns) {
    return;
  }
  ESP_LOGW("dnsfix", "no DHCP DNS, fallback to public resolvers");
  dns.ip.type = ESP_IPADDR_TYPE_V4;
  dns.ip.u_addr.ip4.addr = ESP_IP4TOADDR(223, 5, 5, 5);
  esp_netif_set_dns_info(netif, ESP_NETIF_DNS_MAIN, &dns);
  dns.ip.u_addr.ip4.addr = ESP_IP4TOADDR(114, 114, 114, 114);
  esp_netif_set_dns_info(netif, ESP_NETIF_DNS_BACKUP, &dns);
}
