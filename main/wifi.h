// Wi-Fi: joins the saved network, or runs the setup network and its web page.
#pragma once

#include <stdbool.h>
#include "nvs.h"

void wifi_begin(nvs_handle_t nvs);  // opens setup right away if no network is saved
void wifi_factory_reset(void);      // erases the saved network and opens setup
void wifi_poll(void);               // call from the main loop
bool wifi_setup_is_open(void);
bool wifi_is_connected(void);
