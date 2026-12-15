#include <helpers/TxtDataHelpers.h>
#include "chat_client.h"
#include "target.h"
#include "wardrive.h"


ChatClient client;

// sent_msgs.cpp reads the engine's send commands and replies, and keeps packet hashes and texts in their sizes: check
// them in MyMesh.cpp again before moving to another protocol version.
static_assert(FIRMWARE_VER_CODE == 14, "check the frames sent_msgs.h reads against the new MyMesh.cpp");
static_assert(MAX_FRAME_SIZE == APP_FRAME_MAX && TXT_TYPE_PLAIN == APP_TXT_PLAIN, "sent_msgs.h frames");
static_assert(MAX_HASH_SIZE == ECHO_HASH_LEN, "sent_msgs.h packet hash");

void onRadioRx(const uint8_t* raw, int len, float snr) { client.packetIn(raw, len, snr); }
void onRadioTx(const uint8_t* raw, int len) { client.packetOut(raw, len); }

// ---- node settings (shared with the phone app) ----

void ChatClient::applyRadio() {
  radio_driver.setParams(node().freq, node().bw, node().sf, node().cr);
  radio_driver.setTxPower(node().tx_power_dbm);
}

#define AUTO_ADD_OVERWRITE  0x01   // MyMesh's AUTO_ADD_* bits
#define AUTO_ADD_CHAT       0x02
#define AUTO_ADD_REPEATER   0x04

int ChatClient::addMode() {
  if ((node().manual_add_contacts & 1) == 0) return ADD_ALL;
  uint8_t types = node().autoadd_config & (AUTO_ADD_CHAT | AUTO_ADD_REPEATER);
  return types == AUTO_ADD_CHAT ? ADD_CHAT : types == 0 ? ADD_OFF : ADD_CHAT_RPT;
}

void ChatClient::setAddMode(int mode, bool overwrite) {
  node().manual_add_contacts = mode == ADD_ALL ? 0 : 1;
  node().autoadd_config = (mode == ADD_CHAT_RPT ? AUTO_ADD_CHAT | AUTO_ADD_REPEATER : mode == ADD_CHAT ? AUTO_ADD_CHAT : 0) |
                          (overwrite ? AUTO_ADD_OVERWRITE : 0);
  saveNode();
}

// ---- every packet in and out (radio hooks) ----

const char* const PKT_TYPES[16] = { "REQ", "RESP", "TXT", "ACK", "ADVERT", "GRP_TXT", "GRP_DATA", "ANON_REQ",
                                   "PATH", "TRACE", "MULTI", "CTRL", "?", "?", "?", "RAW" };

// The last hash in a flood packet's path is the repeater that transmitted it to us.
void ChatClient::noteRepeaterSnr(const uint8_t* hash, uint8_t len, float snr) {
  RptSnr* r = NULL;
  for (int i = 0; i < MAX_RPT_SNR && !r; i++) {
    if (rpt_snr[i].len == len && memcmp(rpt_snr[i].hash, hash, len) == 0) r = &rpt_snr[i];
  }
  if (!r) r = &rpt_snr[rpt_snr_next++ % MAX_RPT_SNR];
  memcpy(r->hash, hash, len);
  r->len = len;
  r->snr4 = (int8_t)(snr * 4);
  r->at = now();
}

bool ChatClient::repeaterSnr(const uint8_t* pub_key, int8_t& snr4, uint32_t& at) {
  for (int i = 0; i < MAX_RPT_SNR; i++) {   // a 1-byte hash can match more than one repeater: best effort
    if (rpt_snr[i].len && memcmp(rpt_snr[i].hash, pub_key, rpt_snr[i].len) == 0) {
      snr4 = rpt_snr[i].snr4;
      at = rpt_snr[i].at;
      return true;
    }
  }
  return false;
}

void ChatClient::logPacket(mesh::Packet& pkt, int len, bool tx, float snr) {
  PktLog& e = pkt_log[pkt_total++ % PKT_LOG_SIZE];
  memset(&e, 0, sizeof(e));
  e.at = now();
  e.type = pkt.getPayloadType();
  e.tx = tx;
  e.flood = pkt.isRouteFlood();
  e.hops = pkt.getPathHashCount();
  e.hash_size = pkt.getPathHashSize();
  e.len = len;
  if (!tx) {
    e.snr4 = constrain((int)(snr * 4), -128, 127);
    e.rssi = constrain((int)radio_driver.getLastRSSI(), -128, 0);
  }
  memcpy(e.path, pkt.path, min(e.hops * e.hash_size, PKT_LOG_PATH));
  memcpy(e.key, pkt.payload, min((int)pkt.payload_len, 4));
  uint8_t hash[MAX_HASH_SIZE];
  pkt.calculatePacketHash(hash);
  memcpy(e.hash, hash, 4);
}

const PktLog* ChatClient::pktBySeq(uint32_t seq) const {
  if (seq >= pkt_total || pkt_total - seq > PKT_LOG_SIZE) return NULL;
  return &pkt_log[seq % PKT_LOG_SIZE];
}

RadioStats ChatClient::stats() {
  const RadioStats& b = stats_base;
  RadioStats s;
  s.rx = radio_driver.getPacketsRecv() - b.rx;
  s.rx_err = radio_driver.getPacketsRecvErrors() - b.rx_err;
  s.tx = radio_driver.getPacketsSent() - b.tx;
  s.rx_flood = the_mesh.getNumRecvFlood() - b.rx_flood;
  s.rx_direct = the_mesh.getNumRecvDirect() - b.rx_direct;
  s.tx_flood = the_mesh.getNumSentFlood() - b.tx_flood;
  s.tx_direct = the_mesh.getNumSentDirect() - b.tx_direct;
  s.tx_air = the_mesh.getTotalAirTime() - b.tx_air;
  s.rx_air = the_mesh.getReceiveAirTime() - b.rx_air;
  s.at = millis() - b.at;   // time since the reset
  return s;
}

void ChatClient::resetStats() {   // the counters belong to MeshCore: remember them instead of clearing them
  memset(&stats_base, 0, sizeof(stats_base));
  stats_base = stats();
  stats_base.at = millis();
}

uint32_t ChatClient::txAirLastHour(uint32_t& window_ms) {
  uint32_t total = the_mesh.getTotalAirTime();
  if (air_min_count < 60) {   // less than an hour of samples: since boot
    window_ms = millis();
    return total;
  }
  window_ms = millis() - (air_min_at - 59 * 60000UL);
  return total - air_min[air_min_count % 60];   // the oldest sample
}

int ChatClient::repeatersHeard() {
  int n = 0;
  for (int i = 0; i < MAX_RPT_SNR; i++) n += rpt_snr[i].len != 0;
  return n;
}

void ChatClient::packetIn(const uint8_t* raw, int len, float snr) {
  mesh::Packet pkt;
  if (!pkt.readFrom(raw, len)) return;
  logPacket(pkt, len, false, snr);
  wdPacket(pkt, snr, radio_driver.getLastRSSI());
  int hops = pkt.getPathHashCount();
  if (pkt.isRouteFlood() && hops > 0) {
    uint8_t hs = pkt.getPathHashSize();
    noteRepeaterSnr(&pkt.path[(hops - 1) * hs], hs, snr);
  }
  if (pkt.getPayloadType() == PAYLOAD_TYPE_GRP_TXT && sent.echo == ECHO_COUNT) {   // a repeater re-sending ours?
    uint8_t hash[MAX_HASH_SIZE];
    pkt.calculatePacketHash(hash);   // excludes the path, so it's the same at every hop
    echoRx(sent, hash);
  }
  if (!Serial) return;   // USB not connected: don't spend time printing
  Serial.printf("RX %-8s %s hops %d len %d snr %.1f\n", PKT_TYPES[pkt.getPayloadType() & 0x0F],
                pkt.isRouteFlood() ? "flood " : "direct", hops, len, snr);
}

void ChatClient::packetOut(const uint8_t* raw, int len) {
  mesh::Packet pkt;
  if (!pkt.readFrom(raw, len)) return;
  // a channel packet of ours (one we forward as a repeater already has a path); its hash identifies its repeats
  if (pkt.getPayloadType() == PAYLOAD_TYPE_GRP_TXT && pkt.isRouteFlood() && pkt.getPathHashCount() == 0) {
    uint8_t hash[MAX_HASH_SIZE];
    pkt.calculatePacketHash(hash);
    echoTx(sent, hash);
  }
  logPacket(pkt, len, true, 0);
  if (!Serial) return;
  Serial.printf("TX %-8s %s hops %d len %d\n", PKT_TYPES[pkt.getPayloadType() & 0x0F],
                pkt.isRouteFlood() ? "flood " : "direct", pkt.getPathHashCount(), len);
}

void ChatClient::logStatus() {
  if (!Serial) return;
  const LazySave& save = msgsSaveState();   // completed of attempted log saves, and changes not yet on flash
  Serial.printf("rx %u tx %u rxerr %u | rssi %.0f nf %d | heap %u | msgs saved %u/%u unsaved %d%s\n",
                (unsigned)radio_driver.getPacketsRecv(), (unsigned)radio_driver.getPacketsSent(),
                (unsigned)radio_driver.getPacketsRecvErrors(), radio_driver.getCurrentRSSI(),
                radio_driver.getNoiseFloor(), (unsigned)ESP.getFreeHeap(), (unsigned)save.completed,
                (unsigned)save.attempts, save.unsaved ? 1 : 0, msgsFileFlags());
}

void ChatClient::loop() {
  checkDMRetries();
  ackExpire(sent, millis());   // so that no expected ACK outlives its lifetime, however long the uptime
  if (!the_mesh.hasPendingWork()) echoIdle(sent);   // nothing left to transmit (or dropped)
  testTick();
  if (air_min_count == 0 || millis() - air_min_at >= 60000) {   // TX airtime once a minute, for the last hour
    air_min_at = millis();
    air_min[air_min_count++ % 60] = the_mesh.getTotalAirTime();
  }
  // the phone app sets the clock directly: notice the jump
  int32_t offset = (int32_t)(now() - millis() / 1000);
  if (clock_offset && abs(offset - clock_offset) > 60 && now() > CLOCK_SANE_MIN) clock_src = CLOCK_APP;
  clock_offset = offset;
}

// ---- receive ----

void ChatClient::onDiscoveredContact(ContactInfo& contact, bool is_new, uint8_t path_len, const uint8_t* path) {
  bool added = the_mesh.lookupContactByPubKey(contact.id.pub_key, PUB_KEY_SIZE) != NULL;
  if (Serial) Serial.printf("advert: %s type %d new %d added %d\n", contact.name, contact.type, is_new, added);
  clockVote(contact.last_advert_timestamp, contact.id.pub_key[0]);
  if ((path_len & 63) == 0 && contact.type == ADV_TYPE_REPEATER) {   // zero-hop advert: heard it directly
    noteRepeaterSnr(contact.id.pub_key, 3, radio_driver.getLastSNR());
  }
  if (is_new && !added) {   // heard, but not added
    int i = 0;
    while (i < num_heard && !heard[i].id.matches(contact.id)) i++;
    if (i == num_heard) {
      if (num_heard == MAX_HEARD) i = 0; else num_heard++;
    }
    memmove(&heard[i], &heard[i + 1], (num_heard - 1 - i) * sizeof(ContactInfo));   // move to the end
    heard[num_heard - 1] = contact;
    heard[num_heard - 1].lastmod = now();
  }
}

void ChatClient::onControlDataRecv(const mesh::Packet* packet) {
  // CTL_TYPE_NODE_DISCOVER_RESP from a repeater: [type|node_type] [snr x4] [tag:4] [pub_key:32]
  if ((packet->payload[0] & 0xF0) != CTL_TYPE_NODE_DISCOVER_RESP || packet->payload_len < 6 + PUB_KEY_SIZE) return;
  if (!discovering() || memcmp(&packet->payload[2], &disc_tag, 4) != 0) return;
  const uint8_t* key = &packet->payload[6];
  for (int i = 0; i < num_discovered; i++) {
    if (memcmp(discovered[i].pub_key, key, PUB_KEY_SIZE) == 0) return;
  }
  if (num_discovered == MAX_DISCOVERED) return;
  Discovered& d = discovered[num_discovered++];
  memcpy(d.pub_key, key, PUB_KEY_SIZE);
  d.snr_out4 = (int8_t)packet->payload[1];
  d.snr_in4 = (int8_t)(packet->getSNR() * 4);
  d.at = now();
  noteRepeaterSnr(key, 3, packet->getSNR());   // heard it directly, just now
}

void ChatClient::setClock(uint32_t epoch, uint8_t src) {
  the_mesh.getRTCClock()->setCurrentTime(epoch);
  clock_src = src;
  clock_offset = (int32_t)(epoch - millis() / 1000);
}

// Until the GPS or the app sets the clock, learn it from timestamps heard on the mesh. A single node (often a
// repeater) can have a wrong clock, so only set it once timestamps from two different senders agree within 5 min.
void ChatClient::clockVote(uint32_t ts, uint8_t src) {
  if (clockSynced() || ts < CLOCK_SANE_MIN) return;
  int32_t offset = ts - millis() / 1000;
  for (int i = 0; i < num_votes && i < 4; i++) {
    if (vote_src[i] != src && abs(offset - clock_votes[i]) < 300) {
      setClock(ts, CLOCK_MESH);
      return;
    }
  }
  vote_src[num_votes % 4] = src;
  clock_votes[num_votes++ % 4] = offset;
}

void ChatClient::onMessageRecv(mesh::Packet* pkt, const ContactInfo& from, uint8_t txt_type,
                               uint32_t sender_timestamp, const char* text) {
  if (txt_type != TXT_TYPE_PLAIN) return;   // CLI replies, room server posts: the app shows those
  clockVote(sender_timestamp, from.id.pub_key[0]);
  uint8_t conv[CONV_ID_LEN];
  convOfContact(conv, from);
  for (int i = msgCount() - 1; i >= 0; i--) {   // a retry of a message we already have (it was ACKed again)
    Msg* d = msgAt(i);
    if (!d->out && d->sender_ts == sender_timestamp && memcmp(d->conv, conv, CONV_ID_LEN) == 0 &&
        strcmp(d->text, text) == 0) return;
  }
  Msg* m = msgAdd();
  memcpy(m->conv, conv, CONV_ID_LEN);
  m->ts = now();
  m->sender_ts = sender_timestamp;
  m->unread = 1;
  StrHelper::strncpy(m->text, text, sizeof(m->text));
}

void ChatClient::onChannelMessageRecv(mesh::Packet* pkt, ChannelDetails& channel, const char* text) {
  Msg* m = msgAdd();
  convOfChannel(m->conv, channel.channel);
  m->ts = m->sender_ts = now();   // the engine doesn't pass the sender's timestamp on
  m->unread = 1;
  StrHelper::strncpy(m->text, text, sizeof(m->text));
}

void ChatClient::onACKRecv(uint32_t ack_crc) {
  if (Serial) Serial.printf("ack %08x\n", (unsigned)ack_crc);
  ackRecv(sent, ack_crc, millis());   // ours (typed here or sent by the app) or not
}

// ---- send ----

bool ChatClient::sendAdvert(bool flood) {
  if (flood) return the_mesh.advert();
  mesh::Packet* pkt = node().advert_loc_policy == ADVERT_LOC_SHARE   // as the engine's flood advert
      ? the_mesh.createSelfAdvert(node().node_name, sensors.node_lat, sensors.node_lon)
      : the_mesh.createSelfAdvert(node().node_name);
  if (!pkt) return false;
  the_mesh.sendZeroHop(pkt);
  return true;
}

bool ChatClient::sendChannel(int channel_idx, const char* text) {
  ChannelDetails ch;
  if (!the_mesh.getChannel(channel_idx, ch)) return false;

  Msg* m = msgAdd();
  convOfChannel(m->conv, ch.channel);
  m->ts = m->sender_ts = now();
  m->out = OUT_DEVICE;
  snprintf(m->text, sizeof(m->text), "%s: %s", node().node_name, text);
  bool ok = the_mesh.sendGroupMessage(m->sender_ts, ch.channel, node().node_name, text, strlen(text));
  m->status = ok ? ST_SENT : ST_FAILED;
  if (ok) echoArm(sent, m);   // its hash is taken when it's actually transmitted (packetOut)
  return ok;
}

void ChatClient::sendDM(ContactInfo& to, const char* text) {
  Msg* m = msgAdd();
  convOfContact(m->conv, to);
  m->ts = m->sender_ts = now();
  m->out = OUT_DEVICE;
  StrHelper::strncpy(m->text, text, sizeof(m->text));
  sendDMAttempt(*m, to);
}

void ChatClient::sendDMAttempt(Msg& m, ContactInfo& to) {
  uint32_t est_timeout;
  int rc = the_mesh.sendMessage(to, m.sender_ts, m.attempt, m.text, m.ack, est_timeout);
  if (rc == MSG_SEND_FAILED) {
    m.status = ST_FAILED;
  } else {
    m.status = ST_SENDING;
    m.deadline = millis() + est_timeout;
    if (Serial) Serial.printf("DM attempt %d %s, expect ack %08x, timeout %u ms\n", m.attempt,
                              rc == MSG_SEND_SENT_FLOOD ? "flood" : "direct", (unsigned)m.ack, (unsigned)est_timeout);
    expectAck(sent, m, millis(), est_timeout);
  }
  msgsChanged();
}

// The engine accepted a text message from the phone app and queued it to send (AppSendTap): log it as sent by the
// app. It is never retried from here (not ST_SENDING): the app retries, and a retry updates the same record.
void ChatClient::onAppSend(const AppSend& s) {
  uint8_t conv[CONV_ID_LEN] = {};
  if (!s.dm) {
    ChannelDetails ch;
    // a free slot (the app's channel list is out of date) is no conversation here: not logged, but its packet is queued
    if (!the_mesh.getChannel(s.channel, ch) || !ch.name[0]) {
      echoArm(sent, NULL);
      return;
    }
    convOfChannel(conv, ch.channel);
  }
  Msg* m = logAppSend(sent, s, conv, node().node_name, now(), millis());
  if (m && Serial) Serial.printf("app %s logged, attempt %d\n", s.dm ? "DM" : "channel msg", s.attempt);
}

void ChatClient::checkDMRetries() {
  uint32_t t = millis();
  for (int i = 0; i < msgCount(); i++) {
    Msg* m = msgAt(i);
    if (m->status != ST_SENDING || (int32_t)(t - m->deadline) < 0) continue;

    ContactInfo* to = contactByConv(m->conv);
    if (!to || m->attempt + 1 >= DM_MAX_ATTEMPTS) {
      m->status = ST_FAILED;
      msgsChanged();
      msg_seq++;
      continue;
    }
    m->attempt++;
    if (m->attempt == DM_MAX_ATTEMPTS - 1 && to->out_path_len != OUT_PATH_UNKNOWN) {
      the_mesh.resetPathTo(*to);   // last try: the direct path may be stale, flood instead
      saveContacts();
    }
    sendDMAttempt(*m, *to);
  }
}

// ---- channels ----

int ChatClient::joinChannel(const char* name, const uint8_t* secret, int secret_len) {
  ChannelDetails ch;
  int free_idx = -1;
  for (int i = 0; i < MAX_GROUP_CHANNELS; i++) {
    if (!the_mesh.getChannel(i, ch)) continue;
    if (ch.name[0] && memcmp(ch.channel.secret, secret, secret_len) == 0) return i;   // already joined
    if (!ch.name[0] && free_idx < 0) free_idx = i;
  }
  if (free_idx < 0) return -1;
  memset(&ch, 0, sizeof(ch));
  memcpy(ch.channel.secret, secret, secret_len);
  StrHelper::strncpy(ch.name, name, sizeof(ch.name));
  the_mesh.setChannel(free_idx, ch);
  store.saveChannels(&the_mesh);
  return free_idx;
}

void ChatClient::leaveChannel(int idx) {
  ChannelDetails ch;
  if (!the_mesh.getChannel(idx, ch)) return;
  uint8_t conv[CONV_ID_LEN];
  convOfChannel(conv, ch.channel);
  msgsDeleteConv(conv);
  memset(&ch, 0, sizeof(ch));   // an empty name marks a free slot (skipped by searchChannelsByHash)
  the_mesh.setChannel(idx, ch);
  store.saveChannels(&the_mesh);
}

int ChatClient::channelByConv(const uint8_t conv[]) {
  ChannelDetails ch;
  for (int i = 0; i < MAX_GROUP_CHANNELS; i++) {
    if (the_mesh.getChannel(i, ch) && ch.name[0] && memcmp(&conv[1], ch.channel.secret, CONV_ID_LEN - 1) == 0) return i;
  }
  return -1;
}

// ---- contacts ----

void ChatClient::saveContacts() { store.saveContacts(&the_mesh); }

void ChatClient::deleteContact(ContactInfo& c) {
  uint8_t conv[CONV_ID_LEN];
  convOfContact(conv, c);
  store.deleteBlobByKey(c.id.pub_key, PUB_KEY_SIZE);
  the_mesh.removeContact(c);   // invalidates c
  msgsDeleteConv(conv);
  saveContacts();
}

bool ChatClient::addHeard(int i) {
  if (i < 0 || i >= num_heard || !the_mesh.addContact(heard[i])) return false;
  num_heard--;
  memmove(&heard[i], &heard[i + 1], (num_heard - i) * sizeof(ContactInfo));
  saveContacts();
  return true;
}

// ---- repeater discovery (same request as companion_radio's discover screen, but with full keys) ----

void ChatClient::startDiscovery() {
  uint8_t data[6];
  data[0] = CTL_TYPE_NODE_DISCOVER_REQ;   // low bit 0 = reply with full public key
  data[1] = 1 << ADV_TYPE_REPEATER;       // filter: repeaters
  the_mesh.getRNG()->random(&data[2], 4);
  memcpy(&disc_tag, &data[2], 4);
  num_discovered = 0;
  disc_until = millis() + DISCOVER_MILLIS;
  mesh::Packet* pkt = the_mesh.createControlData(data, sizeof(data));
  if (pkt) the_mesh.sendZeroHop(pkt);
}

bool ChatClient::addDiscovered(int i) {
  if (i < 0 || i >= num_discovered) return false;
  ContactInfo c;
  memset(&c, 0, sizeof(c));
  c.id = mesh::Identity(discovered[i].pub_key);
  mesh::Utils::toHex(c.name, c.id.pub_key, 4);   // real name arrives with its next advert
  c.type = ADV_TYPE_REPEATER;
  c.out_path_len = 0;   // it answered a zero-hop request: direct neighbour
  c.lastmod = now();
  if (!the_mesh.addContact(c)) return false;
  saveContacts();
  return true;
}

// ---- test tab, part 2: tests that transmit ----
// Hear me: zero-hop discovery x3, 30 s apart (do repeaters hear us from here?). Echo: "test n/3" on a channel x3,
// 30 s apart, counting repeaters re-sending each ([heard N]). Three rounds: the local mesh dislikes test traffic. SDR: zero-hop advert x10, 5 s apart, for
// scripts/sdr_burst.py. Trace: one trace packet to a repeater and back, SNR at every hop.

#define TEST_GAP_MS      30000   // between discovery / channel sends
#define TEST_SDR_GAP_MS  5000
#define TEST_TAIL_MS     20000   // after the last send: replies and echoes still arriving

bool ChatClient::startTest(int kind, int chan) {
  if (test_kind >= 0 || kind == TEST_TRACE) return false;
  TestResult& r = tests[kind];
  memset(&r, 0, sizeof(r));
  r.state = TS_RUNNING;
  r.rounds = kind == TEST_SDR ? 10 : 3;
  r.best_in4 = r.best_out4 = -128;
  test_kind = kind;
  test_chan = chan;
  test_next = millis();
  hear_nkeys = 0;
  return true;
}

void ChatClient::stopTest() {
  if (test_kind < 0) return;
  tests[test_kind].state = TS_STOPPED;
  trace_tag = 0;
  test_kind = -1;
}

void ChatClient::testCollect() {   // what the previous round got
  TestResult& r = tests[test_kind];
  if (test_kind == TEST_HEAR) {
    if (num_discovered) r.ok++;
    for (int i = 0; i < num_discovered; i++) {
      Discovered& d = discovered[i];
      r.best_in4 = max(r.best_in4, d.snr_in4);
      r.best_out4 = max(r.best_out4, d.snr_out4);
      int k = 0;
      while (k < hear_nkeys && memcmp(hear_keys[k], d.pub_key, 4) != 0) k++;
      if (k == hear_nkeys && hear_nkeys < MAX_DISCOVERED) memcpy(hear_keys[hear_nkeys++], d.pub_key, 4);
    }
    r.count = hear_nkeys;
  } else if (test_kind == TEST_ECHO) {
    for (int i = msgCount() - 1; i >= 0; i--) {
      Msg* m = msgAt(i);
      if (m->out != OUT_DEVICE || m->sender_ts != test_echo_ts || m->conv[0] != CONV_CHANNEL) continue;
      if (m->attempt) { r.ok++; r.count += m->attempt; }
      break;
    }
  }
}

void ChatClient::testTick() {
  if (test_kind < 0) return;
  TestResult& r = tests[test_kind];
  if (test_kind == TEST_TRACE) {   // the reply arrives in onTraceRecv
    if ((int32_t)(millis() - trace_until) > 0) stopTest();
    return;
  }
  if ((int32_t)(millis() - test_next) < 0) return;
  if (r.round > 0) testCollect();
  if (r.round == r.rounds) { r.state = TS_DONE; test_kind = -1; return; }
  r.round++;
  bool ok = true;
  if (test_kind == TEST_HEAR) {
    startDiscovery();
  } else if (test_kind == TEST_ECHO) {
    char s[24];
    snprintf(s, sizeof(s), "test %d/%d", r.round, r.rounds);
    ok = sendChannel(test_chan, s);
    if (ok) test_echo_ts = msgAt(msgCount() - 1)->sender_ts;
  } else {
    ok = sendAdvert(false);
  }
  if (!ok) { stopTest(); return; }
  bool last = r.round == r.rounds;
  if (test_kind == TEST_SDR) test_next = millis() + (last ? 0 : TEST_SDR_GAP_MS);
  else test_next = millis() + (last ? TEST_TAIL_MS : TEST_GAP_MS);
}

// Path: our stored path to the repeater, the repeater, then the same way back. 1-byte hashes (as the app's
// default trace). Each node on it adds the SNR it heard the packet with; the last hop's transmission reaches us.
bool ChatClient::startTrace(const ContactInfo& c) {
  if (test_kind >= 0 || c.out_path_len == OUT_PATH_UNKNOWN) return false;
  int hs = (c.out_path_len >> 6) + 1, n = c.out_path_len & 63;
  if (2 * n + 1 > TRACE_MAX_HOPS) return false;
  uint8_t path[TRACE_MAX_HOPS];
  int len = 0;
  for (int i = 0; i < n; i++) path[len++] = c.out_path[i * hs];
  path[len++] = c.id.pub_key[0];
  for (int i = n - 1; i >= 0; i--) path[len++] = c.out_path[i * hs];
  the_mesh.getRNG()->random((uint8_t*)&trace_tag, 4);
  mesh::Packet* pkt = the_mesh.createTrace(trace_tag, 0, 0);
  if (!pkt) return false;
  the_mesh.sendDirect(pkt, path, len);
  for (int i = 0; i < len; i++) trace_hops[i] = { path[i], -128 };
  trace_nhops = len;
  trace_final4 = -128;
  TestResult& r = tests[TEST_TRACE];
  memset(&r, 0, sizeof(r));
  r.state = TS_RUNNING;
  r.round = r.rounds = 1;
  test_kind = TEST_TRACE;
  trace_until = millis() + 8000 + 2000 * len;
  return true;
}

void ChatClient::onTraceRecv(mesh::Packet* pkt, uint32_t tag, uint32_t auth_code, uint8_t flags,
                             const uint8_t* path_snrs, const uint8_t* path_hashes, uint8_t path_len) {
  if (!trace_tag || tag != trace_tag || test_kind != TEST_TRACE) return;
  for (int i = 0; i < trace_nhops && i < pkt->path_len; i++) trace_hops[i].snr4 = (int8_t)path_snrs[i];
  trace_final4 = (int8_t)(pkt->getSNR() * 4);
  tests[TEST_TRACE].ok = 1;
  tests[TEST_TRACE].state = TS_DONE;
  trace_tag = 0;
  test_kind = -1;
}
