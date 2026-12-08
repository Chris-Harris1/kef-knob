// Copy this file to include/secrets.h and fill in your details.
// secrets.h is git-ignored.
#pragma once

#define WIFI_SSID     "your-network"
#define WIFI_PASSWORD "your-password"

// Finding the speaker. The knob searches a /24 subnet for it and remembers
// the address it finds, searching again if the speaker ever moves. With none
// of these set it searches its own subnet, which suits most home networks.
//
// The subnet to search (first three parts), if the speaker is on another one,
// e.g. a separate VLAN:
// #define KEF_SUBNET    "192.168.1"
//
// The speaker's name in KEF Connect, if there's more than one on the network:
// #define KEF_NAME      "Living Room"
//
// The speaker's IP address, tried before searching (its subnet is then the one
// searched). Find it in KEF Connect: Settings > (speaker) > About.
// #define KEF_HOST      "192.168.1.50"

// Optional password for firmware updates over Wi-Fi. If you set one, add
// `upload_flags = --auth=<the same password>` to [env:ota] in platformio.ini.
// #define OTA_PASSWORD  "choose-one"
