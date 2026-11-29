# The sensor key

Read this before running `tools/sensor-key/provision.sh write`.

## Why a key has to be written

The sensor sends its images over a TLS connection that it opens to the
computer, secured with a pre-shared key stored in the sensor. The key a sensor
leaves the factory with (or that the Windows driver gave it) is unknown, and
the sensor does not hand it out: reading the key slot returns only a hash.

So a Linux driver cannot use the key that is there. The only way in is to
write a known key. This driver uses the key the goodix-fp-dump project writes,
which is 32 zero bytes.

## What the write does, and does not do

| | |
|---|---|
| Replaces the key stored in the sensor | yes, permanently |
| Can the old key be restored? | **no** - it cannot be read out first |
| Windows fingerprint login afterwards | stops working with this sensor, unless and until the Windows driver pairs with it again |
| Firmware | not touched |
| Enrolled fingerprints | the sensor stores none; nothing to lose |

On the sensors seen so far (firmware `GF3208_RTSEC_APP_10062`) no firmware
change is needed at all. After the key is written the same firmware reports
itself as `GF3258_RTSEC_APP_10062`; the driver accepts both names.

**Do not** run goodix-fp-dump's own `run_5503.py` for this. On a sensor whose
firmware it does not recognise it erases the firmware, and its confirmation
prompt is commented out. `provision.sh` only ever sends the key write, and
refuses to do anything on an unknown firmware.

## What this means for security

The key is public, so the TLS link between sensor and computer keeps nothing
secret from someone who can attach to the USB bus inside the laptop. That is a
weaker position than the vendor's driver with a private per-device key. It is
one of the reasons to treat this fingerprint login as a convenience next to a
password rather than as protection in its own right.

## Doing it

```
tools/sensor-key/provision.sh          # shows firmware and key state, changes nothing
tools/sensor-key/provision.sh write    # asks you to type 'write key', then writes
```

It downloads goodix-fp-dump (pinned to a specific commit) and a small Python
environment into `~/.cache/goodix5503-key`, stops fprintd so the sensor is
free, and talks to the sensor as root.

Exit status of the probe: `0` the sensor already holds the driver's key,
`3` it holds another key, `4` its firmware is not one this was tested with.
