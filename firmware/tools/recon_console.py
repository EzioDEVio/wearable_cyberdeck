#!/usr/bin/env python3
"""
recon_console.py  —  bench tool to drive the C6 recon firmware over serial.

Use this with the STANDALONE (UART) build of the C6 firmware to verify WiFi
sniffing, BLE scanning and drone Remote ID decoding before the SDIO integration.
It speaks the exact RECON wire protocol in firmware/recon_protocol/recon_protocol.h.

RECEIVE/DECODE ONLY — this tool only asks the C6 to listen and prints what it hears.

Usage:
    pip install pyserial
    python recon_console.py --port COM3 --baud 921600

Then type commands:
    caps
    mode normal | wifi | ble | drone
    sniff on|off            (wifi mode)
    channel <1-13>          (wifi mode; disables hop)
    hop on|off
    clear aps|stas|ble|drone
    stop
    quit
"""
import argparse, sys, threading, time

try:
    import serial  # pyserial
except ImportError:
    sys.exit("pip install pyserial")

MAGIC = 0xA7
VER   = 1

# message types (keep in sync with recon_protocol.h)
GET_CAPS=0x01; SET_MODE=0x10; SET_CHANNEL=0x11; CHANNEL_HOP=0x12
SNIFF=0x13; LIST_CLEAR=0x14; BLE_SCAN=0x15; DRONE=0x16; STOP=0x1F
ACK=0x80; END=0x81; ERR=0x82; CAPS=0x83; MODE=0x84; AP=0x85; STA=0x86
PKT=0x87; CAPTURE=0x88; BLEDEV=0x89; LOG=0x8A; DRONE_EVT=0x8B

MODE_NAMES={0:"NORMAL",1:"WIFI_SNIFF",2:"BLE_SCAN",3:"DRONE_ID"}

def crc8(data: bytes) -> int:
    c=0
    for b in data:
        c^=b
        for _ in range(8):
            c=((c<<1)^0x07)&0xFF if (c&0x80) else (c<<1)&0xFF
    return c

def frame(mtype, payload=b"", seq=0):
    hdr=bytes([MAGIC,VER,mtype,seq, len(payload)&0xFF,(len(payload)>>8)&0xFF])
    return hdr+payload+bytes([crc8(hdr+payload)])

def mac(b): return ":".join("%02X"%x for x in b)

class Reader(threading.Thread):
    def __init__(self, ser):
        super().__init__(daemon=True); self.ser=ser; self.buf=bytearray()
    def run(self):
        while True:
            d=self.ser.read(256)
            if d: self.buf+=d; self.parse()
    def parse(self):
        while True:
            # resync
            i=self.buf.find(bytes([MAGIC]))
            if i<0: self.buf.clear(); return
            if i>0: del self.buf[:i]
            if len(self.buf)<6: return
            plen=self.buf[4]|(self.buf[5]<<8)
            need=6+plen+1
            if len(self.buf)<need: return
            fr=bytes(self.buf[:need]); del self.buf[:need]
            if fr[1]!=VER or crc8(fr[:6+plen])!=fr[need-1]:
                continue
            self.handle(fr[2],fr[3],fr[6:6+plen])
    def handle(self,t,seq,pl):
        import struct
        if t==LOG: print("  [C6]",pl.decode(errors="replace"))
        elif t==CAPS and len(pl)>=8:
            feat=struct.unpack_from("<I",pl,1)[0]
            print("  CAPS features=0x%02x fw=%d.%d.%d base=%s"%(feat,pl[5],pl[6],pl[7],pl[8:].split(b'\0')[0].decode(errors="replace")))
        elif t==MODE and len(pl)>=2: print("  MODE ->",MODE_NAMES.get(pl[0],pl[0]),"wifi_suspended=%d"%pl[1])
        elif t==AP and len(pl)>=10:
            rssi=struct.unpack_from("<b",pl,6)[0]; ch=pl[7]; enc=pl[8]; sl=pl[9]
            ssid=pl[10:10+sl].decode(errors="replace")
            print("  AP %s ch%d %ddBm enc%d %r"%(mac(pl[0:6]),ch,rssi,enc,ssid))
        elif t==STA and len(pl)>=14:
            print("  STA %s -> %s %ddBm ch%d"%(mac(pl[0:6]),mac(pl[6:12]),struct.unpack_from("<b",pl,12)[0],pl[13]))
        elif t==BLEDEV and len(pl)>=9:
            rssi=struct.unpack_from("<b",pl,7)[0]; nl=pl[8]; name=pl[9:9+nl].decode(errors="replace")
            print("  BLE %s %ddBm %r"%(mac(pl[0:6]),rssi,name))
        elif t==PKT and len(pl)>=21:
            b,p,d,e,da=struct.unpack_from("<IIIII",pl,0)
            print("  PKT beacons=%d probes=%d deauth=%d eapol=%d data=%d ch=%d"%(b,p,d,e,da,pl[20]))
        elif t==CAPTURE:
            print("  *** EAPOL/PMKID CAPTURE %d bytes ***"%(len(pl)-17))
        elif t==DRONE_EVT and len(pl)>=8:
            src=pl[0]; rssi=struct.unpack_from("<b",pl,7)[0]
            uasid=pl[9:29].split(b'\0')[0].decode(errors="replace")
            lat,lon,alt=struct.unpack_from("<iii",pl,29)
            print("  *** DRONE id=%r src=%d %ddBm lat=%.5f lon=%.5f alt=%dm ***"%(uasid,src,rssi,lat/1e7,lon/1e7,alt))
        elif t in (ACK,END,ERR):
            if t==END and pl and pl[1]!=0: print("  END seq=%d status=%d"%(pl[0],pl[1]))

def main():
    ap=argparse.ArgumentParser()
    ap.add_argument("--port",required=True)
    ap.add_argument("--baud",type=int,default=921600)
    a=ap.parse_args()
    ser=serial.Serial(a.port,a.baud,timeout=0.1)
    Reader(ser).start()
    print("connected %s @ %d. type 'help'."%(a.port,a.baud))
    seq=0
    def send(t,p=b""):
        nonlocal seq; seq=(seq+1)&0xFF; ser.write(frame(t,p,seq))
    for line in sys.stdin:
        w=line.split()
        if not w: continue
        cmd=w[0].lower()
        try:
            if cmd in ("quit","exit"): break
            elif cmd=="help": print(__doc__)
            elif cmd=="caps": send(GET_CAPS)
            elif cmd=="mode":
                m={"normal":0,"wifi":1,"ble":2,"drone":3}[w[1]]; send(SET_MODE,bytes([m]))
            elif cmd=="sniff": send(SNIFF,bytes([1 if w[1]=="on" else 0,0xFF]))
            elif cmd=="channel": send(SET_CHANNEL,bytes([int(w[1])]))
            elif cmd=="hop":
                en=1 if w[1]=="on" else 0
                send(CHANNEL_HOP,bytes([en,0x2c,0x01,0]+[0]*14))  # dwell 300ms, default chans
            elif cmd=="ble": send(BLE_SCAN,bytes([1 if w[1]=="on" else 0]))
            elif cmd=="drone": send(DRONE,bytes([1 if w[1]=="on" else 0]))
            elif cmd=="clear":
                k={"aps":0,"stas":1,"ble":2,"drone":3}[w[1]]; send(LIST_CLEAR,bytes([k]))
            elif cmd=="stop": send(STOP)
            else: print("?",cmd)
        except (IndexError,KeyError,ValueError):
            print("bad args; type help")
    ser.close()

if __name__=="__main__":
    main()
