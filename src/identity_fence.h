#pragma once
// MeshCore's DataStore gets its own handle on the mounted data volume, so that while the node's identity must not
// change, MeshCore can't write it (data_guard.h fenceRefuses()): IdentityStore::save() then fails before its open
// with "w" truncates the file, instead of replacing the identity. Everything else passes straight through. The app's
// own files keep using SPIFFS directly. Arduino-only: the decision itself is host-tested in data_guard.

#include <SPIFFS.h>
#include <vfs_api.h>
#include "data_guard.h"

class IdentityFenceImpl : public VFSImpl {
public:
  bool writable = false;

  FileImplPtr open(const char* path, const char* mode, const bool create) override {
    if (fenceRefuses(writable, path, mode)) return FileImplPtr();
    return VFSImpl::open(path, mode, create);
  }
  bool exists(const char* path) override {   // as SPIFFS's own: on SPIFFS a missing path opens as a directory
    fs::File f(VFSImpl::open(path, "r", false));
    return f && !f.isDirectory();
  }
  bool remove(const char* path) override {
    return !fenceRefuses(writable, path, nullptr) && VFSImpl::remove(path);
  }
  bool rename(const char* from, const char* to) override {
    return !fenceRefuses(writable, from, nullptr) && !fenceRefuses(writable, to, nullptr) && VFSImpl::rename(from, to);
  }
};

// A SPIFFSFS, because DataStore::formatFileSystem() (the phone app's factory reset) casts to one and formats the
// partition through it.
class FencedVolume : public fs::SPIFFSFS {
  IdentityFenceImpl* fence;

public:
  FencedVolume() : fence(new IdentityFenceImpl()) { _impl = FSImplPtr(fence); }

  // Once SPIFFS has mounted the volume: share that mount. begin() finds it mounted and only records the partition
  // label, which format() uses; the mount point is set here because begin() returns before setting it.
  void attach(const char* label) {
    begin(false, "/spiffs", 10, label);
    _impl->mountpoint("/spiffs");
  }
  void identityWritable(bool on) { fence->writable = on; }
};
