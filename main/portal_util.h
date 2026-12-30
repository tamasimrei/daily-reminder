// Text and packet helpers for the setup page. Plain C, no ESP-IDF calls, so they
// can be compiled and tested on a computer.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Finds `name` in a URL-encoded form body and decodes it into `out`, NUL-terminated.
// False if it's missing, malformed, contains a NUL, or doesn't fit.
bool form_value(const char *body, const char *name, char *out, size_t out_size);

// Writes `text` as the inside of a JSON string. False if it doesn't fit.
bool json_escape(const char *text, char *out, size_t out_size);

// Turns the DNS query in `packet` into a reply that points every name at `ip`
// (4 bytes in network order). Returns the reply length, or 0 to ignore the packet.
size_t dns_reply(uint8_t *packet, size_t len, size_t capacity, const uint8_t ip[4]);
