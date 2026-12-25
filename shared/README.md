# shared

Shared parts for several devices, e.g. ESP-IDF components (crypto, hub protocol, setup via hotspot).

A component moves here as soon as a second device needs it. Projects add `shared/components` to their
`EXTRA_COMPONENT_DIRS`.

| Component | Contents | Used by |
|---|---|---|
| [components/olp_frame](components/olp_frame/) | OLP1 message framing, pure C, host tested: BLE GATT packets (`lamp_ble_frame.h`, same rules as `app/lib/frame.js`) and the TCP stream of the LAN link (`olp_lan_frame.h`, `[len u16 BE][message]`) | outdoor light (Bluetooth and LAN link), BLE gateway |

Candidates from the Outdoor Light: `firmware/components/lamp_crypto`, parts of `lamp_core` (Wi-Fi access, login,
hub data).
