// mod/ble_bridge/ble_uuids.h — the BLE GATT UUID contract (ARCHITECTURE §7).
// Custom 128-bit UUIDs, base BEE0xxxx-B33F-4BEE-8EE0-000000000000; Battery uses the
// SIG 16-bit 0x2A19. THIS FILE IS AUTHORITATIVE — the Flutter Queen must match these
// byte-for-byte. §7 named the services/chars; these are their concrete UUID values.
#pragma once
#define BEE_UUID(s16) s16 "-B33F-4BEE-8EE0-000000000000"

// Control Service (§7.1)
#define UUID_SVC_CONTROL    BEE_UUID("BEE00001")
#define UUID_CHR_COMMAND    BEE_UUID("BEE00101")   // write:  {op(u16), a(i32), b(i32)}
#define UUID_CHR_CONFIG     BEE_UUID("BEE00102")   // r/w:    {key(u16), value(i32)}
#define UUID_CHR_STATUS     BEE_UUID("BEE00103")   // notify: {mode(u8), channel(u8)}
#define UUID_CHR_NETSCAN_TGT BEE_UUID("BEE00104")  // write:  {ssid_len(u8), ssid, pass_len(u8), pass}
                                                   //         (netscan STA target; empty = clear)
#define UUID_CHR_NETSCAN_STAT BEE_UUID("BEE00105") // notify: {state(u8), reason(u8), hosts(u16),
                                                   //         ports(u16), ip[4], ssid_len(u8), ssid}

// Scan Data Service (bulk path, §7.2)
#define UUID_SVC_SCANDATA   BEE_UUID("BEE00002")
#define UUID_CHR_SCANSTREAM BEE_UUID("BEE00201")   // notify: chunk frame (§7.2)
#define UUID_CHR_SCANCTRL   BEE_UUID("BEE00202")   // write:  pagination/backpressure

// Telemetry Service
#define UUID_SVC_TELEMETRY  BEE_UUID("BEE00003")
#define UUID_CHR_METRICS    BEE_UUID("BEE00302")   // notify: uptime/heap/drops
// Battery Level char = SIG 0x2A19 (added inside the Telemetry service)

// VPet Service (stats stubbed until step 4)
#define UUID_SVC_VPET       BEE_UUID("BEE00004")
#define UUID_CHR_VPET_STATS BEE_UUID("BEE00401")   // notify/read: 4 stats + mood
#define UUID_CHR_VPET_INT   BEE_UUID("BEE00402")   // write: interaction events

// ScanStream chunk header flags (§7.2 byte 0)
#define CHUNK_FIRST 0x01
#define CHUNK_LAST  0x02
#define CHUNK_MORE  0x04
