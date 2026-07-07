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

Requirements
************

* A board with Bluetooth Low Energy support

Building and Running
********************

See :zephyr:code-sample-category:`Bluetooth samples section <bluetooth>` for details.
