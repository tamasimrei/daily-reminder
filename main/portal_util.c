#include "portal_util.h"

#include <stdio.h>
#include <string.h>

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool form_value(const char *body, const char *name, char *out, size_t out_size)
{
    size_t name_len = strlen(name);
    const char *p = body;
    while (strncmp(p, name, name_len) != 0 || p[name_len] != '=') {
        p = strchr(p, '&');
        if (!p) return false;
        p++;
    }
    p += name_len + 1;

    size_t n = 0;
    while (*p && *p != '&') {
        char c = *p++;
        if (c == '+') {
            c = ' ';
        } else if (c == '%') {
            int high = hex_digit(p[0]);
            int low = high < 0 ? -1 : hex_digit(p[1]);
            if (low < 0) return false;
            c = (char)(high << 4 | low);
            if (c == '\0') return false;
            p += 2;
        }
        if (n + 1 >= out_size) return false;
        out[n++] = c;
    }
    out[n] = '\0';
    return true;
}

bool json_escape(const char *text, char *out, size_t out_size)
{
    size_t n = 0;
    for (; *text; text++) {
        unsigned char c = (unsigned char)*text;
        char piece[8];
        if (c == '"' || c == '\\') snprintf(piece, sizeof piece, "\\%c", c);
        else if (c < 0x20)         snprintf(piece, sizeof piece, "\\u%04x", c);
        else                       snprintf(piece, sizeof piece, "%c", c);
        size_t len = strlen(piece);
        if (n + len >= out_size) return false;
        memcpy(out + n, piece, len);
        n += len;
    }
    if (n >= out_size) return false;
    out[n] = '\0';
    return true;
}

size_t dns_reply(uint8_t *packet, size_t len, size_t capacity, const uint8_t ip[4])
{
    if (len < 12) return 0;
    bool is_query = (packet[2] & 0xF8) == 0;            // a query, standard opcode
    bool one_question = packet[4] == 0 && packet[5] == 1;
    if (!is_query || !one_question) return 0;

    size_t p = 12;                                      // skip over the name
    while (p < len && packet[p] != 0) {
        if (packet[p] > 63) return 0;                   // compressed or invalid
        p += packet[p] + 1u;
    }
    if (p + 5 > len) return 0;                          // end of name, type, class
    bool type_a = packet[p + 1] == 0 && packet[p + 2] == 1;
    p += 5;

    packet[2] |= 0x84;                                  // reply, authoritative
    packet[3] = 0;                                      // no error
    memset(packet + 6, 0, 6);                           // drop any extra records
    if (!type_a) return p;                              // e.g. IPv6: the name exists, no address

    const uint8_t answer[] = {
        0xC0, 12, 0, 1, 0, 1,                           // same name, type A, internet
        0, 0, 0, 0, 0, 4,                               // don't cache, 4 bytes follow
        ip[0], ip[1], ip[2], ip[3],
    };
    if (p + sizeof answer > capacity) return 0;
    memcpy(packet + p, answer, sizeof answer);
    packet[7] = 1;
    return p + sizeof answer;
}
