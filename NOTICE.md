# Notice

*Marvel vs. Capcom 2: New Age of Heroes*, Capcom, Marvel, Sega, NAOMI, and all
associated game code, audiovisual assets, names, and trademarks belong to their
respective owners. This preservation and reverse-engineering project is not
affiliated with or endorsed by Capcom, Marvel or Sega.

This repository does not grant rights to commercial game assets, ROM images,
the Hitachi SH C Compiler, Sega's NAOMI SDK and its libraries, emulator
software, or private reference source. Users must obtain and use those
materials lawfully.

The repository license (GNU AGPL-3.0, `LICENSE`) applies only to
contributor-authored reconstruction and tooling to the extent its contributors
hold the relevant rights.

## Third-party code in the PS Vita port's online play

- **naoh-ac** (https://github.com/KiddRwxSsj/naoh-ac), zlib license, copyright KiddRwxSsj:
  `ports/port/vita/net_mqtt.c`, `net_mqtt.h` and `net_lobby_ca.h` are altered copies of its `mqtt.c`, `mqtt.h` and
  `lobby_ca.h` (renamed, its RNG glue added); `net_online.c` and `net_stun.c` follow its netplay design, STUN parsing
  and mbedTLS configuration.
- **Mbed TLS 3.6.7** (`ports/port/ext/mbedtls`), Apache-2.0 (chosen from its Apache-2.0 OR GPL-2.0-or-later
  license), copyright The Mbed TLS Contributors; see `ports/port/ext/mbedtls/LICENSE`. Unchanged, built with
  `mvc2_mbedtls_config.h`.
- **Monocypher** (`ports/port/ext/monocypher`), BSD-2-Clause or CC0, copyright Loup Vaillant and contributors; see
  `ports/port/ext/monocypher/LICENCE.md`.
- **GekkoNet** (`ports/port/ext/gekkonet`), BSD-2-Clause, copyright Jamie Meyer; the hardened copy kept by
  gibletto/mvc2-naomi-dc (its `VERSION.txt` lists the changes); see `ports/port/ext/gekkonet/LICENSE`. Its
  `thirdparty/zpp/zpp_bits.h` is MIT, copyright Eyal Z; see `ports/port/ext/gekkonet/thirdparty/zpp/LICENSE`.
