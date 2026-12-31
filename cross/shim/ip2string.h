#pragma once
#include <windows.h>
#include <in6addr.h>
#include <inaddr.h>
extern "C" {
PSTR NTAPI RtlIpv6AddressToStringA(const struct in6_addr*, PSTR);
PWSTR NTAPI RtlIpv6AddressToStringW(const struct in6_addr*, PWSTR);
PSTR NTAPI RtlIpv4AddressToStringA(const struct in_addr*, PSTR);
PWSTR NTAPI RtlIpv4AddressToStringW(const struct in_addr*, PWSTR);
}
#ifdef UNICODE
#define RtlIpv6AddressToString RtlIpv6AddressToStringW
#define RtlIpv4AddressToString RtlIpv4AddressToStringW
#endif
extern "C" { LONG NTAPI RtlIpv6StringToAddressA(PCSTR, PCSTR*, struct in6_addr*); }
