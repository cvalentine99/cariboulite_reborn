# SoapyRemote server on a Raspberry Pi 5
Settings for running Debian's `soapyremote-server` without root, for listed computers only, and with access to nothing but the CaribouLite.

| File | What it is |
|---|---|
| `10-hardening.conf` | systemd settings that go on top of the service from the package |
| `soapyremote.sysusers.conf` | The account the server runs as |
| `stream_check.py` | Receive-only test: sample rate and read errors |

## What it does not protect against
- **It is no login.** Whoever has a listed address gets in. Give your computer a fixed address in the router. For a real login, use an SSH tunnel or a VPN.
- **A listed computer can switch on the transmitter** (both live I/Q `CW=0` and plain carrier `CW=1`). The driver has no receive-only setting.
- Nothing is encrypted.

## Install
Put the settings in place **before** the package, because installing the package starts the server.

1. In `10-hardening.conf`, change `192.0.2.10` to the address of your computer.
2. From this folder:
    ```
    sudo install -D -m 644 soapyremote.sysusers.conf /etc/sysusers.d/soapyremote.conf
    sudo systemd-sysusers /etc/sysusers.d/soapyremote.conf
    sudo install -D -m 644 10-hardening.conf /etc/systemd/system/soapyremote-server.service.d/10-hardening.conf
    sudo systemctl daemon-reload
    sudo apt install soapyremote-server
    ```
    If the package was installed already: `sudo systemctl restart soapyremote-server`.

## Check
```
systemctl show soapyremote-server -p User -p IPAddressAllow -p IPAddressDeny
python3 stream_check.py "driver=remote,remote=tcp://127.0.0.1:55132,remote:driver=Cariboulite,remote:channel=HiF"
```
The user must be `soapyremote`, and the stream check must say `PASS`. Then try to connect from a computer that is **not** listed: it must time out.

## Good to know
- The server is still announced on the network, by the Pi's mDNS service (Avahi). Some programs find it that way, others need the full device string. Being able to see it does not let a computer in. Its other announcement, SSDP, is blocked. The log shows that as `SoapySSDPEndpoint::sendTo ... Operation not permitted`, which is harmless.
- After every exit the service opens the radio once, which switches the transmitters off. A program killed with `kill -9` can't do that itself.

## Remove
```
sudo systemctl disable --now soapyremote-server
sudo apt remove soapyremote-server
sudo rm /etc/systemd/system/soapyremote-server.service.d/10-hardening.conf /etc/sysusers.d/soapyremote.conf
sudo systemctl daemon-reload
sudo userdel soapyremote
```
