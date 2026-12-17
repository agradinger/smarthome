# Outlook: a network of devices without a central server

Status: idea for later, a side project. Nothing here is decided or built.

## Goal

The devices (lights, sensors, …) work as a group with no central server. If one device fails, the others still
hold its data. A replacement device is paired and gets the current state back from the others.

## Today

Every light runs the same firmware and is its own hub. Stage 1 is done: a name per light, HTTPS, and login by
password. Stage 2 is still open: pairing, lights as members, and handing the hub role over. It plans a star with
one hub (decision of 2026-12-06). This outlook would replace that star with a group of equal members.

## Idea: full copies instead of RAID parity

The shared data is small, a few KB:

- device names and IDs
- password hashes
- pairing keys
- scenes and schedules

RAID-style parity (RAID 5/6, erasure coding) is not worth it at this size. It is simpler for **every device to
keep a full copy**, like RAID 1 across all devices.

## Building blocks

- **Versioned entries.** Every change carries a counter and the device ID (a Lamport clock). When two versions
  conflict, the newer one wins (last writer wins). Ties go to the higher device ID.
- **Sync by gossip.** Devices compare versions now and then over unicast (HTTPS or AES-GCM with a counter, as
  in the hub design) and pull what they are missing. No broadcast to all.
- **No fixed hub.** Every device serves the web UI and accepts changes. If a task needs exactly one device
  (for example a time-based schedule), the reachable device with the lowest ID does it.
- **Split network.** If the Wi-Fi splits, both halves keep working and changing. When they see each other again,
  the rules above merge the changes.
- **Replacing a device.** Pair the new device, and it pulls the full state. Remove the dead device from the
  member list.

## Limits

- **Security.** If every device holds every key, one stolen device exposes the whole group. The outdoor light is
  easy to reach, so flash encryption would have to come before this.
- **Long time series** (sensor history over months) do not go to every device. Keep them on 2–3 devices as a
  ring buffer.
- **Group size.** Redundancy needs at least 2 devices. From 3 devices on, the group survives the loss of one
  device without trouble.

## Open questions for later

- Sync transport: HTTPS between devices, or ESP-NOW.
- Whether the pairing code with matrix colour rounds and EC-JPAKE stays as it is when there is no fixed hub.
- How the browser finds the group: any member's name, or a shared mDNS service entry.
