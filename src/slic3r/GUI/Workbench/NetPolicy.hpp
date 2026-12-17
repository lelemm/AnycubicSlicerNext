#pragma once
// Network policy of the Workbench bridge.
//
// Test switch: environment variable ACNEXT_NET_LOOPBACK=1 confines everything the bridge does on the network
// (SSDP discovery, MQTT connections to printers and to the cloud, LAN pairing requests, cloud REST forwarding)
// to the loopback interface. Any other destination is refused and logged. Every development and test run uses it.
//
// ACNEXT_SSDP_PORT (loopback mode only): UDP port of the mock SSDP responder on 127.0.0.1 (default 19000).
// ACNEXT_CLOUD_BASE / ACNEXT_CLOUD_MQTT (loopback mode only): mock cloud REST base and mock cloud broker.

#include <string>

namespace Slic3r { namespace GUI { namespace Workbench {

// True when ACNEXT_NET_LOOPBACK is set to a non-empty value other than "0".
bool loopback_only();

// True if the bridge may open a connection to `host` (a literal address or a host name).
// In loopback mode only 127.0.0.0/8, ::1 and "localhost" pass. Otherwise every host passes.
bool host_allowed(const std::string &host);

// True for addresses a LAN printer can have: RFC 1918, link-local (169.254/16); loopback in loopback mode only.
bool is_lan_printer_address(const std::string &host);

// Value of an environment variable, or `def` when unset/empty.
std::string env_or(const char *name, const std::string &def);

}}} // namespace Slic3r::GUI::Workbench
