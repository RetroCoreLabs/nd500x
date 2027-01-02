# How to test NDIX networking

Four ways to try it, easiest first, with what each one shows and what it does not.

Background and the traps: `NDIX-NETWORKING.md` in this directory.

---

## The two things every method needs

**1. `-trailers`, always.** NDIX's ARP advertises trailer encapsulation its own
`et` driver refuses to send, so without the flag **every IP packet is dropped
inside the driver** while the interface looks perfectly healthy — UP, RUNNING,
ARP table filling, counters moving. Look for `NOTRAILERS` in the flags:

```
et0: flags=63<UP,BROADCAST,NOTRAILERS,RUNNING>
```

**2. Log in as `ndix`, not `root`, over the network.** `/bin/login` refuses root
on a non-secure tty and prints only `Login incorrect` — the same message as a
wrong password. `rootfs_net.img` carries an ordinary `ndix` account with no
password. Root still works on the console.

---

## 1. Telnet into NDIX in a container

The quickest complete test.

These commands are for PowerShell. In a WSL shell `docker` needs Docker Desktop's WSL integration
(Settings, General, "Use the WSL 2 based engine"); without it the command reports
`/var/run/docker.sock` missing.

```powershell
docker run -d --name ndix1 --cap-add=NET_ADMIN --device=/dev/net/tun `
    -e NDIX_ID=1 -p 2301:23 -p 2401:2400 ronnya/ndix-c:dev

# ~90 seconds to boot and configure itself
docker logs ndix1 | Select-String "is UP at"

telnet localhost 2301     # the GUEST. log in as: ndix
telnet localhost 2401     # the EMULATOR CONSOLE. root works here
docker rm -f ndix1
```

**Proves:** the emulator, XMSG, the driver, IP, inetd, telnetd, pty allocation
and login — the whole stack, from outside the container.

To rebuild the image after changing nd500x:

```powershell
# in the nd500x folder
docker build -f docker/Dockerfile -t ronnya/ndix-c:dev `
    --build-arg NDIX_IMAGE_SRC=docker/disk/rootfs_net.img .
```

## 2. Several containers on one wire

```powershell
docker network create ndixnet
docker run -d --name ndix1 --network ndixnet --cap-add=NET_ADMIN --device=/dev/net/tun `
    -e NDIX_ID=1 -e NDIX_PEERS="223.255.254.9@ndix2" -p 2301:23 ronnya/ndix-c:dev
docker run -d --name ndix2 --network ndixnet --cap-add=NET_ADMIN --device=/dev/net/tun `
    -e NDIX_ID=2 -e NDIX_PEERS="223.255.254.8@ndix1" -p 2302:23 ronnya/ndix-c:dev

# ~2 minutes, then:
docker exec ndix1 ping -c 4 223.255.254.9
docker exec ndix2 ping -c 4 223.255.254.8
docker ps --format "{{.Names}} {{.Status}}"      # both should say (healthy)

docker rm -f ndix1 ndix2 && docker network rm ndixnet
```

**A user-defined network is required** — on the default bridge, container names
do not resolve, so `NDIX_PEERS` cannot build its routes and the guests never see
each other. Both containers may be started at the same time.

**Proves:** two guests on separate routed segments reaching each other.

Expected: `4 packets transmitted, 4 received, 0% packet loss`.

## 3. Native, from a WSL shell

```bash
sudo ./tools/ndix-tap.sh up          # once, needs root
ND500X_ETH_UPLINK=tap ./build/bin/nd500x --ndix $NDIX/rootfs_net.img -N
```

At the `login:` prompt use `root` (no password), then:

```sh
/etc/etconfig et0 0x08 0x00 0x26 0xF4 0x01 0x00
/etc/ifconfig et0 inet 223.255.254.8 -trailers up
```

From another shell: `ping 223.255.254.8`, `telnet 223.255.254.8` (as `ndix`).
`./tools/ndix-tap.sh status` says whether anything has the device
open and whether the guest answers.

**Proves:** the same stack with no container in the way — useful when you want
to know whether a problem is Docker's or the emulator's.

## 4. The gateway

Unit tests, no emulator and no browser, in the nd100x repository:

```bash
cd tools/nd100-gateway
node test-ethernet.js      # 13 checks: the segment, three members, framing
node test-eth-wasm.js      # 17 checks: the real wasm module loaded under node
```

`test-ethernet.js` uses **three** members on purpose: Ethernet is multipoint, and a gateway that kept
one socket per segment would pass with two.

With real NDIX traffic — start the gateway with an `ethernet` entry, then join
two native guests to it:

```bash
ND500X_ETH_UPLINK=tcp:127.0.0.1:3094 ./build/bin/nd500x --ndix <img> -N
```

Configure both as in method 3 (different addresses and MACs) and ping. Measured:
`6 packets transmitted, 6 packets received, 0% packet loss`.

**Proves:** the gateway's RETH server, its handshake, its framing and its
repeat-to-all, carrying frames a real 1988 driver produced.

## What to check when something does not work

| Symptom | Cause |
|---|---|
| Interface UP, ARP fine, every IP packet fails with `Protocol not supported` | `-trailers` missing on one or both ends |
| `Login incorrect` for root over telnet | expected; use the `ndix` account |
| `ping -c 3 host` prints `Network is unreachable` forever | this ping has no `-c`. Usage is `ping host [size [count]]` |
| Guests cannot see each other in Docker | default bridge — container names do not resolve. Use a user-defined network |
| `docker` fails in WSL with a socket error | WSL integration is off; use PowerShell |

## Clean up after yourself

```powershell
docker rm -f ndix1 ndix2 ; docker network rm ndixnet
```
```bash
sudo ./tools/ndix-tap.sh down     # removes the nd0 device
```
