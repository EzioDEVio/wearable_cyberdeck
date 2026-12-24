#!/usr/bin/env python3
"""
Render lightweight street-map tiles for the cyberdeck from an OpenStreetMap extract
(made by osm_fetch.py). Flat colours, roads + names, water, parks - no imagery.

  preview:  python osm_render.py data.json --style night_ops --preview out.png --center 38.90 -77.04 --zoom 15
  tiles:    python osm_render.py data.json --style night_ops --tiles OUTDIR --zmin 13 --zmax 16 --name my_area

Tiles are written as /maps/<z>/<x>/<y>.r565 (raw 256x256 RGB565, ready to draw on the deck
with no decoding), plus a line in maps/areas.txt.
Map data (c) OpenStreetMap contributors, ODbL.
"""
import argparse
import json
import math
import os
import struct
import sys

from PIL import Image, ImageDraw, ImageFont

TILE = 256

STYLES = {
    # dark tactical: green roads, amber highways, 1 km grid with MGRS-style labels
    "night_ops": dict(
        bg="#0a0d0a", water="#0d2630", park="#0f1d10", runway="#2a2a20", rail="#3a3a30",
        minor="#2b4430", minor_case=None, major="#3fae55", major_case=None, hwy="#e8c21e", hwy_case="#3a2f05",
        label="#8be39a", label_major="#e8c21e", label_halo="#0a0d0a", place="#e9e4d0",
        grid="#1f5c2c", grid_label="#3fae55", grid_km=1),
    # clean street map close to a classic road map
    "clean_street": dict(
        bg="#f2efe9", water="#aad3df", park="#cfe8c4", runway="#c8c8c8", rail="#9a9a9a",
        minor="#ffffff", minor_case="#d0cbc2", major="#fde0a6", major_case="#d9a94e", hwy="#f8b25b", hwy_case="#c4782a",
        label="#4a4a4a", label_major="#3a3a3a", label_halo="#ffffff", place="#222222",
        grid=None, grid_label=None, grid_km=0),
    # monochrome amber terminal look, highest contrast for sunlight
    "amber_terminal": dict(
        bg="#000000", water="#1a1206", park="#0d0a03", runway="#2a1c05", rail="#4a3510",
        minor="#6a4a10", minor_case=None, major="#e8a21e", major_case=None, hwy="#ff5a2a", hwy_case=None,
        label="#e8a21e", label_major="#ffcf5a", label_halo="#000000", place="#ffcf5a",
        grid="#3a2a08", grid_label="#8a6a20", grid_km=1),
}

MAJOR = {"motorway", "trunk", "primary", "secondary", "motorway_link", "trunk_link", "primary_link"}
MID = {"tertiary", "secondary_link", "tertiary_link"}


def width_for(hw, z):
    if z <= 12:
        # overview zooms: keep the through-routes readable
        return 4 if hw in ("motorway", "trunk") else 2.5 if hw in MAJOR else 1.5 if hw in MID else 1
    base = 2 ** (z - 15)
    if hw in ("motorway", "trunk"):
        w = 7
    elif hw in MAJOR:
        w = 6
    elif hw in MID:
        w = 4.5
    elif hw == "service":
        w = 1.5
    else:
        w = 3
    return max(1, w * base)


def px_lonlat(x, y, z):
    n = 2 ** z * TILE
    lon = x / n * 360.0 - 180.0
    lat = math.degrees(math.atan(math.sinh(math.pi * (1 - 2 * y / n))))
    return lon, lat


def bbox_of(geom):
    lons = [g["lon"] for g in geom]
    lats = [g["lat"] for g in geom]
    return min(lons), min(lats), max(lons), max(lats)


def stitch(parts):
    """Join open way segments of a multipolygon into closed rings."""
    parts = [list(p) for p in parts if len(p) >= 2]
    rings = []
    key = lambda g: (round(g["lon"], 7), round(g["lat"], 7))
    while parts:
        ring = parts.pop()
        changed = True
        while key(ring[0]) != key(ring[-1]) and changed:
            changed = False
            for i, p in enumerate(parts):
                if key(p[0]) == key(ring[-1]):
                    ring += p[1:]
                elif key(p[-1]) == key(ring[-1]):
                    ring += p[::-1][1:]
                elif key(p[-1]) == key(ring[0]):
                    ring = p + ring[1:]
                elif key(p[0]) == key(ring[0]):
                    ring = p[::-1] + ring[1:]
                else:
                    continue
                parts.pop(i)
                changed = True
                break
        if len(ring) >= 3:
            rings.append(ring)
    return rings


def lonlat_px(lon, lat, z):
    n = 2 ** z * TILE
    x = (lon + 180.0) / 360.0 * n
    s = math.sin(math.radians(lat))
    y = (0.5 - math.log((1 + s) / (1 - s)) / (4 * math.pi)) * n
    return x, y


# ---- UTM (for the 1 km tactical grid) -------------------------------------------
def latlon_to_utm(lat, lon):
    a, f, k0 = 6378137.0, 1 / 298.257223563, 0.9996
    e2 = f * (2 - f)
    zone = int((lon + 180) / 6) + 1
    lon0 = math.radians((zone - 1) * 6 - 180 + 3)
    phi, lam = math.radians(lat), math.radians(lon)
    n = a / math.sqrt(1 - e2 * math.sin(phi) ** 2)
    t = math.tan(phi) ** 2
    c = e2 / (1 - e2) * math.cos(phi) ** 2
    A = math.cos(phi) * (lam - lon0)
    m = a * ((1 - e2 / 4 - 3 * e2 ** 2 / 64) * phi - (3 * e2 / 8 + 3 * e2 ** 2 / 32) * math.sin(2 * phi)
             + (15 * e2 ** 2 / 256) * math.sin(4 * phi))
    east = k0 * n * (A + (1 - t + c) * A ** 3 / 6) + 500000
    north = k0 * (m + n * math.tan(phi) * (A ** 2 / 2 + (5 - t + 9 * c) * A ** 4 / 24))
    return zone, east, north


def utm_to_latlon(zone, east, north):
    a, f, k0 = 6378137.0, 1 / 298.257223563, 0.9996
    e2 = f * (2 - f)
    e1 = (1 - math.sqrt(1 - e2)) / (1 + math.sqrt(1 - e2))
    x = east - 500000
    m = north / k0
    mu = m / (a * (1 - e2 / 4 - 3 * e2 ** 2 / 64))
    p1 = mu + (3 * e1 / 2 - 27 * e1 ** 3 / 32) * math.sin(2 * mu) + (21 * e1 ** 2 / 16) * math.sin(4 * mu)
    n1 = a / math.sqrt(1 - e2 * math.sin(p1) ** 2)
    t1 = math.tan(p1) ** 2
    c1 = e2 / (1 - e2) * math.cos(p1) ** 2
    r1 = a * (1 - e2) / (1 - e2 * math.sin(p1) ** 2) ** 1.5
    d = x / (n1 * k0)
    lat = p1 - (n1 * math.tan(p1) / r1) * (d ** 2 / 2 - (5 + 3 * t1 + 10 * c1) * d ** 4 / 24)
    lon = (d - (1 + 2 * t1 + c1) * d ** 3 / 6) / math.cos(p1)
    return math.degrees(lat), (zone - 1) * 6 - 180 + 3 + math.degrees(lon)


def font(size, bold=False):
    for name in (("arialbd.ttf", "seguisb.ttf") if bold else ("arial.ttf", "segoeui.ttf")):
        try:
            return ImageFont.truetype(name, size)
        except OSError:
            continue
    return ImageFont.load_default()


def road_order(e):
    hw = e["tags"]["highway"]
    return 2 if hw in ("motorway", "trunk") else 1 if hw in MAJOR | MID else 0


class Renderer:
    def __init__(self, data, style):
        self.st = STYLES[style]
        self.ways = [e for e in data["elements"] if e["type"] == "way" and "geometry" in e and len(e["geometry"]) >= 2]
        for e in self.ways:
            e["_bb"] = bbox_of(e["geometry"])
        # multipolygon water / bays: outer members stitched into closed rings
        self.rels = []
        for r in data["elements"]:
            if r["type"] != "relation":
                continue
            outers = [m["geometry"] for m in r.get("members", []) if m.get("role") == "outer" and "geometry" in m]
            for ring in stitch(outers):
                self.rels.append({"geometry": ring, "_bb": bbox_of(ring)})
        self.places = [e for e in data["elements"] if e["type"] == "node"]
        self.sea = []
        for sp in data.get("sea", []):
            ext = sp["ext"]
            xs = [q[0] for q in ext]
            ys = [q[1] for q in ext]
            self.sea.append((ext, sp["holes"], (min(xs), min(ys), max(xs), max(ys))))

    def draw(self, z, ox, oy, w, h):
        """Render the world-pixel rectangle (ox, oy, w, h) at zoom z into an RGB image."""
        st = self.st
        img = Image.new("RGB", (w, h), st["bg"])
        d = ImageDraw.Draw(img)

        def pts(geom):
            return [(x - ox, y - oy) for x, y in (lonlat_px(g["lon"], g["lat"], z) for g in geom)]

        lo0, la1 = px_lonlat(ox - 64, oy - 64, z)
        lo1, la0 = px_lonlat(ox + w + 64, oy + h + 64, z)
        hit = lambda bb: not (bb[2] < lo0 or bb[0] > lo1 or bb[3] < la0 or bb[1] > la1)
        ways = [e for e in self.ways if hit(e["_bb"])]
        rels = [r for r in self.rels if hit(r["_bb"])]

        def visible(p):
            xs = [q[0] for q in p]
            ys = [q[1] for q in p]
            return max(xs) >= -50 and min(xs) <= w + 50 and max(ys) >= -50 and min(ys) <= h + 50

        # sea (from coastline), islands cut back out
        for ext, holes, bb in self.sea:
            if not hit(bb):
                continue
            proj = lambda ring: [(x - ox, y - oy) for x, y in (lonlat_px(q[0], q[1], z) for q in ring)]
            d.polygon(proj(ext), fill=st["water"])
            for hr in holes:
                d.polygon(proj(hr), fill=st["bg"])
        # areas
        for e in ways:
            tg = e.get("tags", {})
            g = e["geometry"]
            if len(g) < 3 or g[0] != g[-1] and tg.get("natural") != "water":
                continue
            fill = None
            if tg.get("natural") in ("water", "bay"):
                fill = st["water"]
            elif tg.get("leisure") in ("park", "golf_course", "nature_reserve"):
                fill = st["park"]
            elif tg.get("aeroway") == "aerodrome":
                fill = st["park"]
            if fill:
                p = pts(g)
                if visible(p):
                    d.polygon(p, fill=fill)
        for r in rels:
            p = pts(r["geometry"])
            if visible(p):
                d.polygon(p, fill=st["water"])
        # waterways, rail, runways
        for e in ways:
            tg = e.get("tags", {})
            if tg.get("natural") == "coastline":
                p = pts(e["geometry"])
                if visible(p):
                    d.line(p, fill=st["water"], width=3)
            elif "waterway" in tg:
                p = pts(e["geometry"])
                if visible(p):
                    d.line(p, fill=st["water"], width=max(2, int(4 * 2 ** (z - 15))))
            elif tg.get("railway") == "rail":
                p = pts(e["geometry"])
                if visible(p):
                    d.line(p, fill=st["rail"], width=2)
            elif tg.get("aeroway") == "runway":
                p = pts(e["geometry"])
                if visible(p):
                    d.line(p, fill=st["runway"], width=max(4, int(14 * 2 ** (z - 15))))
        # roads: casings first, then fills, minor -> major
        roads = [e for e in ways if "highway" in e.get("tags", {})]
        roads.sort(key=road_order)
        if z < 14:
            roads = [e for e in roads if e["tags"]["highway"] != "service"]
        drawn = []
        for pass_ in (0, 1):
            for e in roads:
                hw = e["tags"]["highway"]
                p = pts(e["geometry"])
                if not visible(p):
                    continue
                wd = width_for(hw, z)
                if hw in ("motorway", "trunk", "motorway_link", "trunk_link"):
                    col, case = st["hwy"], st["hwy_case"]
                elif hw in MAJOR | MID:
                    col, case = st["major"], st["major_case"]
                else:
                    col, case = st["minor"], st["minor_case"]
                if pass_ == 0 and case:
                    d.line(p, fill=case, width=int(wd + 2), joint="curve")
                if pass_ == 1:
                    d.line(p, fill=col, width=int(wd), joint="curve")
                    if pass_ == 1:
                        drawn.append((e, p, hw))
        # tactical grid
        if st["grid"] and st["grid_km"] and z >= 13:
            self.grid(d, z, ox, oy, w, h)
        # labels: planned once per zoom for the whole pack (fixed_labels) so they never get cut
        # at tile seams, or planned for this image alone (previews)
        if getattr(self, "fixed_labels", None) is not None:
            labels = self.fixed_labels
        else:
            named = [(e, [(x + ox, y + oy) for x, y in p], hw) for e, p, hw in drawn]
            labels = self.place_labels(d, z, named, (ox, oy, ox + w, oy + h))
        for gx, gy, text, fnt, fill, sw, box in labels:
            if box[2] < ox or box[0] > ox + w or box[3] < oy or box[1] > oy + h:
                continue
            d.text((gx - ox, gy - oy), text, font=fnt, anchor="mm", fill=fill, stroke_width=sw, stroke_fill=st["label_halo"])
        return img

    def plan_labels(self, z, bounds):
        """Labels for a whole tile extent at zoom z, in world pixels, all fully inside bounds."""
        d = ImageDraw.Draw(Image.new("RGB", (1, 1)))
        roads = [e for e in self.ways if "highway" in e.get("tags", {})]
        if z < 14:
            roads = [e for e in roads if e["tags"]["highway"] != "service"]
        named = [(e, [lonlat_px(g["lon"], g["lat"], z) for g in e["geometry"]], e["tags"]["highway"]) for e in roads]
        return self.place_labels(d, z, named, bounds)

    def place_labels(self, d, z, named, bounds):
        st = self.st
        X0, Y0, X1, Y1 = bounds
        inside = lambda bx: bx[0] > X0 + 4 and bx[2] < X1 - 4 and bx[1] > Y0 + 4 and bx[3] < Y1 - 4
        out, boxes = [], []
        fsize = 11 if z <= 14 else 12 if z == 15 else 14
        f_minor, f_major = font(fsize), font(fsize + 1, bold=True)
        seen = {}
        def lbl(e):
            tg = e["tags"]
            if z <= 12 and tg.get("ref") and tg["highway"] in MAJOR:
                return tg["ref"].split(";")[0]
            return tg.get("name")
        named = sorted([r for r in named if lbl(r[0])], key=lambda r: -road_order(r[0]))
        for e, p, hw in named:
            if z <= 14 and hw not in MAJOR | MID:
                continue
            if z <= 12 and hw not in MAJOR:
                continue
            name = lbl(e)
            if len(p) < 2:
                continue
            mid = p[len(p) // 2]
            # one label per street name per ~300 px, so names don't repeat on every segment
            if any((mid[0] - q[0]) ** 2 + (mid[1] - q[1]) ** 2 < 300 ** 2 for q in seen.get(name, [])):
                continue
            fnt = f_major if hw in MAJOR else f_minor
            tw = d.textlength(name, font=fnt)
            box = (mid[0] - tw / 2 - 3, mid[1] - fsize, mid[0] + tw / 2 + 3, mid[1] + fsize)
            if not inside(box):
                continue
            if any(not (box[2] < b[0] or box[0] > b[2] or box[3] < b[1] or box[1] > b[3]) for b in boxes):
                continue
            boxes.append(box)
            seen.setdefault(name, []).append(mid)
            out.append((mid[0], mid[1], name, fnt, st["label_major"] if hw in MAJOR else st["label"], 2, box))
        fp = font(fsize + 5, bold=True)
        for n in self.places:
            name = n.get("tags", {}).get("name")
            if not name:
                continue
            x, y = lonlat_px(n["lon"], n["lat"], z)
            label = name.upper()
            tw = d.textlength(label, font=fp)
            box = (x - tw / 2 - 3, y - 14, x + tw / 2 + 3, y + 14)
            if not inside(box):
                continue
            if any(not (box[2] < b[0] or box[0] > b[2] or box[3] < b[1] or box[1] > b[3]) for b in boxes):
                continue
            boxes.append(box)
            out.append((x, y, label, fp, st["place"], 3, box))
        return out

    def grid(self, d, z, ox, oy, w, h):
        st = self.st
        n = 2 ** z * TILE

        def to_ll(px, py):
            lon = px / n * 360 - 180
            lat = math.degrees(math.atan(math.sinh(math.pi * (1 - 2 * py / n))))
            return lat, lon
        lat0, lon0 = to_ll(ox, oy + h)
        lat1, lon1 = to_ll(ox + w, oy)
        zone, e0, n0 = latlon_to_utm(lat0, lon0)
        _, e1, n1 = latlon_to_utm(lat1, lon1)
        step = 1000 * st["grid_km"]
        f = font(10)
        for e in range(int(e0 // step) * step, int(e1) + step, step):
            a = lonlat_px(*reversed(utm_to_latlon(zone, e, n0 - step)), z)
            b = lonlat_px(*reversed(utm_to_latlon(zone, e, n1 + step)), z)
            d.line([(a[0] - ox, a[1] - oy), (b[0] - ox, b[1] - oy)], fill=st["grid"], width=1)
            lx = a[0] - ox + (b[0] - a[0]) * 0.0
            d.text((min(max(lx + 3, 2), w - 30), h - 14), f"{int(e / 1000) % 100:02d}", font=f, fill=st["grid_label"])
        for nn in range(int(n0 // step) * step, int(n1) + step, step):
            a = lonlat_px(*reversed(utm_to_latlon(zone, e0 - step, nn)), z)
            b = lonlat_px(*reversed(utm_to_latlon(zone, e1 + step, nn)), z)
            d.line([(a[0] - ox, a[1] - oy), (b[0] - ox, b[1] - oy)], fill=st["grid"], width=1)
            yy = a[1] - oy
            d.text((3, min(max(yy - 12, 2), h - 14)), f"{int(nn / 1000) % 100:02d}", font=f, fill=st["grid_label"])


def to_r565(img):
    out = bytearray(TILE * TILE * 2)
    i = 0
    for r, g, b in img.getdata():
        v = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)
        out[i] = v & 0xFF
        out[i + 1] = v >> 8
        i += 2
    return bytes(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("data", nargs="+")
    ap.add_argument("--part", type=int, nargs=2, default=(0, 1), metavar=("I", "N"), help="render only metatile columns i of n")
    ap.add_argument("--no-areas", action="store_true")
    ap.add_argument("--bbox", type=float, nargs=4, help="override the pack bounds S W N E")
    ap.add_argument("--style", choices=STYLES, default="night_ops")
    ap.add_argument("--preview")
    ap.add_argument("--center", type=float, nargs=2, metavar=("LAT", "LON"))
    ap.add_argument("--zoom", type=int, default=15)
    ap.add_argument("--size", type=int, nargs=2, default=(772, 452))
    ap.add_argument("--tiles")
    ap.add_argument("--zmin", type=int, default=13)
    ap.add_argument("--zmax", type=int, default=16)
    ap.add_argument("--name", default="area")
    ap.add_argument("--subdir", default="", help="style folder under maps/ (amber, night, street)")
    a = ap.parse_args()
    data = {"elements": [], "sea": []}
    seen_ids = set()
    bbs = []
    for f in a.data:
        dj = json.load(open(f))
        bbs.append(dj["bbox"])
        data["sea"] += dj.get("sea", [])
        for e in dj["elements"]:
            k = (e["type"], e["id"])
            if k not in seen_ids:
                seen_ids.add(k)
                data["elements"].append(e)
    data["bbox"] = a.bbox or [min(b[0] for b in bbs), min(b[1] for b in bbs), max(b[2] for b in bbs), max(b[3] for b in bbs)]
    r = Renderer(data, a.style)
    s, w, n, e = data["bbox"]
    if a.preview:
        lat, lon = a.center or ((s + n) / 2, (w + e) / 2)
        cx, cy = lonlat_px(lon, lat, a.zoom)
        W, H = a.size
        img = r.draw(a.zoom, cx - W / 2, cy - H / 2, W, H)
        ImageDraw.Draw(img).text((W - 4, H - 4), "(c) OpenStreetMap", font=font(10), anchor="rd", fill="#808080")
        img.save(a.preview)
        print("preview ->", a.preview)
    if a.tiles:
        mroot = os.path.join(a.tiles, "maps")
        root = os.path.join(mroot, a.subdir) if a.subdir else mroot
        total = 0
        for z in range(a.zmin, a.zmax + 1):
            x0, y0 = [int(v // TILE) for v in lonlat_px(w, n, z)]
            x1, y1 = [int(v // TILE) for v in lonlat_px(e, s, z)]
            # render 4x4-tile blocks with a margin so labels are not cut at tile edges
            B, M = 4, 64
            r.fixed_labels = r.plan_labels(z, (x0 * TILE, y0 * TILE, (x1 + 1) * TILE, (y1 + 1) * TILE))
            for ci, bx in enumerate(range(x0, x1 + 1, B)):
                if ci % a.part[1] != a.part[0]:
                    continue
                for by in range(y0, y1 + 1, B):
                    img = r.draw(z, bx * TILE - M, by * TILE - M, B * TILE + 2 * M, B * TILE + 2 * M)
                    for tx in range(bx, min(bx + B, x1 + 1)):
                        for ty in range(by, min(by + B, y1 + 1)):
                            cx = (tx - bx) * TILE + M
                            cy = (ty - by) * TILE + M
                            tile = img.crop((cx, cy, cx + TILE, cy + TILE))
                            d = os.path.join(root, str(z), str(tx))
                            os.makedirs(d, exist_ok=True)
                            with open(os.path.join(d, f"{ty}.r565"), "wb") as fo:
                                fo.write(to_r565(tile))
                            total += 1
            print(f"  z{z}: done ({total} tiles so far)")
        if a.no_areas:
            return
        meta = os.path.join(mroot, "areas.txt")
        lines = []
        if os.path.exists(meta):
            lines = [l for l in open(meta).read().splitlines() if l.strip() and not l.startswith(a.name + " ")]
        lines.append(f"{a.name} {s:.5f} {w:.5f} {n:.5f} {e:.5f} {a.zmin} {a.zmax}")
        open(meta, "w").write("\n".join(lines) + "\n")
        print(f"{total} tiles -> {root}")


if __name__ == "__main__":
    sys.exit(main())
