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
payload carrying a slice of this node's tracked device list (address +
smoothed RSSI per entry), refreshed every 2 seconds.

Extended advertising/scanning (:kconfig:option:`CONFIG_BT_EXT_ADV`) is
**enabled by default** in the project configuration file, since it lets that
single advertisement carry the whole tracked table instead of being capped
at legacy's 31-byte payload (where only a couple of entries fit per refresh,
rotating round-robin to eventually cover the rest). If the target
controller doesn't support extended advertising, build with
``overlay-legacy_adv.conf`` to fall back to legacy.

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

The module is OS-free by design: it has no Zephyr dependencies, so it can
be exercised by host-side unit tests and reused by other OWLS
implementations.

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
