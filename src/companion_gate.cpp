#include "companion_gate.h"

const uint8_t RADIO_REFUSAL[2] = { 1, 4 };   // RESP_CODE_ERR, ERR_CODE_BAD_STATE

// Served without a radio: every one only reads or stores local data (checked against the engine's handlers).
static bool localCommand(uint8_t cmd, size_t len) {
  switch (cmd) {
    case 1:    // CMD_APP_START
    case 4:    // CMD_GET_CONTACTS
    case 5:    // CMD_GET_DEVICE_TIME
    case 6:    // CMD_SET_DEVICE_TIME
    case 8:    // CMD_SET_ADVERT_NAME
    case 9:    // CMD_ADD_UPDATE_CONTACT
    case 10:   // CMD_SYNC_NEXT_MESSAGE (messages that arrived earlier)
    case 11:   // CMD_SET_RADIO_PARAMS (stored; applied at the next boot with the Cap)
    case 12:   // CMD_SET_RADIO_TX_POWER (stored)
    case 13:   // CMD_RESET_PATH
    case 14:   // CMD_SET_ADVERT_LATLON
    case 15:   // CMD_REMOVE_CONTACT
    case 17:   // CMD_EXPORT_CONTACT (an advert written into the reply, not sent)
    case 18:   // CMD_IMPORT_CONTACT (processed as if received, never retransmitted)
    case 19:   // CMD_REBOOT
    case 20:   // CMD_GET_BATT_AND_STORAGE
    case 21:   // CMD_SET_TUNING_PARAMS
    case 22:   // CMD_DEVICE_QUERY
    case 23:   // CMD_EXPORT_PRIVATE_KEY
    case 24:   // CMD_IMPORT_PRIVATE_KEY
    case 28:   // CMD_HAS_CONNECTION
    case 29:   // CMD_LOGOUT (forgets the connection, sends nothing)
    case 30:   // CMD_GET_CONTACT_BY_KEY
    case 31:   // CMD_GET_CHANNEL
    case 32:   // CMD_SET_CHANNEL
    case 33:   // CMD_SIGN_START
    case 34:   // CMD_SIGN_DATA
    case 35:   // CMD_SIGN_FINISH
    case 37:   // CMD_SET_DEVICE_PIN
    case 38:   // CMD_SET_OTHER_PARAMS
    case 40:   // CMD_GET_CUSTOM_VARS
    case 41:   // CMD_SET_CUSTOM_VAR
    case 42:   // CMD_GET_ADVERT_PATH
    case 43:   // CMD_GET_TUNING_PARAMS
    case 51:   // CMD_FACTORY_RESET
    case 54:   // CMD_SET_FLOOD_SCOPE_KEY
    case 56:   // CMD_GET_STATS
    case 58:   // CMD_SET_AUTOADD_CONFIG
    case 59:   // CMD_GET_AUTOADD_CONFIG
    case 60:   // CMD_GET_ALLOWED_REPEAT_FREQ
    case 61:   // CMD_SET_PATH_HASH_MODE
    case 63:   // CMD_SET_DEFAULT_FLOOD_SCOPE
    case 64:   // CMD_GET_DEFAULT_FLOOD_SCOPE
    case 66:   // CMD_RUN_CLI_COMMAND (the engine's CLI has no command that transmits)
      return true;
    case 39:   // CMD_SEND_TELEMETRY_REQ: 4 bytes asks for our own telemetry; with a contact's key it transmits
      return len == 4;
    default:   // the sends (2, 3, 7, 16, 25, 26, 27, 36, 50, 52, 55, 57, 62, 65) and anything unknown
      return false;
  }
}

bool companionPass(bool radio_ready, const uint8_t* frame, size_t len) {
  return radio_ready || len == 0 || localCommand(frame[0], len);
}
