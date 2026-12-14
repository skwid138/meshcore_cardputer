#include <string.h>
#include "reboot_save.h"

// MyMesh::handleCmdFrame: cmd_frame[0] == CMD_REBOOT && memcmp(&cmd_frame[1], "reboot", 6) == 0, with no length
// check, on the buffer this reads (MyMesh::checkSerialInterface passes it its cmd_frame).
bool rebootFrame(const uint8_t* frame, size_t len) {
  return len > 0 && frame[0] == APP_CMD_REBOOT && memcmp(&frame[1], "reboot", 6) == 0;
}

// MyMesh::handleCommand: strcmp(command, "reboot") == 0, right after the board's hook declines the command.
bool rebootCommand(const char* command) { return strcmp(command, "reboot") == 0; }
