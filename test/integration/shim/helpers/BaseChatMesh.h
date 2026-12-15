#pragma once
// Host stand-in for the parts of MeshCore (1.10.0+sha.81dbae5) that store.cpp/store.h name (test/integration only).
// Only the pre-v0.3 migration functions use them; their values are MeshCore's where store.cpp depends on them.
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define PUB_KEY_SIZE   32    // MeshCore.h
#define MAX_PATH_SIZE  64    // MeshCore.h
#define MAX_TEXT_LEN   160   // BaseChatMesh.h (store.h asserts MSG_TEXT_LEN == MAX_TEXT_LEN)
#define ADV_TYPE_CHAT      1   // AdvertDataHelpers.h
#define ADV_TYPE_REPEATER  2

namespace mesh {
struct Identity {
  uint8_t pub_key[PUB_KEY_SIZE];
  Identity() = default;
  explicit Identity(const uint8_t* key) { memcpy(pub_key, key, PUB_KEY_SIZE); }
};
}

struct ContactInfo {
  mesh::Identity id;
  char name[32];
  uint8_t type, flags;
  int8_t out_path_len;
  uint8_t out_path[MAX_PATH_SIZE];
  uint32_t last_advert_timestamp, lastmod;
  int32_t gps_lat, gps_lon;
};
struct GroupChannel { uint8_t hash[1]; uint8_t secret[32]; };
struct ChannelDetails { GroupChannel channel; char name[32]; };

struct BaseChatMesh {
  bool addContact(const ContactInfo&) { return true; }
  bool setChannel(int, const ChannelDetails&) { return true; }
};

struct StrHelper {
  static void strncpy(char* dst, const char* src, size_t size) {
    size_t i = 0;
    for (; i + 1 < size && src[i]; i++) dst[i] = src[i];
    dst[i] = 0;
  }
};
