.. zephyr:code-sample:: bluetooth_observer
   :name: Observer
   :relevant-api: bt_gap bluetooth

   Scan for Bluetooth devices nearby and print their information.

Overview
********

A simple application demonstrating Bluetooth Low Energy Observer role
functionality. The application will periodically scan for devices nearby.
If any found, prints the address of the device, the RSSI value, the Advertising
type, and the Advertising data length to the console. RSSI is smoothed per
unique MAC address and converted to a rough distance estimate using a
log-distance path-loss model (see ``RSSI_REF_AT_1M`` / ``PATH_LOSS_EXPONENT``
in :zephyr_file:`samples/bluetooth/observer/src/observer.c`, which should be
calibrated for the actual hardware/environment).

The application also takes on the Broadcaster role: a single advertisement
does double duty, combining the stack-inserted TX Power Level field (so
other nodes can range on this device the same way) with a manufacturer-data
payload carrying this node's OWLS heartbeat frame - its hop distance from
the nearest Anchor and its position confidence, re-derived from fresh
neighbor heartbeats before every 2-second refresh (see the OWLS protocol
module section below). The tracked device table prioritizes closer devices:
when it is full, a newly seen device first reclaims a stale entry, and
failing that evicts the farthest tracked device - provided the newcomer's
signal is stronger.

Extended advertising/scanning (:kconfig:option:`CONFIG_BT_EXT_ADV`) is
**enabled by default** in the project configuration file for the longer
range and better coexistence of the extended PHYs; the 23-byte OWLS frame
also fits a legacy 31-byte advertising payload, so building with
``overlay-legacy_adv.conf`` to fall back to legacy (for controllers without
extended advertising support) carries the exact same heartbeat.

Building for a controller without Extended Advertising support
****************************************************************

.. code-block:: console

   west build -b <board> . -- -DEXTRA_CONF_FILE='overlay-legacy_adv.conf'

Building with the Zephyr software-split Controller
***************************************************

.. code-block:: console

   west build -b nrf52840dk/nrf52840 . -- -DEXTRA_CONF_FILE='overlay-bt_ll_sw_split.conf'

Building for BBC Micro Bit board
*********************************

.. code-block:: console

   west build -b bbc_microbit . -- -DEXTRA_CONF_FILE='overlay_bbc_microbit-bt_ll_sw_split.conf'

Thread Analysis for BBC Micro Bit board
***************************************

Due to resource constraints on the BBC Micro Bit board, thread analysis can be enabled to profile
the RAM usage and thread stack sizes be updated to successfully build and run the sample.

.. code-block:: console

   west build -b bbc_microbit . -- -DEXTRA_CONF_FILE='debug.conf;overlay_bbc_microbit-bt_ll_sw_split.conf'

OWLS protocol module
********************

``src/owls.c`` / ``src/owls.h`` contain the first implementation of the
`OWLS (Open Wireless Lighting Standard) <https://github.com/skyfly200/OWLS>`_
network-layer frame, following the draft spec in ``OWLS-NETWORK-LAYER.md``
(v0.1.3-alpha):

* The 23-byte OWLS Network Frame codec (protocol version, 16-bit hashed
  ``SOURCE_ID``, message type, authority level, 16-byte payload, and a
  CRC16-CCITT integrity check).
* Managed-flooding helpers: a packet-ID deduplication cache with expiry
  and oldest-entry eviction, plus relay preparation for heartbeats
  (hop-count increment) and display commands (TTL decrement), both of
  which refresh the CRC in place.
* Payload codecs for the two first message types: **Heartbeat**
  (hop count + confidence, the localization primitive) and **Display**
  (effect, RGB color, TTL, and per-hop delay for "intentional latency").
* Hop-distance derivation (``owls_heartbeat_derive``): a node positions
  itself one hop past its best-positioned fresh neighbor, inheriting that
  neighbor's confidence decayed by ~1/8 per hop; Anchors are the origin
  (hop 0, full confidence).

The module is OS-free by design: it has no Zephyr dependencies, so it can
be exercised by host-side unit tests and reused by other OWLS
implementations.

``observer.c`` wires the module into the radio: received advertisements
are scanned for OWLS manufacturer data (company ID ``0xFFFF`` + 23-byte
frame), deduplicated through the packet-ID cache, and heartbeats update
the sender's entry in the tracked device table. Every refresh interval the
node re-derives its own hop distance from the fresh OWLS neighbors in that
table and broadcasts it as its own heartbeat. Build one node with
``OWLS_NODE_IS_ANCHOR`` set to ``true`` (e.g.
``-DEXTRA_CFLAGS=-DOWLS_NODE_IS_ANCHOR=true``) to serve as the hop-0
origin the rest of the mesh measures itself against.

Running the tests
=================

The unit tests live in ``tests/owls`` as a standard Zephyr ztest suite.
In a Zephyr workspace, run them with twister:

.. code-block:: console

   west twister -T tests/owls -p native_sim

Because the module under test is OS-free, the same suite also builds and
runs with nothing but a C compiler and make, via a small ztest shim:

.. code-block:: console

   make -C tests/owls/host run

Requirements
************

* A board with Bluetooth Low Energy support

Building and Running
********************

See :zephyr:code-sample-category:`Bluetooth samples section <bluetooth>` for details.
